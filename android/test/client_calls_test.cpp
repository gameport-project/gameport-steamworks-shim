// Asks the built library what a game asks, on an arm64 device or emulator, without an account (android/test_client_calls.sh).
// Everything goes through CreateInterface and the slots of the tables, as a game's own libsteam_api.so does.
// client_calls_test <library> [topic]: prints one line per check, returns the number that failed.
#include "base.h"
#include <cstdio>
#include <dlfcn.h>
#include <unistd.h>

static int bad = 0;
static const char *only = nullptr;
static const char *topic = "";
static int pipe_ = 0, user_ = 0;
static ISteamClient *client = nullptr;
static bool (*next_callback)(int, void *);
static void (*free_callback)(int);
static bool (*call_result)(int, SteamAPICall_t, void *, int, int, bool *);

static void check(const char *name, bool good) {
    printf("%s %s: %s\n", good ? "PASS" : "FAIL", topic, name);
    fflush(stdout);
    if (!good) ++bad;
}
static bool in(const char *name) { topic = name; return !only || !strcmp(only, name); }
template <class T> static T *ask(const char *version) { return (T *)client->GetISteamGenericInterface(user_, pipe_, version); }

struct Message { HSteamUser user; int id; uint8 *data; int size; };

// Waits up to three seconds for the answer to a call. True when it came, with the right number and size.
template <class T> static bool answered(SteamAPICall_t call, T *out) {
    if (!call) return false;
    for (int i = 0; i < 150; ++i) {
        Message message;
        while (next_callback(pipe_, &message)) {
            bool mine = false;
            if (message.id == SteamAPICallCompleted_t::k_iCallback) {
                const SteamAPICallCompleted_t done = *(SteamAPICallCompleted_t *)message.data;
                if (done.m_hAsyncCall == call) {
                    bool failed = true;
                    mine = done.m_iCallback == T::k_iCallback && done.m_cubParam == sizeof(T) && call_result(pipe_, call, out, sizeof(T), T::k_iCallback, &failed) && !failed;
                    free_callback(pipe_);
                    return mine;
                }
            }
            free_callback(pipe_);
        }
        usleep(20000);
    }
    return false;
}
// The same for something that is told to everybody.
template <class T> static bool told(T *out) {
    for (int i = 0; i < 100; ++i) {
        Message message;
        while (next_callback(pipe_, &message)) {
            const bool mine = message.id == T::k_iCallback && message.size == sizeof(T);
            if (mine) *out = *(T *)message.data;
            free_callback(pipe_);
            if (mine) return true;
        }
        usleep(20000);
    }
    return false;
}

static int freed = 0;
static void free_once(SteamNetworkingMessage_t *) { ++freed; }

int main(int count, char **args) {
    void *library = dlopen(args[1], RTLD_NOW);
    if (!library) { puts(dlerror()); return 1; }
    if (count > 2) only = args[2];
    auto create = (void *(*)(const char *, int *))dlsym(library, "CreateInterface");
    next_callback = (decltype(next_callback))dlsym(library, "Steam_BGetCallback");
    free_callback = (decltype(free_callback))dlsym(library, "Steam_FreeLastCallback");
    call_result = (decltype(call_result))dlsym(library, "Steam_GetAPICallResult");
    client = (ISteamClient *)create(STEAMCLIENT_INTERFACE_VERSION, nullptr);
    pipe_ = client->CreateSteamPipe();
    user_ = client->ConnectToGlobalUser(pipe_);

    if (in("exports")) {
        int code = 5;
        check("a known version writes 0", create("SteamClient023", &code) && code == 0);
        code = 5;
        check("an unknown name writes 1", !create("NoSuchThing001", &code) && code == 1);
        check("the crash report call is there", dlsym(library, "Breakpad_SteamSendMiniDump") != nullptr);
        const int another = ((int (*)())dlsym(library, "Steam_CreateSteamPipe"))();
        check("a pipe and its user", another && ((int (*)(int))dlsym(library, "Steam_ConnectToGlobalUser"))(another));
        ((void (*)(int, int))dlsym(library, "Steam_ReleaseUser"))(another, user_);
        check("the pipe is given back once", ((bool (*)(int))dlsym(library, "Steam_BReleaseSteamPipe"))(another) && !((bool (*)(int))dlsym(library, "Steam_BReleaseSteamPipe"))(another));
        int made = 0;
        check("a pipe made with the user", ((int (*)(int *))dlsym(library, "Steam_CreateGlobalUser"))(&made) && made);
        client->BReleaseSteamPipe(made);
    }

    if (in("tables")) {
        // Slots read in the tables of Valve's own Android client.
        auto user22 = ask<ISteamUser022>("SteamUser022");
        auto user23 = ask<ISteamUser>("SteamUser023");
        char folder[512] = {}, other[512] = {};
        check("SteamUser022 GetUserDataFolder", user22->GetUserDataFolder(folder, sizeof folder) && user23->GetUserDataFolder(other, sizeof other) && !strcmp(folder, other) && folder[0]);
        check("SteamUser022 GetPlayerSteamLevel", user22->GetPlayerSteamLevel() == user23->GetPlayerSteamLevel());
        auto client22 = (ISteamClient022 *)create("SteamClient022", nullptr);
        check("SteamClient022 pages", client22->GetISteamHTMLSurface(user_, pipe_, STEAMHTMLSURFACE_INTERFACE_VERSION) == ask<ISteamHTMLSurface>(STEAMHTMLSURFACE_INTERFACE_VERSION));
        check("SteamClient022 music remote", client22->GetISteamMusicRemote(user_, pipe_, STEAMMUSICREMOTE_INTERFACE_VERSION) == ask<ISteamMusicRemote>(STEAMMUSICREMOTE_INTERFACE_VERSION));
        check("SteamClient022 inventory", client22->GetISteamInventory(user_, pipe_, STEAMINVENTORY_INTERFACE_VERSION) == ask<ISteamInventory>(STEAMINVENTORY_INTERFACE_VERSION));
        for (const char *version : {"SteamNetworkingSockets010", "SteamNetworkingSockets011"}) {
            auto sockets = ask<ISteamNetworkingSockets011>(version);
            const HSteamNetPollGroup group = sockets->CreatePollGroup();
            SteamNetworkingIdentity me;
            check(version, sockets->GetIdentity(&me) && me.GetSteamID() == user23->GetSteamID() && group && sockets->DestroyPollGroup(group) && !sockets->DestroyPollGroup(group));
        }
        auto ugc = ask<ISteamUGC011>("STEAMUGC_INTERFACE_VERSION011");
        PublishedFileId_t item = 7;
        UGCQueryHandle_t query = ugc->CreateQueryUGCDetailsRequest(&item, 1);
        check("Workshop 011 query", query && ugc->ReleaseQueryUGCRequest(query) && !ugc->ReleaseQueryUGCRequest(query));
        query = ugc->CreateQueryAllUGCRequest(k_EUGCQuery_RankedByVote, k_EUGCMatchingUGCType_Items, 480, 480, (uint32)1); // slot 1 takes a page number
        check("Workshop 011 query by page", query && ugc->ReleaseQueryUGCRequest(query));
    }

    if (in("answers")) {
        auto friends = ask<ISteamFriends>(STEAMFRIENDS_INTERFACE_VERSION);
        const CSteamID me = ask<ISteamUser>("SteamUser023")->GetSteamID();
        FriendsGetFollowerCount_t followers;
        check("GetFollowerCount", answered(friends->GetFollowerCount(me), &followers) && followers.m_eResult == k_EResultFail && followers.m_steamID == me);
        FriendsIsFollowing_t following;
        check("IsFollowing", answered(friends->IsFollowing(me), &following) && following.m_eResult == k_EResultFail);
        FriendsEnumerateFollowingList_t list;
        check("EnumerateFollowingList", answered(friends->EnumerateFollowingList(0), &list) && list.m_eResult == k_EResultFail && !list.m_nResultsReturned);
        ClanOfficerListResponse_t officers;
        check("RequestClanOfficerList", answered(friends->RequestClanOfficerList(me), &officers) && !officers.m_bSuccess);
        DownloadClanActivityCountsResult_t activity;
        CSteamID clan = me;
        check("DownloadClanActivityCounts", answered(friends->DownloadClanActivityCounts(&clan, 1), &activity) && !activity.m_bSuccess);
        EquippedProfileItems_t items;
        check("RequestEquippedProfileItems", answered(friends->RequestEquippedProfileItems(me), &items) && items.m_eResult == k_EResultFail);
        JoinClanChatRoomCompletionResult_t room;
        check("JoinClanChatRoom", answered(friends->JoinClanChatRoom(me), &room) && room.m_eChatRoomEnterResponse == k_EChatRoomEnterResponseError);
        auto parties = ask<ISteamParties>(STEAMPARTIES_INTERFACE_VERSION);
        uint32 places = 9;
        check("GetNumAvailableBeaconLocations", !parties->GetNumAvailableBeaconLocations(&places) && !places);
        JoinPartyCallback_t joined;
        check("JoinParty", answered(parties->JoinParty(5), &joined) && joined.m_eResult == k_EResultFail && joined.m_ulBeaconID == 5);
        CreateBeaconCallback_t beacon;
        check("CreateBeacon", answered(parties->CreateBeacon(1, nullptr, "", ""), &beacon) && beacon.m_eResult == k_EResultFail);
        ChangeNumOpenSlotsCallback_t open;
        check("ChangeNumOpenSlots", answered(parties->ChangeNumOpenSlots(5, 1), &open) && open.m_eResult == k_EResultFail);
        PublishedFileId_t item = 7;
        StartPlaytimeTrackingResult_t start;
        check("StartPlaytimeTracking", answered(ask<ISteamUGC>(STEAMUGC_INTERFACE_VERSION)->StartPlaytimeTracking(&item, 1), &start) && start.m_eResult == k_EResultOK);
        auto apps = ask<ISteamApps>(STEAMAPPS_INTERFACE_VERSION);
        apps->RequestAppProofOfPurchaseKey(12);
        AppProofOfPurchaseKeyResponse_t key;
        check("RequestAppProofOfPurchaseKey", told(&key) && key.m_eResult == k_EResultFail && key.m_nAppID == 12);
        auto video = ask<ISteamVideo>(STEAMVIDEO_INTERFACE_VERSION);
        video->GetVideoURL(12);
        GetVideoURLResult_t url;
        check("GetVideoURL", told(&url) && url.m_eResult == k_EResultFail && url.m_unVideoAppID == 12);
        video->GetOPFSettings(12);
        GetOPFSettingsResult_t settings;
        check("GetOPFSettings", told(&settings) && settings.m_eResult == k_EResultFail);
        ask<ISteamNetworkingSockets>("SteamNetworkingSockets012")->InitAuthentication();
        SteamNetAuthenticationStatus_t status;
        check("InitAuthentication", told(&status) && status.m_eAvail == k_ESteamNetworkingAvailability_Current);
        check("a call that was never made", ask<ISteamUtils>(STEAMUTILS_INTERFACE_VERSION)->GetAPICallFailureReason(12345) == k_ESteamAPICallFailureInvalidHandle);
    }

    if (in("sockets")) {
        auto sockets = ask<ISteamNetworkingSockets>("SteamNetworkingSockets012");
        auto utils = ask<ISteamNetworkingUtils>("SteamNetworkingUtils004");
        HSteamNetConnection one = 0, two = 0;
        check("CreateSocketPair", sockets->CreateSocketPair(&one, &two, false, nullptr, nullptr) && one && two);
        check("CreateSocketPair without room for the second", !sockets->CreateSocketPair(&one, nullptr, false, nullptr, nullptr));
        static char text[] = "hello";
        SteamNetworkingMessage_t *message = utils->AllocateMessage(0);
        message->m_pData = text;
        message->m_cbSize = sizeof text;
        message->m_conn = one;
        message->m_nFlags = k_nSteamNetworkingSend_Reliable;
        message->m_pfnFreeData = free_once;
        int64 result = 0;
        sockets->SendMessages(1, &message, &result);
        check("the game's own data is freed once", freed == 1);
        message = utils->AllocateMessage(3);
        message->m_conn = 0x7ffffff0; // nobody
        sockets->SendMessages(1, &message, &result);
        check("a message to nobody", result == -k_EResultInvalidParam);
        const HSteamNetPollGroup first = sockets->CreatePollGroup(), second = sockets->CreatePollGroup();
        SteamNetworkingMessage_t *got = nullptr;
        sockets->SetConnectionPollGroup(two, first);
        sockets->SetConnectionPollGroup(two, second);
        sockets->SendMessageToConnection(one, text, sizeof text, k_nSteamNetworkingSend_Reliable, nullptr);
        Message callback;
        for (int i = 0; i < 25; ++i) { while (next_callback(pipe_, &callback)) free_callback(pipe_); usleep(20000); }
        check("a connection leaves its old group", sockets->ReceiveMessagesOnPollGroup(first, &got, 1) == 0);
        check("and is in the new one", sockets->ReceiveMessagesOnPollGroup(second, &got, 1) == 1);
        if (got) got->Release();
        sockets->SetConnectionPollGroup(two, k_HSteamNetPollGroup_Invalid);
        sockets->SendMessageToConnection(one, text, sizeof text, k_nSteamNetworkingSend_Reliable, nullptr);
        for (int i = 0; i < 25; ++i) { while (next_callback(pipe_, &callback)) free_callback(pipe_); usleep(20000); }
        check("and in none when told so", sockets->ReceiveMessagesOnPollGroup(second, &got, 1) == 0 && sockets->ReceiveMessagesOnConnection(two, &got, 1) == 1);
        SteamNetAuthenticationStatus_t status;
        memset(&status, 1, sizeof status);
        check("GetAuthenticationStatus fills the details", sockets->GetAuthenticationStatus(&status) == status.m_eAvail && !strcmp(status.m_debugMsg, "OK"));
        SteamNetworkPingLocation_t place, same;
        memset(&place, 1, sizeof place);
        memset(&same, 2, sizeof same);
        check("ParsePingLocationString", utils->ParsePingLocationString("fra=10+2", place) && utils->ParsePingLocationString("fra=10+2", same) && !memcmp(&place, &same, sizeof same) && !utils->ParsePingLocationString("", place));
        SteamNetworkingIPAddr address;
        char written[SteamNetworkingIPAddr::k_cchMaxString] = {};
        const bool read = utils->SteamNetworkingIPAddr_ParseString(&address, "[fe80::5]:27015");
        utils->SteamNetworkingIPAddr_ToString(address, written, sizeof written, true);
        check("an IPv6 address with its port", read && !strcmp(written, "[fe80::5]:27015"));
        check("an IPv4 address with its port", utils->SteamNetworkingIPAddr_ParseString(&address, "1.2.3.4:80") && address.m_port == 80 && address.GetIPv4() == 0x01020304);
        check("no address", !utils->SteamNetworkingIPAddr_ParseString(&address, "[fe80::5]:x") && !utils->SteamNetworkingIPAddr_ParseString(&address, "hello"));
    }

    if (in("texts")) {
        auto utils = ask<ISteamUtils>(STEAMUTILS_INTERFACE_VERSION);
        char text[8] = "xxxxxxx";
        check("FilterText filters nothing", utils->FilterText(k_ETextFilteringContextChat, CSteamID(), "hello", text, sizeof text) == 0 && !strcmp(text, "hello"));
        check("FilterText of nothing", utils->FilterText(k_ETextFilteringContextChat, CSteamID(), "", text, sizeof text) == 0 && !text[0]);
        auto apps = ask<ISteamApps>(STEAMAPPS_INTERFACE_VERSION);
        strcpy(text, "xxxxxxx");
        check("GetLaunchCommandLine is empty", apps->GetLaunchCommandLine(text, sizeof text) == 0 && !text[0]);
        FILE *file = fopen("client_calls.txt", "w");
        fputs("test", file);
        fclose(file);
        const uint8 hash[20] = {0xa9, 0x4a, 0x8f, 0xe5, 0xcc, 0xb1, 0x9b, 0xa6, 0x1c, 0x4c, 0x08, 0x73, 0xd3, 0x91, 0xe9, 0x87, 0x98, 0x2f, 0xbb, 0xd3};
        FileDetailsResult_t details;
        check("GetFileDetails hash", answered(apps->GetFileDetails("client_calls.txt"), &details) && details.m_eResult == k_EResultOK && details.m_ulFileSize == 4 && !memcmp(details.m_FileSHA, hash, 20));
        check("GetFileDetails of nothing", answered(apps->GetFileDetails(nullptr), &details) && details.m_eResult == k_EResultFileNotFound);
        remove("client_calls.txt");
        auto friends = ask<ISteamFriends>(STEAMFRIENDS_INTERFACE_VERSION);
        const CSteamID me = ask<ISteamUser>("SteamUser023")->GetSteamID();
        friends->ClearRichPresence();
        check("SetRichPresence", friends->SetRichPresence("status", "in a match") && friends->GetFriendRichPresenceKeyCount(me) == 1);
        check("an empty value takes the key away", friends->SetRichPresence("status", "") && friends->GetFriendRichPresenceKeyCount(me) == 0);
        check("no key", !friends->SetRichPresence(nullptr, "x"));
        check("no older name", !friends->GetFriendPersonaNameHistory(me, 1)[0]);
        EChatEntryType type = k_EChatEntryTypeChatMsg;
        check("no message from a friend", !friends->GetFriendMessage(me, 0, text, sizeof text, &type) && type == k_EChatEntryTypeInvalid);
        auto stats = ask<ISteamUserStats>(STEAMUSERSTATS_INTERFACE_VERSION);
        int32 value = 77;
        check("GetUserStat of a statistic that does not exist", !stats->GetUserStat(me, "no such statistic", &value) && !stats->GetUserStat(me, "x", (int32 *)nullptr));
        auto music = ask<ISteamMusic>(STEAMMUSIC_INTERFACE_VERSION);
        music->SetVolume(0.25f);
        VolumeHasChanged_t volume;
        check("SetVolume tells the new one", told(&volume) && volume.m_flNewVolume == 0.25f);
        auto storage = ask<ISteamRemoteStorage>(STEAMREMOTESTORAGE_INTERFACE_VERSION);
        check("FileWriteStreamOpen without a name", storage->FileWriteStreamOpen(nullptr) == k_UGCFileStreamHandleInvalid);
        const UGCFileWriteStreamHandle_t stream = storage->FileWriteStreamOpen("client_calls.bin");
        check("FileWriteStreamWriteChunk", storage->FileWriteStreamWriteChunk(stream, "abc", 3) && !storage->FileWriteStreamWriteChunk(stream, "abc", -1) && !storage->FileWriteStreamWriteChunk(stream, nullptr, 3) && storage->FileWriteStreamCancel(stream));
        auto coordinator = ask<ISteamGameCoordinator>(STEAMGAMECOORDINATOR_INTERFACE_VERSION);
        coordinator->SendMessage_(0x80000000 | 4006, nullptr, 0);
        uint32 kind = 0, size = 0;
        char answer[16];
        check("RetrieveMessage says how much room it takes", coordinator->RetrieveMessage(&kind, answer, 2, &size) == k_EGCResultBufferTooSmall && size == 10 && coordinator->RetrieveMessage(&kind, answer, sizeof answer, &size) == k_EGCResultOK);
        auto pages = ask<ISteamHTMLSurface>(STEAMHTMLSURFACE_INTERFACE_VERSION);
        const std::string address = "https://example.org/" + std::string(400, 'a');
        pages->LoadURL(1, address.c_str(), nullptr);
        pages->LoadURL(1, "https://example.org/b", nullptr);
        HTML_StartRequest_t request;
        check("LoadURL keeps the whole address", told(&request) && address == request.pchURL && told(&request) && !strcmp(request.pchURL, "https://example.org/b"));
        ask<ISteamController001>("SteamController001")->TriggerHapticPulse(0, k_ESteamControllerPad_Left, 1);
        check("the old haptic pulse comes back", true);
    }

    if (in("screenshots")) {
        auto screenshots = ask<ISteamScreenshots>(STEAMSCREENSHOTS_INTERFACE_VERSION);
        std::vector<uint8> picture(8 * 8 * 3, 100);
        const ScreenshotHandle handle = screenshots->WriteScreenshot(picture.data(), picture.size(), 8, 8);
        ScreenshotReady_t ready;
        check("the game is told that it is kept", handle && told(&ready) && ready.m_hLocal == handle && ready.m_eResult == k_EResultOK);
        check("fewer pixels than announced", screenshots->WriteScreenshot(picture.data(), picture.size(), 8000, 8000) == INVALID_SCREENSHOT_HANDLE);
        check("no pixels", screenshots->WriteScreenshot(nullptr, 0, 8, 8) == INVALID_SCREENSHOT_HANDLE);
        check("SetLocation", !screenshots->SetLocation(handle, nullptr) && screenshots->SetLocation(handle, "here"));
    }

    if (in("server")) {
        int server_pipe = 0;
        const int server_user = client->CreateLocalUser(&server_pipe, k_EAccountTypeGameServer);
        auto server = (ISteamGameServer *)client->GetISteamGameServer(server_user, server_pipe, STEAMGAMESERVER_INTERFACE_VERSION);
        const int player_pipe = pipe_;
        server->SetMapName(nullptr);
        server->SetKeyValue("a", nullptr);
        check("texts left out", true);
        auto old = (ISteamGameServer005 *)client->GetISteamGameServer(server_user, server_pipe, "SteamGameServer005");
        check("a version that is not a number", old->BSetServerType(1, 0, 0, 0, 0, "", "beta", false) && old->BSetServerType(1, 0, 0, 0, 0, "", nullptr, false));
        pipe_ = server_pipe;
        GSReputation_t reputation;
        check("GetServerReputation", answered(server->GetServerReputation(), &reputation) && reputation.m_eResult == k_EResultFail);
        AssociateWithClanResult_t clan;
        check("AssociateWithClan", answered(server->AssociateWithClan(CSteamID()), &clan) && clan.m_eResult == k_EResultFail);
        ComputeNewPlayerCompatibilityResult_t player;
        check("ComputeNewPlayerCompatibility", answered(server->ComputeNewPlayerCompatibility(CSteamID()), &player) && player.m_eResult == k_EResultFail);
        check("RequestUserGroupStatus", !server->RequestUserGroupStatus(CSteamID(), CSteamID()));
        pipe_ = player_pipe;
    }

    // Last: it closes the pipe that the other topics use.
    if (in("restart")) {
        SteamNetAuthenticationStatus_t status;
        ask<ISteamNetworkingSockets>("SteamNetworkingSockets012")->InitAuthentication();
        check("told at the first start", told(&status));
        ask<ISteamNetworkingSockets>("SteamNetworkingSockets012")->InitAuthentication();
        check("told once", !told(&status));
        client->ReleaseUser(pipe_, user_);
        check("Steam is shut down", client->BReleaseSteamPipe(pipe_) && client->BShutdownIfAllPipesClosed());
        pipe_ = client->CreateSteamPipe();
        user_ = client->ConnectToGlobalUser(pipe_);
        ask<ISteamNetworkingSockets>("SteamNetworkingSockets012")->InitAuthentication();
        check("told again after a new start", told(&status) && status.m_eAvail == k_ESteamNetworkingAvailability_Current);
    }

    printf("client calls: %s\n", bad ? "FAILED" : "all passed");
    fflush(stdout);
    _exit(bad);
}
