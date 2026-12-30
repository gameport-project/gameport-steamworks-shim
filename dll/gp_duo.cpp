#include "gp_duo.h"
#include "base.h"
#include "gp_closed_door.h"
#include "gp_duo_names.h"
#include "gameport_workshop.h"
#ifdef GP_LOGCAT
#include "gp_calls.h"
#endif

#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <dlfcn.h>
#include <jni.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

std::atomic<bool> gp_duo::valve_answers{false}, gp_duo::request_waits{false};

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

// Where the methods used here are in the client of the build the hook accepts (it checks the file before: another build never comes here). Read from the client itself, whose
// own code names each method: see tools/steam-host/README.md before changing the build.
constexpr int ENGINE_GET_USER = 8, ENGINE_GET_FRIENDS = 13, ENGINE_GET_UTILS = 14, ENGINE_RUN_FRAME = 19;
constexpr int USER_LOG_ON = 1, USER_LOG_OFF = 3, USER_LOGGED_ON = 4, USER_STEAM_ID = 10, USER_SET_LOGIN_TOKEN = 56, USER_IS_SUBSCRIBED_APP = 181, USER_SUBSCRIBED_APPS = 182;
constexpr int FRIENDS_SET_STATE = 5, FRIENDS_ONLINE = 1;
constexpr int UTILS_SET_APP = 18;
// The client itself is made while its library loads, before anything can be kept from it, and it writes there the number of the game it read in the environment. Where it is, in the library
// (the constructor that reads SteamAppId ends by writing its own address there), and where the number is in it.
constexpr uintptr_t THE_CLIENT = 0x2376e70, ITS_GAME = 0x140;
// ISteamClient, the same in every version: GetISteamGenericInterface.
constexpr int CLIENT_GET_INTERFACE = 12;

constexpr int CONNECTED = 101, CONNECT_FAILED = 102, DISCONNECTED = 103;

// How long the first online call of the game waits: up to this after the client was announced, and never longer than that in the call itself. Android offers to close an application whose
// main thread is held for 5 seconds.
constexpr int READY_WITHIN_SECONDS = 15, CALL_WAITS_SECONDS = 4;
// The list of the account's games comes after the sign-in, empty until then: a few seconds, more on a first start. It is waited for this long, and a list that came without the game is given
// this long to change before that is believed.
constexpr int LICENCE_SECONDS = 25, LIST_SETTLES_SECONDS = 5;
// A silence shorter than this says nothing of Steam. A game stops waiting before that: the client is then listened to aside until it is known, and signed out.
constexpr int SILENCE_SECONDS = 10;
// The requests to join another player that are kept until the game asks for its messages.
constexpr size_t REQUESTS_KEPT = 4;

// Why the client does not answer the game, for GamePort (OfficialClientReason in the hook has the same numbers).
enum Failure { NO_FAILURE = 0, NOT_STARTED = 1, REFUSED = 2, NO_ANSWER = 3, LATE = 4, NOT_LISTED = 5, OTHER_ACCOUNT = 6 };

enum State { NONE, COMING, READY, FAILED };
enum Choice { OPEN, OURS, VALVE };

struct Order {
    std::string folder, home, certificates, token, account;
    uint64_t steam_id = 0;
    uint32_t app_id = 0;
};

// The last calls of the client that failed, with the reason once it was asked for.
constexpr int NOT_ASKED = -100;
constexpr size_t FAILED_KEPT = 32;

// Never taken down: a thread of the game can still come here while the process ends.
std::mutex &lock = *new std::mutex();
std::condition_variable &changed = *new std::condition_variable();
std::atomic<State> state{NONE};
Choice choice = OPEN;
bool started = false;
Clock::time_point announced;
std::atomic<int> failure{NO_FAILURE}, refusal{0};

// The process ends, or the game does not want the client any more (late).
std::atomic<bool> stop{false}, unwanted{false};
std::atomic<bool> lobbies_to_leave{false}, over{false};

// The client, once it is signed in.
void *client = nullptr;
int32_t user = 0, game_pipe = 0;
uint64_t account = 0;
std::atomic<bool> online{false};
bool (*get_callback)(int32_t, gp_duo::Message *);
void (*free_callback)(int32_t);
bool (*get_result)(int32_t, uint64_t, void *, int, int, bool *);
// The pipe that was given the last message of the client, 0 for none, and whether that message was one of [requests].
std::atomic<int> last_pipe{0};
bool last_was_kept = false;
std::deque<std::pair<int, std::string>> &requests = *new std::deque<std::pair<int, std::string>>();
std::deque<std::pair<uint64_t, int>> &failed_calls = *new std::deque<std::pair<uint64_t, int>>();
std::set<uint64_t> &lobbies = *new std::set<uint64_t>();

template <class F> F method(void *object, int index) { return reinterpret_cast<F>((*static_cast<void ***>(object))[index]); }

template <class F> bool find(void *library, const char *name, F &out)
{
    out = reinterpret_cast<F>(dlsym(library, name));
    return out != nullptr;
}

// The test on an emulator has no account: it signs in as nobody. Never in a game.
bool anyone()
{
#ifdef GP_DUO_TRIAL
    return getenv("GP_DUO_ANYONE") != nullptr;
#else
    return false;
#endif
}

// The test shows what the client does when it is told that the game is a program that runs.
bool as_a_program()
{
#ifdef GP_DUO_TRIAL
    return getenv("GP_DUO_TRACK") != nullptr;
#else
    return false;
#endif
}

void set(State next)
{
    std::lock_guard<std::mutex> hold(lock);
    state = next;
    changed.notify_all();
}

void wipe(std::string &secret)
{
    volatile char *at = secret.empty() ? nullptr : &secret[0];
    for (size_t i = 0; i < secret.size(); ++i) at[i] = 0;
    secret.clear();
}

double since_announced() { return std::chrono::duration<double>(Clock::now() - announced).count(); }

// The environment belongs to the game and any of its threads can read it: it is never changed. What the client reads of it goes through here instead (the entry of its own library is
// replaced, as for its ports). It is not told which game this is: before the sign-in it refuses every pipe of a process that says so. What it read while it loaded is taken back.
std::string &told_home = *new std::string(), &told_certificates = *new std::string();
std::mutex &told_lock = *new std::mutex();
std::map<std::string, std::string> &told = *new std::map<std::string, std::string>();

bool names_the_game(const char *name) { return !strcmp(name, "SteamAppId") || !strcmp(name, "SteamGameId") || !strcmp(name, "SteamOverlayGameId"); }

char *client_getenv(const char *name)
{
    if (names_the_game(name)) return nullptr;
    if (!strcmp(name, "HOME")) return const_cast<char *>(told_home.c_str());
    if (!strcmp(name, "STEAM_SSL_CERT_FILE")) return const_cast<char *>(told_certificates.c_str());
    {
        std::lock_guard<std::mutex> hold(told_lock);
        auto found = told.find(name);
        if (found != told.end()) return const_cast<char *>(found->second.c_str());
    }
    return getenv(name);
}

bool forget_the_game(void *base)
{
    char *itself = *reinterpret_cast<char **>(static_cast<char *>(base) + THE_CLIENT);
    if (!itself) return false;
    const char *name = getenv("SteamAppId");
    int32_t *game = reinterpret_cast<int32_t *>(itself + ITS_GAME);
    // Anything else there would mean that this is not the place.
    if (*game != (name ? atoi(name) : 0) && *game != 0) return false;
    *game = 0;
    return true;
}

int client_setenv(const char *name, const char *value, int overwrite)
{
    std::lock_guard<std::mutex> hold(told_lock);
    // Never changed once told: the client may hold on to the text.
    if (name && value) told.emplace(name, value);
    return 0;
}

void *client_interface(const char *version) { return method<void *(*)(void *, int32_t, int32_t, const char *)>(client, CLIENT_GET_INTERFACE)(client, user, game_pipe, version); }

ISteamMatchmaking *matchmaking()
{
    static ISteamMatchmaking *found = (ISteamMatchmaking *)client_interface("SteamMatchMaking009");
    return found;
}

void leave_them()
{
    std::set<uint64_t> in;
    {
        std::lock_guard<std::mutex> hold(lock);
        in.swap(lobbies);
    }
    if (in.empty() || !matchmaking()) return;
    for (uint64_t lobby : in) matchmaking()->LeaveLobby(CSteamID((uint64)lobby));
    gameport_trace("Steam lobbies: %zu left", in.size());
}

void count_calls();

void note_failed(uint64_t call)
{
    std::lock_guard<std::mutex> hold(lock);
    for (auto &one : failed_calls) if (one.first == call) return;
    if (failed_calls.size() == FAILED_KEPT) failed_calls.pop_front();
    failed_calls.emplace_back(call, NOT_ASKED);
}

// With [lock] held.
void keep_request(const gp_duo::Message &message)
{
    if (!message.data || message.size <= 0 || (message.id != GameLobbyJoinRequested_t::k_iCallback && message.id != GameRichPresenceJoinRequested_t::k_iCallback)) return;
    if (requests.size() == REQUESTS_KEPT) requests.pop_back();
    requests.emplace_back(message.id, std::string((const char *)message.data, message.size));
    gp_duo::request_waits = true;
    gameport_trace("Steam online: a request to join another player");
}

// Both libraries have the same name, and a game asks for it by that name: it must still be given this one.
bool still_first(void *client)
{
    void *found = dlopen("libsteamclient.so", RTLD_NOW | RTLD_NOLOAD);
    const bool ours = found && found != client && dlsym(found, "CreateInterface") != dlsym(client, "CreateInterface");
    if (found) dlclose(found);
    return ours;
}

// What went wrong, or null once the process ends.
const char *run(Order &order)
{
    failure = NOT_STARTED;
    const uint64_t mine = gameport_account();
    if (mine && mine != order.steam_id && !anyone()) {
        failure = OTHER_ACCOUNT;
        return "the game was made for another account";
    }
    told_home = order.home;
    told_certificates = order.certificates;

    // Valve's client takes about twenty of the process's per-thread keys, which leaves a game short of them: it is served from one (android/thread_keys). Loaded first, so that
    // the client's demands come to it. A game patched without it runs as before.
    if (!dlopen("libgameport_keys.so", RTLD_NOW)) gameport_trace("official Steam client: its thread keys are not shared");
    void *library = dlopen((order.folder + "/libsteamclient.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        gameport_trace("official Steam client: %s", dlerror());
        return "its library does not load";
    }
    if (!still_first(library)) {
        dlclose(library);
        return "the game would find it in place of this library";
    }
    void *(*create_interface)(const char *, int *);
    int32_t (*create_user)(int32_t *);
    int32_t (*create_pipe)();
    int32_t (*connect_user)(int32_t);
    if (!find(library, "CreateInterface", create_interface) || !find(library, "Steam_CreateGlobalUser", create_user) || !find(library, "Steam_CreateSteamPipe", create_pipe)
        || !find(library, "Steam_ConnectToGlobalUser", connect_user) || !find(library, "Steam_BGetCallback", get_callback) || !find(library, "Steam_FreeLastCallback", free_callback)
        || !find(library, "Steam_GetAPICallResult", get_result)) {
        return "a function is missing";
    }
    void *inside = reinterpret_cast<void *>(create_interface);
    Dl_info here, there;
    if (!dladdr(reinterpret_cast<void *>(&gp_duo::expect), &here) || !dladdr(inside, &there) || here.dli_fbase == there.dli_fbase) return "its library is not the one asked for";
    if (!gp_door::replace(inside, "getenv", reinterpret_cast<void *>(client_getenv)) || !gp_door::replace(inside, "setenv", reinterpret_cast<void *>(client_setenv))) return "its environment cannot be kept apart";
    if (!forget_the_game(there.dli_fbase)) return "it does not start as expected";
    if (!gp_door::shut(inside)) return "its local ports cannot be closed";

    void *engine = create_interface("CLIENTENGINE_INTERFACE_VERSION005", nullptr);
    if (!engine) return "no engine";
    int32_t own = 0;
    user = create_user(&own);
    if (!user) return "no user";
    // The game's own pipe, with its own queue of callbacks.
    game_pipe = create_pipe();
    if (!game_pipe || connect_user(game_pipe) != user) return "no pipe";
    // The game's number is said for the pipe alone and not as a program that runs: it is GamePort that tells Steam that the game is played, with or without the client.
    void *utils = method<void *(*)(void *, int32_t)>(engine, ENGINE_GET_UTILS)(engine, game_pipe);
    if (!utils) return "no tools";
    method<void (*)(void *, uint32_t, bool)>(utils, UTILS_SET_APP)(utils, order.app_id, as_a_program());
    client = create_interface("SteamClient023", nullptr);
    void *client_user = method<void *(*)(void *, int32_t, int32_t)>(engine, ENGINE_GET_USER)(engine, user, own);
    if (!client || !client_user) return "no user interface";
    // The game stopped waiting meanwhile: nobody is signed in for nothing.
    if (stop || unwanted) {
        failure = LATE;
        return "it was not ready in time for the game";
    }
    if (!order.token.empty()) method<int (*)(void *, const char *, const char *)>(client_user, USER_SET_LOGIN_TOKEN)(client_user, order.token.c_str(), order.account.c_str());
    wipe(order.token);
    method<int (*)(void *, uint64_t)>(client_user, USER_LOG_ON)(client_user, order.steam_id);
    const auto asked_at = Clock::now();
    gameport_trace("official Steam client: signing in, %.1f s after the game's start", since_announced());

    int refused = 0, lost = 0;
    uint32_t games = 0;
    bool in = false;
    auto signed_in_at = Clock::time_point(), changed_at = Clock::time_point();
    static uint32_t apps[16384];
    auto look = [&]() {
        method<void (*)(void *)>(engine, ENGINE_RUN_FRAME)(engine);
        gp_duo::Message callback;
        while (get_callback(own, &callback)) {
            int result = 0;
            if (callback.data && callback.size >= 4) memcpy(&result, callback.data, 4);
            if (callback.id == CONNECT_FAILED) refused = result;
            if (callback.id == DISCONNECTED) { online = false; lost = result; gameport_trace("official Steam client: connection to Steam lost (result %d)", result); }
            if (callback.id == CONNECTED && lost) { online = true; lost = 0; gameport_trace("official Steam client: connected to Steam again"); }
            free_callback(own);
        }
        // Until the game makes its first online call nobody reads its queue. A request to join someone is not lost: it is what may make the game do that call.
        std::lock_guard<std::mutex> hold(lock);
        if (choice != VALVE) while (get_callback(game_pipe, &callback)) {
            if (choice == OPEN && state == READY) keep_request(callback);
            free_callback(game_pipe);
        }
    };

    const char *wrong = nullptr;
    auto counted = Clock::now();
    // A game that stopped waiting does not stop a signed-in client before the list came: the client keeps what it read of it, and the next start is faster.
    while (!stop && !(unwanted && (state == READY || (!in && (refused || Clock::now() - asked_at >= seconds(SILENCE_SECONDS)))))) {
        look();
        if (state == COMING) {
            if (!in && refused) {
                gameport_trace("official Steam client: Steam refused the session (result %d)", refused);
                break;
            }
            if (!in && method<bool (*)(void *)>(client_user, USER_LOGGED_ON)(client_user)) {
                in = true;
                signed_in_at = Clock::now();
                gameport_trace("official Steam client: signed in, %.1f s after the game's start", since_announced());
                void *presence = method<void *(*)(void *, int32_t, int32_t)>(engine, ENGINE_GET_FRIENDS)(engine, user, own);
                if (presence) method<int (*)(void *, int)>(presence, FRIENDS_SET_STATE)(presence, FRIENDS_ONLINE);
            }
            if (in) {
                void *seen = client_interface("SteamUser021");
                const uint64_t signed_in = seen ? method<uint64_t (*)(void *)>(seen, 2)(seen) : 0;
                bool same = signed_in == order.steam_id, owned = method<bool (*)(void *, uint32_t)>(client_user, USER_IS_SUBSCRIBED_APP)(client_user, order.app_id);
                if (anyone()) same = owned = true;
                if (!same) {
                    failure = OTHER_ACCOUNT;
                    wrong = "it is signed in with another account";
                    break;
                }
                // An empty list is one that has not come. Only that it came is written, never how many games there are, nor which.
                const uint32_t now_games = method<uint32_t (*)(void *, uint32_t *, uint32_t, bool)>(client_user, USER_SUBSCRIBED_APPS)(client_user, apps, sizeof apps / sizeof *apps, false);
                if (now_games != games) {
                    games = now_games;
                    changed_at = Clock::now();
                    gameport_trace("official Steam client: the account's games are listed %.1f s after the sign-in, this one %s", std::chrono::duration<double>(changed_at - signed_in_at).count(),
                        owned ? "among them" : "not among them");
                }
                if (owned && unwanted) break;
                if (owned) {
                    account = signed_in;
                    std::lock_guard<std::mutex> hold(lock);
                    if (stop || unwanted) break;
                    online = true;
                    failure = NO_FAILURE;
                    state = READY;
                    changed.notify_all();
                    gameport_trace("official Steam client: ready, %.1f s after the game's start", since_announced());
#ifdef GP_DUO_TRIAL
                    if (getenv("GP_DUO_REQUEST")) {
                        GameLobbyJoinRequested_t asked;
                        asked.m_steamIDLobby = CSteamID((uint64)4242), asked.m_steamIDFriend = CSteamID((uint64)2424);
                        keep_request({1, GameLobbyJoinRequested_t::k_iCallback, (uint8_t *)&asked, sizeof asked});
                    }
#endif
                } else if (games && Clock::now() - changed_at > seconds(LIST_SETTLES_SECONDS)) {
                    failure = NOT_LISTED;
                    wrong = "Steam does not list the game among those of the account";
                    break;
                } else if (!games && Clock::now() - signed_in_at > seconds(LICENCE_SECONDS)) {
                    failure = NO_ANSWER;
                    wrong = "Steam did not give the list of the account's games";
                    break;
                }
            }
        }
        if (lobbies_to_leave.exchange(false)) leave_them();
        if (Clock::now() - counted > milliseconds(500)) { count_calls(); counted = Clock::now(); }
        usleep(10000);
    }
    count_calls();
    leave_them();
    online = false;
    method<void (*)(void *)>(client_user, USER_LOG_OFF)(client_user);
    for (int i = 0; i < 25; ++i) { look(); usleep(10000); }
    gameport_trace("official Steam client: signed out");
    over = true;
    changed.notify_all();
    if (state == READY) return nullptr;
    if (wrong) return wrong;
    if (refused) refusal = refused;
    // Signed in, or asked a moment ago: Steam did not stay silent, the game stopped waiting first.
    failure = refused ? REFUSED : in || Clock::now() - asked_at < seconds(SILENCE_SECONDS) ? LATE : NO_ANSWER;
    return refused ? "Steam refused the session" : "Steam did not answer in time for the game";
}

// The stand-in: an object whose table has doors that all lead to the same place of the real object's table, whatever the version of the interface. Each door counts its calls. Only the
// registers that a call may lose are used, so no argument is touched. The places of [target] and [calls] are known by the code below.
struct Door {
    void **table;
    void *target;
    void *ours;
    uint32_t calls[128];
    uint32_t told[128];
    std::string version;
    uint64_t me;
    const gp_duo_names::Interface *names;
};
static_assert(offsetof(Door, target) == 8 && offsetof(Door, calls) == 24, "the code of the doors reads them there");
constexpr int DOORS = 128;
std::map<std::string, Door *> &made = *new std::map<std::string, Door *>();
std::mutex &making = *new std::mutex();

void *decide(Door *door);
extern "C" __attribute__((used, visibility("hidden"))) void *gp_duo_decide(void *door) { return decide((Door *)door); }
extern "C" __attribute__((visibility("hidden"))) void gp_duo_doors();

asm(R"(
    .text
    .balign 16
    .global gp_duo_doors
    .hidden gp_duo_doors
gp_duo_doors:
    .set i, 0
    .rept 128
    mov w16, #i
    b 1f
    .set i, i + 1
    .endr
1:  add x17, x0, x16, lsl #2
    ldr w9, [x17, #24]
    add w9, w9, #1
    str w9, [x17, #24]
    ldr x17, [x0, #8]
    cbz x17, 3f
2:  mov x0, x17
    ldr x17, [x17]
    ldr x17, [x17, x16, lsl #3]
    br x17
3:  stp x29, x30, [sp, #-224]!
    mov x29, sp
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    stp x8, x16, [sp, #80]
    stp q0, q1, [sp, #96]
    stp q2, q3, [sp, #128]
    stp q4, q5, [sp, #160]
    stp q6, q7, [sp, #192]
    bl gp_duo_decide
    mov x17, x0
    ldp q0, q1, [sp, #96]
    ldp q2, q3, [sp, #128]
    ldp q4, q5, [sp, #160]
    ldp q6, q7, [sp, #192]
    ldp x8, x16, [sp, #80]
    ldp x6, x7, [sp, #64]
    ldp x4, x5, [sp, #48]
    ldp x2, x3, [sp, #32]
    ldp x0, x1, [sp, #16]
    ldp x29, x30, [sp], #224
    b 2b
)");

void **doors()
{
    static void **table = [] {
        // Nothing before the first door: who looks for the type of the object finds none.
        void **t = (void **)calloc(DOORS + 2, sizeof(void *)) + 2;
        for (int i = 0; i < DOORS; ++i) t[i] = (char *)gp_duo_doors + i * 8;
        return t;
    }();
    return table;
}

void *decide(Door *door)
{
    std::unique_lock<std::mutex> hold(lock);
    const auto from = Clock::now();
    if (choice == OPEN && state == COMING) changed.wait_until(hold, std::min(announced + seconds(READY_WITHIN_SECONDS), from + seconds(CALL_WAITS_SECONDS)), [] { return state != COMING || choice != OPEN; });
    // Looked at again: another thread of the game may have waited too, and chosen for both.
    if (choice == OPEN) {
        const bool same = account == door->me || anyone();
        const bool theirs = state == READY && online && same;
        choice = theirs ? VALVE : OURS;
        if (!theirs) {
            unwanted = true;
            // The game may be reading the first one now.
            while (requests.size() > (last_was_kept ? 1 : 0)) requests.pop_back();
            gp_duo::request_waits = !requests.empty();
            // One that was started says it itself, once it has left Steam.
            if (state == COMING && !started) { failure = LATE; state = FAILED; }
        }
        changed.notify_all();
        gameport_trace("Steam lobbies and network: %s for this run, chosen %.1f s after the game's start (the game waited %.1f s)%s", theirs ? "the official Steam client answers" : "GamePort's own answers",
            since_announced(), std::chrono::duration<double>(Clock::now() - from).count(), state == READY && !same ? ", the client has another account" : state == READY && !theirs ? ", the connection was lost" : "");
        if (theirs) gp_duo::valve_answers.store(true, std::memory_order_release);
    }
    const bool theirs_answers = choice == VALVE;
    hold.unlock();
    void *target = door->ours;
    if (theirs_answers) {
        void *theirs = client_interface(door->version.c_str());
        if (theirs) target = theirs;
        else gameport_trace("Steam lobbies and network: the official Steam client does not have %s, GamePort's own answers", door->version.c_str());
    }
    __atomic_store_n(&door->target, target, __ATOMIC_RELEASE);
    return target;
}

// The calls that Valve's client answered go to the same table as those of this library, under the same names. Those of this library count themselves.
void count_calls()
{
#ifdef GP_LOGCAT
    if (!gp_duo::answers()) return;
    std::lock_guard<std::mutex> hold(making);
    for (auto &one : made) {
        Door &door = *one.second;
        void *target = __atomic_load_n(&door.target, __ATOMIC_ACQUIRE);
        if (!target || target == door.ours) continue;
        for (int i = 0; i < DOORS; ++i) {
            const uint32_t now = __atomic_load_n(&door.calls[i], __ATOMIC_RELAXED);
            if (now == door.told[i]) continue;
            const std::string name = door.names && i < door.names->count ? door.names->names[i] : door.version + " function " + std::to_string(i);
            // The network has functions called several times a frame: they are written a few at a time.
            for (uint32_t n = 0; n < now - door.told[i] && n < 50; ++n) GP_NOTE(name.c_str());
            door.told[i] = now;
        }
    }
#endif
}

// What a report needs of the answers: what came, never whose.
void trace(int id, const void *data, int size)
{
    static std::mutex &one = *new std::mutex();
    static std::map<int, std::pair<uint64_t, Clock::time_point>> &last = *new std::map<int, std::pair<uint64_t, Clock::time_point>>();
    char line[120] = {};
    if (id == LobbyMatchList_t::k_iCallback && size >= (int)sizeof(LobbyMatchList_t)) {
        snprintf(line, sizeof line, "list of lobbies: %u", ((const LobbyMatchList_t *)data)->m_nLobbiesMatching);
    } else if (id == LobbyCreated_t::k_iCallback && size >= (int)sizeof(LobbyCreated_t)) {
        const LobbyCreated_t *made = (const LobbyCreated_t *)data;
        snprintf(line, sizeof line, "lobby creation: result %d", (int)made->m_eResult);
        if (made->m_eResult == k_EResultOK) { std::lock_guard<std::mutex> hold(lock); lobbies.insert(made->m_ulSteamIDLobby); }
    } else if (id == LobbyEnter_t::k_iCallback && size >= (int)sizeof(LobbyEnter_t)) {
        const LobbyEnter_t *entered = (const LobbyEnter_t *)data;
        snprintf(line, sizeof line, "lobby entered: response %u", entered->m_EChatRoomEnterResponse);
        if (entered->m_EChatRoomEnterResponse == k_EChatRoomEnterResponseSuccess) { std::lock_guard<std::mutex> hold(lock); lobbies.insert(entered->m_ulSteamIDLobby); }
    } else if (id == LobbyChatUpdate_t::k_iCallback && size >= (int)sizeof(LobbyChatUpdate_t)) {
        snprintf(line, sizeof line, "a player of the lobby changed: %u", ((const LobbyChatUpdate_t *)data)->m_rgfChatMemberStateChange);
    } else if (id == SteamNetConnectionStatusChangedCallback_t::k_iCallback && size >= (int)sizeof(SteamNetConnectionStatusChangedCallback_t)) {
        const SteamNetConnectionStatusChangedCallback_t *link = (const SteamNetConnectionStatusChangedCallback_t *)data;
        snprintf(line, sizeof line, "connection to a player: state %d to %d, end reason %d%s", (int)link->m_eOldState, (int)link->m_info.m_eState, link->m_info.m_eEndReason,
            link->m_info.m_nFlags & k_nSteamNetworkConnectionInfoFlags_Relayed ? ", relayed" : "");
    } else if (id == SteamNetAuthenticationStatus_t::k_iCallback && size >= 4) {
        snprintf(line, sizeof line, "network certificate: %d", (int)((const SteamNetAuthenticationStatus_t *)data)->m_eAvail);
    } else if (id == SteamRelayNetworkStatus_t::k_iCallback && size >= 4) {
        snprintf(line, sizeof line, "relay network: %d", (int)((const SteamRelayNetworkStatus_t *)data)->m_eAvail);
    }
    if (!*line) return;
    // The same answer comes twice to a game that asks both ways.
    const uint64_t print = std::hash<std::string>()(line);
    {
        std::lock_guard<std::mutex> hold(one);
        auto &before = last[id];
        if (id < 600 && before.first == print && Clock::now() - before.second < seconds(1)) return;
        before = {print, Clock::now()};
    }
    gameport_trace("Steam online: %s", line);
}

// What the game is given of the client's callbacks. The rest is this library's, or nobody's: the client says that it is signed in, that the player's own profile changed, and so on.
bool for_the_game(int id, const gp_duo::Message &message)
{
    if (id >= k_iSteamMatchmakingCallbacks && id < k_iSteamMatchmakingCallbacks + 100) return true;
    if (id == SteamNetConnectionStatusChangedCallback_t::k_iCallback || id == SteamNetAuthenticationStatus_t::k_iCallback || id == SteamRelayNetworkStatus_t::k_iCallback) return true;
    if (id == k_iSteamNetworkingSocketsCallbacks + 3) return true; // SteamNetworkingFakeIPResult_t
    if (id == GameLobbyJoinRequested_t::k_iCallback || id == GameRichPresenceJoinRequested_t::k_iCallback) return true;
    if (id == PersonaStateChange_t::k_iCallback || id == AvatarImageLoaded_t::k_iCallback || id == FriendRichPresenceUpdate_t::k_iCallback) {
        // Of the others only.
        uint64_t player = 0;
        if (message.size >= 8 && message.data) memcpy(&player, message.data, 8);
        return player && player != account;
    }
    return false;
}

}

void gp_duo::expect()
{
    std::lock_guard<std::mutex> hold(lock);
    if (state != NONE || choice != OPEN) return;
    // The game may let go of this library when it shuts Steam down: a thread of ours still runs in it.
    Dl_info here;
    if (dladdr(reinterpret_cast<void *>(&gp_duo::expect), &here)) dlopen(here.dli_fname, RTLD_NOW | RTLD_NODELETE);
    announced = Clock::now();
    state = COMING;
}

void gp_duo::give_up(const char *why)
{
    gameport_trace("official Steam client: not used, %s", why);
    set(FAILED);
}

void gp_duo::start(const char *folder, const char *home, const char *certificates, const char *token, const char *name, uint64_t steam_id, uint32_t app_id)
{
    {
        std::lock_guard<std::mutex> hold(lock);
        if (state != COMING) return;
        if (choice != OPEN) {
            failure = LATE;
            state = FAILED;
            changed.notify_all();
            return;
        }
        started = true;
    }
    // One copy, wiped by [run] once the client has it.
    std::shared_ptr<Order> order = std::make_shared<Order>();
    order->folder = folder;
    order->home = home;
    order->certificates = certificates;
    order->token = token;
    order->account = name;
    order->steam_id = steam_id;
    order->app_id = app_id;
    std::thread([order]() {
        const char *wrong = run(*order);
        wipe(order->token);
        over = true;
        if (wrong) gp_duo::give_up(wrong);
    }).detach();
}

bool gp_duo::outcome()
{
    std::unique_lock<std::mutex> hold(lock);
    changed.wait(hold, [] { return state != COMING; });
    return state == READY;
}

void *gp_duo::stand_in(const char *version, void *ours, uint64_t me)
{
    if (state == NONE || !ours || !version || *static_cast<void ***>(ours) == doors()) return ours;
    const std::string asked = version;
    const auto starts = [&asked](const char *with) { return asked.rfind(with, 0) == 0; };
    // The list of servers (SteamMatchMakingServers), the messages (SteamNetworkingMessages) and the old network (SteamNetworking) stay here.
    if (!starts("SteamMatchMaking0") && !starts("SteamNetworkingSockets0") && !starts("SteamNetworkingUtils0")) return ours;
    std::lock_guard<std::mutex> hold(making);
    Door *&door = made[asked];
    if (!door) {
        door = new Door{doors(), nullptr, ours, {}, {}, asked, me, nullptr};
        for (auto &known : gp_duo_names::all) if (asked == known.version) door->names = &known;
    }
    return door;
}

bool gp_duo::next(int pipe, Message &message)
{
    if (request_waits) {
        std::lock_guard<std::mutex> hold(lock);
        if (!requests.empty()) {
            auto &first = requests.front();
            message = {1, first.first, (uint8_t *)&first.second[0], (int32_t)first.second.size()};
            last_was_kept = true;
            last_pipe = pipe;
            return true;
        }
    }
    if (!answers()) return false;
    while (get_callback(game_pipe, &message)) {
        int id = message.id;
        // The end of a call: only those of what the client answers.
        if (id == SteamAPICallCompleted_t::k_iCallback && message.size >= 12) memcpy(&id, message.data + 8, 4);
        if (for_the_game(id, message)) {
            if (id == message.id) trace(id, message.data, message.size);
            message.user = 1;
            last_pipe = pipe;
            return true;
        }
        free_callback(game_pipe);
    }
    return false;
}

bool gp_duo::free_last(int pipe)
{
    // A message of the client was given to one pipe only: another one frees its own.
    if (!pipe || !last_pipe.compare_exchange_strong(pipe, 0)) return false;
    std::unique_lock<std::mutex> hold(lock);
    if (last_was_kept) {
        last_was_kept = false;
        if (!requests.empty()) requests.pop_front();
        if (requests.empty()) request_waits = false;
        return true;
    }
    hold.unlock();
    free_callback(game_pipe);
    return true;
}

bool gp_duo::call_result(uint64_t call, void *into, int size, int expected, bool *failed)
{
    if (!answers()) return false;
    bool bad = false;
    const bool given = get_result(game_pipe, call, into, size, expected, &bad);
    if (failed) *failed = bad;
    if (bad) note_failed(call);
    if (given && !bad && into) trace(expected, into, size);
    return given;
}

bool gp_duo::call_completed(uint64_t call, bool *failed)
{
    if (!answers()) return false;
    static ISteamUtils *tools = (ISteamUtils *)client_interface("SteamUtils010");
    bool bad = false;
    const bool completed = tools && tools->IsAPICallCompleted(call, &bad);
    if (failed) *failed = bad;
    if (completed && bad) note_failed(call);
    return completed;
}

int gp_duo::call_failure(uint64_t call)
{
    if (!answers()) return k_ESteamAPICallFailureInvalidHandle;
    // The client drops the result of a call whose reason it is asked: only one that failed is asked about, and once.
    {
        std::lock_guard<std::mutex> hold(lock);
        for (auto &one : failed_calls) if (one.first == call && one.second != NOT_ASKED) return one.second;
    }
    bool bad = false;
    const bool completed = call_completed(call, &bad);
    std::lock_guard<std::mutex> hold(lock);
    for (auto &one : failed_calls) {
        if (one.first != call) continue;
        static ISteamUtils *tools = (ISteamUtils *)client_interface("SteamUtils010");
        one.second = tools ? (int)tools->GetAPICallFailureReason(call) : (int)k_ESteamAPICallFailureInvalidHandle;
        return one.second;
    }
    return completed ? k_ESteamAPICallFailureNone : k_ESteamAPICallFailureInvalidHandle;
}

ISteamFriends *gp_duo::friends()
{
    if (!answers()) return nullptr;
    static ISteamFriends *found = (ISteamFriends *)client_interface(STEAMFRIENDS_INTERFACE_VERSION);
    return found;
}

bool gp_duo::picture(int number, std::string &pixels, uint32_t &width, uint32_t &height)
{
    if (!answers()) return false;
    static ISteamUtils *tools = (ISteamUtils *)client_interface("SteamUtils010");
    if (!tools || !tools->GetImageSize(number, &width, &height) || !width || !height || width > 1024 || height > 1024) return false;
    pixels.assign((size_t)width * height * 4, 0);
    return tools->GetImageRGBA(number, (uint8 *)&pixels[0], (int)pixels.size());
}

void gp_duo::leave_lobbies()
{
    if (answers()) lobbies_to_leave = true;
}

void gp_duo::leave(int most_ms)
{
    if (state == NONE) return;
    stop = true;
    std::unique_lock<std::mutex> hold(lock);
    if (started) changed.wait_for(hold, milliseconds(most_ms), [] { return over.load(); });
}

static std::string text(JNIEnv *env, jstring from)
{
    if (!from) return std::string();
    const char *chars = env->GetStringUTFChars(from, nullptr);
    std::string out = chars ? chars : "";
    if (chars) env->ReleaseStringUTFChars(from, chars);
    return out;
}

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_expect(JNIEnv *, jclass) { gp_duo::expect(); }

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_giveUp(JNIEnv *env, jclass, jstring why) { gp_duo::give_up(text(env, why).c_str()); }

extern "C" JNIEXPORT jboolean JNICALL Java_app_gameport_hook_SteamHost_outcome(JNIEnv *, jclass) { return gp_duo::outcome() ? JNI_TRUE : JNI_FALSE; }

extern "C" JNIEXPORT jint JNICALL Java_app_gameport_hook_SteamHost_failure(JNIEnv *, jclass) { return failure; }

extern "C" JNIEXPORT jint JNICALL Java_app_gameport_hook_SteamHost_refusal(JNIEnv *, jclass) { return refusal; }

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_leaveLobbies(JNIEnv *, jclass) { gp_duo::leave_lobbies(); }

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_leave(JNIEnv *, jclass, jint most_ms) { gp_duo::leave(most_ms); }

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_start(JNIEnv *env, jclass, jstring folder, jstring home, jstring certificates, jstring token, jstring account, jlong steam_id, jint app_id)
{
    std::string secret = text(env, token);
    gp_duo::start(text(env, folder).c_str(), text(env, home).c_str(), text(env, certificates).c_str(), secret.c_str(), text(env, account).c_str(), (uint64_t)steam_id, (uint32_t)app_id);
    wipe(secret);
}
