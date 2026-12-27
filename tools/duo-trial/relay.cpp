// Does Valve's Android library, inside our own process, get its place on Steam's network? Signed in as an anonymous game server, which the public interface offers: no account.
// relay <library> listen      prints the number of the server
// relay <library> <number>    connects to it through Steam's relays and sends a word
#include "steam_api.h"
#include "isteamgameserver.h"
#include "isteamnetworkingsockets.h"
#include "isteamnetworkingutils.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static ISteamNetworkingSockets *sockets; static HSteamNetConnection last;
int main(int, char **a)
{
    setvbuf(stdout, 0, _IONBF, 0);
    void *h = dlopen(a[1], RTLD_NOW | RTLD_LOCAL); if (!h) { puts(dlerror()); return 1; }
    auto create = (void *(*)(const char *, int *))dlsym(h, "CreateInterface");
    auto next = (bool (*)(HSteamPipe, CallbackMsg_t *))dlsym(h, "Steam_BGetCallback"); auto done = (void (*)(HSteamPipe))dlsym(h, "Steam_FreeLastCallback");
    auto client = (ISteamClient *)create("SteamClient023", 0);
    HSteamPipe own = 0; ((HSteamUser (*)(HSteamPipe *))dlsym(h, "Steam_CreateGlobalUser"))(&own); // never signed in
    void *engine = create("CLIENTENGINE_INTERFACE_VERSION005", 0);
    const auto name = [&](HSteamPipe p) {
        void *tools = ((void *(*)(void *, HSteamPipe))(*(void ***)engine)[14])(engine, p);
        ((void (*)(void *, uint32, bool))(*(void ***)tools)[18])(tools, 480, true);
    };
    name(own);
    { HSteamPipe game = client->CreateSteamPipe(); HSteamUser g = client->ConnectToGlobalUser(game); name(game); auto n = (ISteamNetworkingUtils *)client->GetISteamGenericInterface(g, game, "SteamNetworkingUtils004"); if (n) n->InitRelayNetworkAccess(); }
    HSteamPipe pipe = 0; HSteamUser user = client->CreateLocalUser(&pipe, k_EAccountTypeGameServer);
    auto server = client->GetISteamGameServer(user, pipe, "SteamGameServer015");
    name(pipe);
    printf("pipe %d user %d server %d\n", pipe, user, !!server); if (!server) return 1;
    void **t = *(void ***)server;
    printf("init %d\n", ((bool (*)(void *, uint32, uint16, uint16, uint32, AppId_t, const char *))t[0])(server, 0, 0, 0xffff, 1, 480, "1.0.0.0"));
    server->SetProduct("trial"); server->SetGameDescription("trial"); server->SetDedicatedServer(true); server->LogOnAnonymous();
    setenv("SteamAppId", "480", 1); setenv("SteamGameId", "480", 1);
    { auto u = (ISteamUtils *)client->GetISteamGenericInterface(user, pipe, "SteamUtils010"); printf("app %u\n", u ? (*(uint32 (***)(void *))u)[9](u) : 0); }
    sockets = (ISteamNetworkingSockets *)client->GetISteamGenericInterface(user, pipe, "SteamNetworkingSockets012");
    // auto utils = (ISteamNetworkingUtils *)client->GetISteamGenericInterface(client->ConnectToGlobalUser(pipe), pipe, "SteamNetworkingUtils004");
    sockets->InitAuthentication();
    const bool listening = !strcmp(a[2], "listen"); bool asked = false, sent = false; int cert = -1;
    for (int i = 0; i < 9000; ++i) {
        ((void (*)(void *))(*(void ***)engine)[19])(engine);
        CallbackMsg_t m;
        while (next(pipe, &m)) {
            if (m.m_iCallback == 101) puts("signed in");
            if (m.m_iCallback == 102 || m.m_iCallback == 103) printf("callback %d\n", m.m_iCallback);
            if (m.m_iCallback == SteamNetConnectionStatusChangedCallback_t::k_iCallback) {
                auto c = (SteamNetConnectionStatusChangedCallback_t *)m.m_pubParam;
                printf("connection: state %d -> %d %s\n", c->m_eOldState, c->m_info.m_eState, c->m_info.m_szEndDebug);
                if (c->m_info.m_eState == 1 && listening) printf("accept %d\n", sockets->AcceptConnection(c->m_hConn));
                last = c->m_hConn;
                if (c->m_info.m_eState == 3 && !listening) sent = sockets->SendMessageToConnection(last, "hello through Steam", 20, 8, 0) == 1;
            }
            done(pipe);
        }
        SteamNetAuthenticationStatus_t s; const int now = sockets->GetAuthenticationStatus(&s);
        if (now != cert) { cert = now; printf("network certificate %d %s\n", now, s.m_debugMsg); }
        if (server->BLoggedOn() && cert == 100 && !asked) {
            asked = true;
            if (listening) printf("listen %d\nnumber %llu\n", sockets->CreateListenSocketP2P(0, 0, 0) != 0, (unsigned long long)server->GetSteamID().ConvertToUint64());
            else { SteamNetworkingIdentity to; to.SetSteamID64(strtoull(a[2], 0, 10)); last = sockets->ConnectP2P(to, 0, 0, 0); printf("connect %d\n", last != 0); }
        }
        SteamNetworkingMessage_t *in = nullptr;
        if (last && sockets->ReceiveMessagesOnConnection(last, &in, 1) > 0) {
            char text[2048]; sockets->GetDetailedConnectionStatus(last, text, sizeof text);
            printf("received: %s\n", (const char *)in->m_pData);
            for (char *l = strtok(text, "\n"); l; l = strtok(0, "\n")) if (strstr(l, "ransport") || strstr(l, "outer") || strstr(l, "elay") || strstr(l, "ing:")) puts(l);
            if (listening) sockets->SendMessageToConnection(last, "answer", 7, 8, 0);
            for (int j = 0; j < 200; ++j) usleep(10000);
            server->LogOff(); _exit(0);
        }
        usleep(10000);
    }
    puts("time over"); _exit(2);
}
