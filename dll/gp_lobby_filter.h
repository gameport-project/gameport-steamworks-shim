// GamePort: what a lobby search asks for (ISteamMatchmaking::AddRequestLobbyList...Filter). Only "equal" was looked at: a game that asked for a lobby of its own version or newer, with
// two free places, was given any of them. Header only, and without any Steam type, so that android/test/lobby_filter_test.cpp can try it on a computer.
#ifndef GP_LOBBY_FILTER_H
#define GP_LOBBY_FILTER_H

#include <cstdlib>
#include <string>
#include <vector>

namespace gp_lobby {

// [comparison]: the values of ELobbyComparison. One this version does not know rules nothing out.
template <typename T> bool compare(const T &found, int comparison, const T &wanted)
{
    switch (comparison) {
        case -2: return found <= wanted;
        case -1: return found < wanted;
        case 0: return found == wanted;
        case 1: return found > wanted;
        case 2: return found >= wanted;
        case 3: return found != wanted;
        default: return true;
    }
}

// The number a lobby's text holds, an empty one being 0; false when it holds something else.
inline bool number(const std::string &text, long long &out)
{
    out = 0;
    if (text.empty()) return true;
    char *end = nullptr;
    out = strtoll(text.c_str(), &end, 0);
    return end != text.c_str();
}

// A lobby's number as the game can ask for it, which is an int: one written without a sign ("3000000000") is the same as the one it asks for.
inline int as_asked(long long found) { return (int)(unsigned)(unsigned long long)found; }

// Places are free for [wanted] players more. [limit] 0: the lobby has none. Steam never lists a full lobby, whatever was asked.
inline bool has_room(int limit, int members, int wanted)
{
    if (limit <= 0) return true;
    return limit - members >= (wanted > 1 ? wanted : 1);
}

// How far a lobby is from each value the game wants to be close to, in the order asked; to be sorted with. One without the value comes last.
inline long long distance(bool known, long long found, long long wanted)
{
    if (!known) return 0x7fffffffffffffffll;
    const unsigned long long far = found > wanted ? (unsigned long long)found - (unsigned long long)wanted : (unsigned long long)wanted - (unsigned long long)found;
    return far > 0x7ffffffffffffffeull ? 0x7ffffffffffffffell : (long long)far;
}

}

#endif
