// A small "game" for the trial: speaks to Steam only through a real libsteam_api.so, as a game does.
#include "steam_api.h"
#include "isteamnetworkingsockets.h"
#include "isteamnetworkingutils.h"
#include "isteamnetworkingmessages.h"
#include "calls_played.h"
#include <arpa/inet.h>
#include <dlfcn.h>
#include <jni.h>
#include <thread>
#include <atomic>
#include <vector>
#include <chrono>
#include <map>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unistd.h>

extern "C" int SteamAPI_InitFlat(char *);
static const auto from = std::chrono::steady_clock::now();
#define SAY(...) do { printf("[game %6.2f] ", std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count()); printf(__VA_ARGS__); puts(""); } while (0)
static void memory(const char *when)
{
    FILE *f = fopen("/proc/self/smaps_rollup", "r"); char l[200]; long pss = 0, priv = 0, v;
    while (f && fgets(l, sizeof l, f)) { if (sscanf(l, "Pss: %ld", &v) == 1) pss = v; if (sscanf(l, "Private_Dirty: %ld", &v) == 1) priv = v; }
    if (f) fclose(f);
    int threads = 0; f = fopen("/proc/self/status", "r"); while (f && fgets(l, sizeof l, f)) sscanf(l, "Threads: %d", &threads); if (f) fclose(f);
    SAY("memory %s: PSS %.1f MB, private dirty %.1f MB, %d threads", when, pss / 1024.0, priv / 1024.0, threads);
}

// What the hook of GamePort does (SteamHost.java), through the same functions, with a Java environment that only knows texts.
// GAME_DUO=<folder that holds Valve's libsteamclient.so>, GAME_DUO_HOME, GAME_DUO_CERTS, GAME_DUO_AS (nobody, or the number of an account), GAME_DUO_DELAY (ms).
struct Hook {
    void *shim = nullptr;
    template <class F> F of(const char *name) { return (F)dlsym(shim, (std::string("Java_app_gameport_hook_SteamHost_") + name).c_str()); }
    JNINativeInterface table = {};
    JNIEnv env;
    void begin()
    {
        if (!getenv("GAME_DUO")) return;
        table.GetStringUTFChars = [](JNIEnv *, jstring text, jboolean *) -> const char * { return (const char *)text; };
        table.ReleaseStringUTFChars = [](JNIEnv *, jstring, const char *) {};
        env.functions = &table;
        shim = dlopen("libsteamclient.so", RTLD_NOW);
        if (!shim) { SAY("no shim: %s", dlerror()); return; }
        of<void (*)(JNIEnv *, jclass)>("expect")(&env, nullptr);
        std::thread([this] {
            usleep(1000 * atoi(getenv("GAME_DUO_DELAY") ? getenv("GAME_DUO_DELAY") : "0"));
            const char *as = getenv("GAME_DUO_AS");
            const jlong id = !as || !strcmp(as, "nobody") ? (jlong)((1ull << 56) | (10ull << 52)) : (jlong)strtoull(as, 0, 10);
            of<void (*)(JNIEnv *, jclass, jstring, jstring, jstring, jstring, jstring, jlong, jint)>("start")(&env, nullptr, (jstring)getenv("GAME_DUO"), (jstring)getenv("GAME_DUO_HOME"),
                (jstring)getenv("GAME_DUO_CERTS"), (jstring) "", (jstring) "", id, 480);
            for (int i = 0; getenv("GAME_WATCH") && i < 4000 && !watch_client(); ++i) usleep(100);
            const bool ready = of<jboolean (*)(JNIEnv *, jclass)>("outcome")(&env, nullptr);
            SAY("hook: ready %d, reason %d, refusal %d", ready, of<jint (*)(JNIEnv *, jclass)>("failure")(&env, nullptr), of<jint (*)(JNIEnv *, jclass)>("refusal")(&env, nullptr));
        }).detach();
    }
    void leave() { if (shim) { const auto a = std::chrono::steady_clock::now(); of<void (*)(JNIEnv *, jclass, jint)>("leave")(&env, nullptr, 800); SAY("hook: left in %.2f s", std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count()); } }
};

struct Game {
    std::map<std::string, int> got;
    int received = 0;
    HSteamNetConnection server = 0;
    CSteamID lobby;
    CCallResult<Game, LobbyMatchList_t> list;
    CCallResult<Game, LobbyCreated_t> created;
    CCallResult<Game, LobbyEnter_t> entered;
    CCallResult<Game, NumberOfCurrentPlayers_t> players;
    CCallResult<Game, ClanOfficerListResponse_t> clan;
    void onList(LobbyMatchList_t *p, bool bad) { ++got["call result: lobby list"]; SAY("lobby list: failed %d, %u lobbies", bad, bad ? 0 : p->m_nLobbiesMatching);
        if (!bad) for (uint32 i = 0; i < p->m_nLobbiesMatching && i < 3; ++i) { CSteamID l = SteamMatchmaking()->GetLobbyByIndex(i); SAY("  lobby %u: members %d of %d", i, SteamMatchmaking()->GetNumLobbyMembers(l), SteamMatchmaking()->GetLobbyMemberLimit(l)); } }
    void onCreated(LobbyCreated_t *p, bool bad) { ++got["call result: lobby created"]; lobby = bad ? CSteamID() : CSteamID(p->m_ulSteamIDLobby); SAY("lobby created: failed %d, result %d, lobby %s", bad, bad ? -1 : p->m_eResult, lobby.IsValid() ? "given" : "none"); }
    void onEntered(LobbyEnter_t *p, bool bad) { ++got["call result: lobby entered"]; SAY("lobby entered: failed %d, response %u", bad, bad ? 0 : p->m_EChatRoomEnterResponse); }
    void onPlayers(NumberOfCurrentPlayers_t *p, bool bad) { ++got["call result of ours: players"]; SAY("ours, number of players: failed %d, success %d", bad, p->m_bSuccess); }
    void onClan(ClanOfficerListResponse_t *p, bool bad) { ++got["call result of ours: clan"]; SAY("ours, clan officers: failed %d, success %d", bad, p->m_bSuccess); }
    STEAM_CALLBACK(Game, cbEnter, LobbyEnter_t) { ++got["callback LobbyEnter"]; }
    STEAM_CALLBACK(Game, cbData, LobbyDataUpdate_t) { ++got["callback LobbyDataUpdate"]; }
    STEAM_CALLBACK(Game, cbChat, LobbyChatUpdate_t) { ++got["callback LobbyChatUpdate"]; }
    STEAM_CALLBACK(Game, cbCreated, LobbyCreated_t) { ++got["callback LobbyCreated"]; }
    STEAM_CALLBACK(Game, cbStats, UserStatsReceived_t) { ++got["callback UserStatsReceived"]; }
    STEAM_CALLBACK(Game, cbJoin, GameLobbyJoinRequested_t) {
        ++got["callback LobbyJoinRequested"]; const uint64 before = pParam->m_steamIDLobby.ConvertToUint64();
        SteamMatchmaking()->JoinLobby(pParam->m_steamIDLobby); // the first online call, made while the message is read
        SAY("join request: lobby %llu, friend %llu, the same after the call %d", before, pParam->m_steamIDFriend.ConvertToUint64(), before == pParam->m_steamIDLobby.ConvertToUint64());
    }
    STEAM_CALLBACK(Game, cbConnected, SteamServersConnected_t) { ++got["callback SteamServersConnected"]; }
    STEAM_CALLBACK(Game, cbFailure, SteamServerConnectFailure_t) { ++got["callback SteamServerConnectFailure"]; }
    STEAM_CALLBACK(Game, cbPersona, PersonaStateChange_t) { ++got["callback PersonaStateChange"]; }
    STEAM_CALLBACK(Game, cbAuth, SteamNetAuthenticationStatus_t) { ++got["callback NetAuthenticationStatus"]; SAY("network certificate: %d %s", pParam->m_eAvail, pParam->m_debugMsg); }
    STEAM_CALLBACK(Game, cbRelay, SteamRelayNetworkStatus_t) { ++got["callback RelayNetworkStatus"]; SAY("relay network: %d (config %d, any relay %d) %s", pParam->m_eAvail, pParam->m_eAvailNetworkConfig, pParam->m_eAvailAnyRelay, pParam->m_debugMsg); }
    STEAM_CALLBACK(Game, cbStatus, SteamNetConnectionStatusChangedCallback_t) {
        ++got["callback ConnectionStatusChanged"];
        SAY("connection %u: state %d -> %d %s", pParam->m_hConn, pParam->m_eOldState, pParam->m_info.m_eState, pParam->m_info.m_szEndDebug);
        if (pParam->m_info.m_hListenSocket && pParam->m_info.m_eState == k_ESteamNetworkingConnectionState_Connecting) { server = pParam->m_hConn; SAY("accept: %d", SteamNetworkingSockets()->AcceptConnection(server)); }
    }
    void spin(double seconds, bool frames = true) { for (int i = 0; i < seconds * 100; ++i) { if (frames) SteamAPI_RunCallbacks(); usleep(10000); } }
};

int main(int count, char **args)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string what = count > 1 ? args[1] : "all";
    const double early = getenv("GAME_WAIT") ? atof(getenv("GAME_WAIT")) : 0;
    memory("before Steam");
    static Hook hook;
    hook.begin();
    if (getenv("GAME_INIT_AFTER")) usleep(1000 * atoi(getenv("GAME_INIT_AFTER")));
    std::thread([] { for (;;) { const char *app = getenv("SteamAppId"); if (!app || strcmp(app, "480")) SAY("THE GAME LOST ITS NUMBER"); usleep(200); } }).detach();
    char error[1024] = {};
    if (SteamAPI_InitFlat(error) != 0) { SAY("init failed: %s", error); return 1; }
    SAY("init ok, pipe %d user %d, app %u, name set %d, logged on %d", SteamAPI_GetHSteamPipe(), SteamAPI_GetHSteamUser(), SteamUtils()->GetAppID(), *SteamFriends()->GetPersonaName() != 0, SteamUser()->BLoggedOn());
    Game game;
    if (getenv("GAME_PRESENCE")) { SteamFriends()->SetRichPresence("status", "one"); SteamFriends()->SetRichPresence("connect", "two"); }
    game.spin(early);
    if (getenv("GAME_THREADS")) {
        // Several threads make their first online call at once.
        std::vector<std::thread> all; std::atomic<int> valve{0};
        for (int i = 0; i < 8; ++i) all.emplace_back([i, &valve] { const auto a = std::chrono::steady_clock::now(); usleep(i * 3000); if (i % 2) SteamMatchmaking()->GetFavoriteGameCount(); else SteamNetworkingUtils()->GetLocalTimestamp(); const double w = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count(); if (w > 4.3) SAY("WAITED %.1f", w); });
        for (auto &t : all) t.join();
        SAY("8 threads done");
    }
    SteamNetworkingUtils()->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
    ISteamMatchmaking *m = SteamMatchmaking();
    const CSteamID me = SteamUser()->GetSteamID();
    {
        ISteamClient *c = SteamClient(); const HSteamUser u = SteamAPI_GetHSteamUser(); const HSteamPipe p = SteamAPI_GetHSteamPipe();
        SAY("the old getter gives the same lobbies: %d", c->GetISteamMatchmaking(u, p, STEAMMATCHMAKING_INTERFACE_VERSION) == c->GetISteamGenericInterface(u, p, STEAMMATCHMAKING_INTERFACE_VERSION));
    }

    if (what == "poll") {
        // A game that asks for its result by itself, with and without its messages being read.
        for (int frames = 0; frames < 2; ++frames) {
            const SteamAPICall_t made = m->RequestLobbyList(); bool bad = false; int i = 0;
            for (; i < 2000 && !SteamUtils()->IsAPICallCompleted(made, &bad); ++i) { if (frames) SteamAPI_RunCallbacks(); usleep(10000); }
            SAY("polling, messages read %d: finished after %d ms, failed %d, reason %d", frames, i * 10, bad, getenv("GAME_REASON") ? SteamUtils()->GetAPICallFailureReason(made) : -9);
            LobbyMatchList_t list; bool worse = false; const bool given = SteamUtils()->GetAPICallResult(made, &list, sizeof list, LobbyMatchList_t::k_iCallback, &worse);
            SAY("polling: result given %d, failed %d, lobbies %d", given, worse, given ? list.m_nLobbiesMatching : -1);
        }
    }

    if (what == "edge") {
        void *shim = dlopen("libsteamclient.so", RTLD_NOW);
        auto get = (bool (*)(HSteamPipe, CallbackMsg_t *))dlsym(shim, "Steam_BGetCallback"); auto drop = (void (*)(HSteamPipe))dlsym(shim, "Steam_FreeLastCallback");
        auto pipe = (HSteamPipe (*)())dlsym(shim, "Steam_CreateSteamPipe"); auto join = (HSteamUser (*)(HSteamPipe))dlsym(shim, "Steam_ConnectToGlobalUser");
        const SteamAPICall_t made = m->CreateLobby(k_ELobbyTypePrivate, 2);
        SAY("failure reason: of the client's call %d, of a number nobody gave %d", SteamUtils()->GetAPICallFailureReason(made), SteamUtils()->GetAPICallFailureReason(0x123456789ull));
        // Another pipe frees while a message of the client is held on the game's: the message must stay whole.
        const HSteamPipe mine = SteamAPI_GetHSteamPipe(), other = pipe(); join(other);
        int seen = 0, whole = 0;
        for (int i = 0; i < 1400; ++i) {
            CallbackMsg_t one;
            while (get(mine, &one)) { std::string copy((char *)one.m_pubParam, one.m_cubParam); for (int j = 0; j < 3; ++j) drop(other); ++seen; whole += !memcmp(copy.data(), one.m_pubParam, one.m_cubParam); drop(mine); }
            static bool done = false; bool bad = false;
            if (!done && SteamUtils()->IsAPICallCompleted(made, &bad)) {
                done = true; const int before = SteamUtils()->GetAPICallFailureReason(made); LobbyCreated_t what;
                const bool given = SteamUtils()->GetAPICallResult(made, &what, sizeof what, what.k_iCallback, &bad);
                SAY("failure reason: of the call once finished %d, then its result %d (failed %d), then %d", before, given, bad, SteamUtils()->GetAPICallFailureReason(made));
            }
            usleep(10000);
        }
        SAY("messages with another pipe freeing: %d, whole %d", seen, whole);
    }

    if (what == "all" || what == "lobby") {
        game.players.Set(SteamUserStats()->GetNumberOfCurrentPlayers(), &game, &Game::onPlayers);
        m->AddRequestLobbyListResultCountFilter(5);
        const SteamAPICall_t a = m->RequestLobbyList();
        const SteamAPICall_t o = SteamFriends()->RequestClanOfficerList(CSteamID((uint64)103582791429521412ull));
        const SteamAPICall_t b = m->CreateLobby(k_ELobbyTypePrivate, 2);
        SAY("call numbers: list %s, ours %s, create %s, all different %d", a ? "set" : "0", o ? "set" : "0", b ? "set" : "0", a != b && a != o && b != o);
        if (a) game.list.Set(a, &game, &Game::onList);
        if (o) game.clan.Set(o, &game, &Game::onClan);
        if (b) game.created.Set(b, &game, &Game::onCreated);
        game.spin(atof(getenv("GAME_LOBBY") ? getenv("GAME_LOBBY") : "6"));
        if (game.lobby.IsValid()) {
            m->SetLobbyData(game.lobby, "trial", "1");
            SAY("owner is the game's player: %d, members %d, first member is the player: %d, data %s", m->GetLobbyOwner(game.lobby) == me, m->GetNumLobbyMembers(game.lobby), m->GetLobbyMemberByIndex(game.lobby, 0) == me, m->GetLobbyData(game.lobby, "trial"));
            game.spin(2);
            m->LeaveLobby(game.lobby);
        }
        const CSteamID other((uint32)1234567, k_EUniversePublic, k_EAccountTypeIndividual);
        SAY("name of another player: '%s', asking for it: %d, avatar %d", SteamFriends()->GetFriendPersonaName(other), SteamFriends()->RequestUserInformation(other, false), SteamFriends()->GetMediumFriendAvatar(other));
    }
    if (what == "all" || what == "net") {
        ISteamNetworkingSockets *s = SteamNetworkingSockets();
        SteamNetworkingIdentity self;
        SAY("identity known to the network: %d, the game's player: %d", s->GetIdentity(&self), self.GetSteamID() == me);
        SteamNetworkingIPAddr at; at.SetIPv4(INADDR_LOOPBACK, 27333);
        HSteamListenSocket listening = s->CreateListenSocketIP(at, 0, nullptr);
        HSteamNetConnection out = s->ConnectByIPAddress(at, 0, nullptr);
        SAY("listening %u, connecting %u", listening, out);
        game.spin(2);
        int64 number = 0;
        const EResult sent = s->SendMessageToConnection(out, "hello", 6, k_nSteamNetworkingSend_Reliable, &number);
        game.spin(1);
        SteamNetworkingMessage_t *in = nullptr;
        const int n = game.server ? s->ReceiveMessagesOnConnection(game.server, &in, 1) : -1;
        SAY("send %d, received %d: %s", sent, n, n > 0 ? (const char *)in->m_pData : "nothing");
        if (n > 0) { ++game.received; in->Release(); }
        s->CloseConnection(out, 0, nullptr, false); if (game.server) s->CloseConnection(game.server, 0, nullptr, false);
        SteamNetworkingUtils()->InitRelayNetworkAccess();
        SAY("P2P listen: %u", s->CreateListenSocketP2P(0, 0, nullptr));
        game.spin(atof(getenv("GAME_RELAY") ? getenv("GAME_RELAY") : "8"));
        SteamNetworkPingLocation_t here; const float age = SteamNetworkingUtils()->GetLocalPingLocation(here);
        SteamRelayNetworkStatus_t relay; SAY("relay status %d, places measured: %d, data centres known %d", SteamNetworkingUtils()->GetRelayNetworkStatus(&relay), age >= 0, SteamNetworkingUtils()->GetPOPCount());
        char hi[] = "hi"; SAY("old P2P send: %d", SteamNetworking()->SendP2PPacket(CSteamID((uint32)1234567, k_EUniversePublic, k_EAccountTypeIndividual), hi, 3, k_EP2PSendReliable));
        game.spin(1);
    }
    SAY("at the end: name set %d, logged on %d, same player %d", *SteamFriends()->GetPersonaName() != 0, SteamUser()->BLoggedOn(), SteamUser()->GetSteamID() == me);
    for (auto &g : game.got) SAY("%s: %d", g.first.c_str(), g.second);
    if (getenv("GAME_WATCH")) for (auto &c : watched) SAY("sent by the client: %s %d", c.name, c.count.load());
    memory("at the end");
    if (!getenv("GAME_SHUTDOWN")) hook.leave();
    if (getenv("GAME_SHUTDOWN")) { SteamAPI_Shutdown(); SAY("shutdown done"); sleep(1); }
    _exit(0);
}
