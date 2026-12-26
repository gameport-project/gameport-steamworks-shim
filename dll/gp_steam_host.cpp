#include "gp_steam_host.h"
#include "gp_closed_door.h"
#include "gameport_workshop.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <dlfcn.h>
#include <jni.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace {

// Where the methods used here are in the client of the build the hook accepts (it checks the file before: another build never comes here). Read from the client itself, whose
// own code names each method: see tools/steam-host/README.md before changing the build.
constexpr int ENGINE_GET_USER = 8, ENGINE_GET_FRIENDS = 13, ENGINE_RUN_FRAME = 19;
constexpr int USER_LOG_ON = 1, USER_LOG_OFF = 3, USER_SET_LOGIN_TOKEN = 56, USER_IS_SUBSCRIBED_APP = 181;
constexpr int FRIENDS_SET_STATE = 5, FRIENDS_ONLINE = 1;

constexpr int CONNECTED = 101, CONNECT_FAILED = 102;

// How long the game waits at its first call, from the moment the client was announced, and how long the sign-in may take within that.
constexpr int GAME_WAITS_SECONDS = 15, LICENCE_SECONDS = 4;

// A silence shorter than this says nothing of Steam: the client was started late, and the game stopped waiting.
constexpr int SILENCE_SECONDS = 5;

// Why the client does not answer the game, for GamePort (SteamHost.reason in the hook has the same numbers).
enum Failure { NO_FAILURE = 0, NOT_STARTED = 1, REFUSED = 2, NO_ANSWER = 3, LATE = 4, NOT_LISTED = 5 };

enum State { NONE, COMING, READY, FAILED };

struct Order {
    std::string folder, home, certificates, token, account;
    uint64_t steam_id = 0;
    uint32_t app_id = 0;
};

struct Callback { int32_t user, id; uint8_t *data; int32_t size; };

// Never taken down: a thread of the game can still come here while the process ends.
std::mutex &lock = *new std::mutex();
std::condition_variable &changed = *new std::condition_variable();
State state = NONE;
std::chrono::steady_clock::time_point announced;
void *client = nullptr;
bool decided = false, started = false;
std::atomic<bool> passes_on{false};
std::atomic<bool> stop{false};
std::atomic<int> failure{NO_FAILURE}, refusal{0};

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

template <class F> F method(void *object, int index) { return reinterpret_cast<F>((*static_cast<void ***>(object))[index]); }

template <class F> bool find(void *library, const char *name, F &out)
{
    out = reinterpret_cast<F>(dlsym(library, name));
    return out != nullptr;
}

// The client reads its folder and its certificates from the environment, which belongs to the game: what was there comes back.
class Environment {
    std::string name, before;
    bool had = false;

public:
    Environment(const char *name, const std::string &value) : name(name)
    {
        if (const char *now = getenv(name)) { had = true; before = now; }
        setenv(name, value.c_str(), 1);
    }
    ~Environment()
    {
        if (had) setenv(name.c_str(), before.c_str(), 1);
        else unsetenv(name.c_str());
    }
};

// What went wrong, or null once the player is signed in and the client is handed over.
const char *run(Order &order)
{
    failure = NOT_STARTED;
    // Kept for the whole run: the client can read the certificates again when it connects again.
    setenv("STEAM_SSL_CERT_FILE", order.certificates.c_str(), 1);
    std::unique_ptr<Environment> home(new Environment("HOME", order.home));

    void *library = dlopen((order.folder + "/libsteamclient.so").c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        gameport_trace("official Steam client: %s", dlerror());
        return "its library does not load";
    }

    void *(*create_interface)(const char *, int *);
    int32_t (*create_user)(int32_t *);
    int32_t (*create_pipe)();
    int32_t (*connect_user)(int32_t);
    bool (*release_pipe)(int32_t);
    bool (*logged_on)(int32_t, int32_t);
    bool (*get_callback)(int32_t, Callback *);
    void (*free_callback)(int32_t);
    if (!find(library, "CreateInterface", create_interface) || !find(library, "Steam_CreateGlobalUser", create_user) || !find(library, "Steam_CreateSteamPipe", create_pipe)
        || !find(library, "Steam_ConnectToGlobalUser", connect_user) || !find(library, "Steam_BReleaseSteamPipe", release_pipe) || !find(library, "Steam_BLoggedOn", logged_on)
        || !find(library, "Steam_BGetCallback", get_callback) || !find(library, "Steam_FreeLastCallback", free_callback)) {
        return "a function is missing";
    }

    if (!gp_door::shut(reinterpret_cast<void *>(create_interface))) return "its local ports cannot be closed";

    void *engine = create_interface("CLIENTENGINE_INTERFACE_VERSION005", nullptr);
    if (!engine) return "no engine";

    // Some games mix up the number of the pipe and the one of the user: the first pipe, which has the number of the user, is left to the game.
    int32_t first = 0;
    const int32_t user = create_user(&first);
    if (!user) return "no user";
    // It has read where its folder is.
    home.reset();
    const int32_t pipe = create_pipe();
    if (!pipe || connect_user(pipe) != user) return "no pipe";

    void *client_user = method<void *(*)(void *, int32_t, int32_t)>(engine, ENGINE_GET_USER)(engine, user, pipe);
    if (!client_user) return "no user interface";
    // The game stopped waiting meanwhile: nobody is signed in for nothing.
    if (stop) {
        failure = LATE;
        return "it was not ready in time for the game";
    }
    method<int (*)(void *, const char *, const char *)>(client_user, USER_SET_LOGIN_TOKEN)(client_user, order.token.c_str(), order.account.c_str());
    wipe(order.token);
    method<int (*)(void *, uint64_t)>(client_user, USER_LOG_ON)(client_user, order.steam_id);
    const auto asked_at = std::chrono::steady_clock::now();

    auto look = [&](int &refused) {
        method<void (*)(void *)>(engine, ENGINE_RUN_FRAME)(engine);
        Callback callback;
        while (get_callback(pipe, &callback)) {
            if (callback.id == CONNECT_FAILED && callback.data && callback.size >= 4) memcpy(&refused, callback.data, 4);
            free_callback(pipe);
        }
    };

    int refused = 0;
    auto signed_in_at = std::chrono::steady_clock::time_point();
    auto subscribed = method<bool (*)(void *, uint32_t)>(client_user, USER_IS_SUBSCRIBED_APP);
    bool in = false, handed = false;
    while (!stop) {
        look(refused);
        if (!handed) {
            if (!in && refused) {
                gameport_trace("official Steam client: Steam refused the session (result %d)", refused);
                break;
            }
            if (!in && logged_on(user, pipe)) {
                in = true;
                signed_in_at = std::chrono::steady_clock::now();
                gameport_trace("official Steam client: signed in");
                void *friends = method<void *(*)(void *, int32_t, int32_t)>(engine, ENGINE_GET_FRIENDS)(engine, user, pipe);
                if (friends) method<int (*)(void *, int)>(friends, FRIENDS_SET_STATE)(friends, FRIENDS_ONLINE);
            }
            // The licences come a moment after the sign-in, and a game that asks before would be told that it is not owned.
            if (in) {
                const bool owned = subscribed(client_user, order.app_id);
                if (owned || std::chrono::steady_clock::now() - signed_in_at > std::chrono::seconds(LICENCE_SECONDS)) {
                    if (!owned) {
                        failure = NOT_LISTED;
                        method<void (*)(void *)>(client_user, USER_LOG_OFF)(client_user);
                        return "Steam does not list the game among those of the account";
                    }
                    // Only now: before the sign-in, the client refuses every pipe of a process that says which game it is.
                    const std::string app = std::to_string(order.app_id);
                    setenv("SteamAppId", app.c_str(), 1);
                    setenv("SteamGameId", app.c_str(), 1);
                    // What the game is about to do: a refusal here would be a refusal to the game, too late to fall back.
                    const int32_t trial = create_pipe();
                    const bool accepted = trial && connect_user(trial) == user;
                    if (trial) release_pipe(trial);
                    if (!accepted) {
                        method<void (*)(void *)>(client_user, USER_LOG_OFF)(client_user);
                        return "it refuses the game";
                    }
                    std::lock_guard<std::mutex> hold(lock);
                    if (decided) break; // the game stopped waiting
                    release_pipe(first);
                    client = library;
                    state = READY;
                    changed.notify_all();
                    handed = true;
                    gameport_trace("official Steam client: ready");
                }
            }
        }
        usleep(15000);
    }
    // Only one of the two answers the game: the client leaves Steam.
    const bool was_refused = refused != 0;
    if (was_refused) refusal = refused;
    // Signed in, or asked a moment ago: Steam did not stay silent, the game stopped waiting first.
    failure = was_refused ? REFUSED : in || std::chrono::steady_clock::now() - asked_at < std::chrono::seconds(SILENCE_SECONDS) ? LATE : NO_ANSWER;
    method<void (*)(void *)>(client_user, USER_LOG_OFF)(client_user);
    for (int i = 0; i < 40; ++i) { look(refused); usleep(15000); }
    return was_refused ? "Steam refused the session" : "Steam did not answer in time for the game";
}

}

void gp_host::expect()
{
    std::lock_guard<std::mutex> hold(lock);
    if (state != NONE || decided) return;
    state = COMING;
    announced = std::chrono::steady_clock::now();
}

void gp_host::give_up(const char *why)
{
    gameport_trace("official Steam client: not used, %s", why);
    set(FAILED);
}

void gp_host::start(const char *folder, const char *home, const char *certificates, const char *token, const char *account, uint64_t steam_id, uint32_t app_id)
{
    {
        std::lock_guard<std::mutex> hold(lock);
        if (state != COMING || decided) return;
        started = true;
    }
    // One copy, wiped by [run] once the client has it.
    std::shared_ptr<Order> order = std::make_shared<Order>();
    order->folder = folder;
    order->home = home;
    order->certificates = certificates;
    order->token = token;
    order->account = account;
    order->steam_id = steam_id;
    order->app_id = app_id;
    std::thread([order]() {
        const char *wrong = run(*order);
        wipe(order->token);
        if (wrong) gp_host::give_up(wrong);
    }).detach();
}

bool gp_host::outcome()
{
    std::unique_lock<std::mutex> hold(lock);
    changed.wait(hold, [] { return state != COMING; });
    return state == READY;
}

void *gp_host::function(const char *name)
{
    std::unique_lock<std::mutex> hold(lock);
    if (!decided) {
        if (state == COMING) {
            gameport_trace("official Steam client: the game waits for it");
            changed.wait_until(hold, announced + std::chrono::seconds(GAME_WAITS_SECONDS), [] { return state != COMING; });
        }
        decided = true;
        passes_on = state == READY;
        if (state != NONE) gameport_trace("official Steam client: %s", passes_on ? "answers the game" : "GamePort's own answers in its place");
        if (!passes_on) {
            stop = true;
            // One that was started says it itself, once it has left Steam.
            if (state == COMING && !started) {
                state = FAILED;
                changed.notify_all();
            }
        }
    }
    return passes_on ? dlsym(client, name) : nullptr;
}

bool gp_host::passes()
{
    return passes_on;
}

static std::string text(JNIEnv *env, jstring from)
{
    if (!from) return std::string();
    const char *chars = env->GetStringUTFChars(from, nullptr);
    std::string out = chars ? chars : "";
    if (chars) env->ReleaseStringUTFChars(from, chars);
    return out;
}

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_expect(JNIEnv *, jclass) { gp_host::expect(); }

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_giveUp(JNIEnv *env, jclass, jstring why) { gp_host::give_up(text(env, why).c_str()); }

extern "C" JNIEXPORT jboolean JNICALL Java_app_gameport_hook_SteamHost_outcome(JNIEnv *, jclass) { return gp_host::outcome() ? JNI_TRUE : JNI_FALSE; }

extern "C" JNIEXPORT jint JNICALL Java_app_gameport_hook_SteamHost_failure(JNIEnv *, jclass) { return failure; }

extern "C" JNIEXPORT jint JNICALL Java_app_gameport_hook_SteamHost_refusal(JNIEnv *, jclass) { return refusal; }

extern "C" JNIEXPORT void JNICALL Java_app_gameport_hook_SteamHost_start(JNIEnv *env, jclass, jstring folder, jstring home, jstring certificates, jstring token, jstring account, jlong steam_id, jint app_id)
{
    std::string secret = text(env, token);
    gp_host::start(text(env, folder).c_str(), text(env, home).c_str(), text(env, certificates).c_str(), secret.c_str(), text(env, account).c_str(), (uint64_t)steam_id, (uint32_t)app_id);
    wipe(secret);
}
