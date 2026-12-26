// The official Steam client in place of this library, when the player asks for it (off by default).
//
// Valve publishes an Android build of its client. The hook of GamePort downloads it from Valve, checks that it is the one known here, and gives it the session of the player; this
// file starts it in the process of the game and signs it in. The Steam library of the game then talks to it through the entry points of this library, which pass everything on.
// The game waits for the sign-in at its first call to Steam. When it fails or takes too long, this library answers as it always does, for the whole run: the two never mix.
//
// The way to start the client without its desktop program was worked out by the authors of necesse-android (devZiyad) and steamclient-android (mvscottdev), both under the MIT licence.
#pragma once
#include <cstdint>
#include <type_traits>

namespace gp_host {

// The client is on its way: the first call of the game to Steam waits for it.
void expect();
// It will not come (no download, no session): the game does not wait any more.
void give_up(const char *why);
// Starts it from [folder] (its libraries), with its own files in [home]. Takes a copy of everything.
void start(const char *folder, const char *home, const char *certificates, const char *token, const char *account, uint64_t steam_id, uint32_t app_id);

// The function [name] of the client when it answers the game, null when this library does. Decided once, at the first call.
void *function(const char *name);

// Waits until the client is ready or has failed: true when it answers the game.
bool outcome();

// Whether the client answers the game, without deciding it.
bool passes();

}

// At the top of an entry point: passes the call on when the client answers the game.
#define GP_PASS_ON(name, signature, ...) \
    do { \
        static const std::add_pointer<signature>::type passed = (std::add_pointer<signature>::type)gp_host::function(name); \
        if (passed) return passed(__VA_ARGS__); \
    } while (0)
