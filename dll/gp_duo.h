// Valve's own Steam client beside this library, in the same process, when the player asks for it for one game (off by default).
//
// This library stays what the game talks to: achievements, saves, scores, tickets, voice and the player's own name are its own. Valve's client answers for the lobbies (ISteamMatchmaking) and for
// Steam's network (ISteamNetworkingSockets, ISteamNetworkingUtils), and for what a lobby screen asks of the other players. The hook of GamePort downloads it from Valve, checks that it is the one
// known here, and gives it the session of the player; this file starts it and signs it in. Who answers is chosen once, at the game's first online call: when the client is late or fails, this
// library answers for the whole run, as it does without the option.
//
// Without the option nothing here runs: no file is looked for, no thread is started, and every function below says "not me" after one read of a flag.
//
// The way to start the client without its desktop program was worked out by the authors of necesse-android (devZiyad) and steamclient-android (mvscottdev), both under the MIT licence.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>

class ISteamFriends;

namespace gp_duo {

// What Steam_BGetCallback gives (CallbackMsg_t).
struct Message { int32_t user, id; uint8_t *data; int32_t size; };

// The client is on its way: the game's first online call waits for it, a little.
void expect();
// It will not come (no download, no session): the game does not wait.
void give_up(const char *why);
// Starts it from [folder] (its library), with its own files in [home]. Takes a copy of everything.
void start(const char *folder, const char *home, const char *certificates, const char *token, const char *account, uint64_t steam_id, uint32_t app_id);
// Waits until the client is signed in or has failed: true when it can answer the game.
bool outcome();

// What the game gets for the interface [version]: a stand-in that leads to [ours] or to Valve's. [ours] itself without the option, and for every interface that stays here.
// [me] is the account of the game: a client signed in with another one is not used.
void *stand_in(const char *version, void *ours, uint64_t me);

extern std::atomic<bool> valve_answers, request_waits;
// Whether Valve's client answers for the lobbies and the network in this run.
inline bool answers() { return valve_answers.load(std::memory_order_acquire); }

// Whether the client may have a message for the game: it answers, or a request to join another player came before the game's first online call.
inline bool speaks() { return answers() || request_waits.load(std::memory_order_acquire); }

// The next callback of the client that is for the game, after those of this library, given to [pipe].
bool next(int pipe, Message &message);
// True when the last callback given to [pipe] was the client's (then freed).
bool free_last(int pipe);
bool call_completed(uint64_t call, bool *failed);
// Why it failed (ESteamAPICallFailure).
int call_failure(uint64_t call);
bool call_result(uint64_t call, void *into, int size, int expected, bool *failed);

// The client's word on the other players, or null when this library answers. Never asked about the player.
ISteamFriends *friends();
// The picture [number] of the client.
bool picture(int number, std::string &pixels, uint32_t &width, uint32_t &height);

// The game shuts Steam down, or its last screen closed: the lobbies it is still in are left.
void leave_lobbies();
// The process ends: the lobbies are left and the session is closed. Waits for it, [most_ms] at most.
void leave(int most_ms);

}
