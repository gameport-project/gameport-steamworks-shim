// GamePort: the networking options a game sets (ISteamNetworkingUtils::SetConfigValue, and the options given when a socket or a connection is made). They are kept so that a
// game that reads one back finds what it set, and the functions a game registers there to be told of a change are called: they used to be accepted and forgotten, and a game that
// relied on one waited for ever. Header only, and without any Steam type, so that android/test/net_config_test.cpp can try it on a computer.
#ifndef GP_NET_CONFIG_H
#define GP_NET_CONFIG_H

#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <tuple>
#include <utility>
#include <vector>

namespace gp_net {

// Same values as ESteamNetworkingConfigScope and ESteamNetworkingConfigDataType.
enum { SCOPE_GLOBAL = 1, SCOPE_INTERFACE = 2, SCOPE_LISTEN = 3, SCOPE_CONNECTION = 4 };
enum { TYPE_INT32 = 1, TYPE_INT64 = 2, TYPE_FLOAT = 3, TYPE_STRING = 4, TYPE_PTR = 5 };

using Function = void (*)(void *);

class Config {
    struct Value { int type; std::vector<char> bytes; };
    using Key = std::tuple<int, int, int64_t>; // option, scope, object

    std::mutex mutex;
    std::map<Key, Value> values;
    std::vector<std::pair<Function, std::vector<char>>> waiting;

    static Key key(int option, int scope, int64_t object) {
        // There is one interface of each kind here: what is set on it is set for all.
        if (scope == SCOPE_INTERFACE) scope = SCOPE_GLOBAL;
        return Key(option, scope, scope == SCOPE_GLOBAL ? 0 : object);
    }

    static size_t size_of(int type, const void *value) {
        switch (type) {
            case TYPE_INT32: return sizeof(int32_t);
            case TYPE_INT64: return sizeof(int64_t);
            case TYPE_FLOAT: return sizeof(float);
            case TYPE_STRING: return strlen((const char *)value) + 1;
            case TYPE_PTR: return sizeof(void *);
            default: return 0;
        }
    }

    const Value *find(int option, uint32_t connection, uint32_t listen) {
        const std::pair<int, int64_t> places[] = {{SCOPE_CONNECTION, connection}, {SCOPE_LISTEN, listen}, {SCOPE_GLOBAL, 0}};
        for (const auto &place : places) {
            if (place.first != SCOPE_GLOBAL && !place.second) continue;
            auto found = values.find(key(option, place.first, place.second));
            if (found != values.end()) return &found->second;
        }
        return nullptr;
    }

public:
    // [value] points to the value (to the text itself for a string); null takes the option away.
    void set(int option, int scope, int64_t object, int type, const void *value) {
        std::lock_guard<std::mutex> lock(mutex);
        if (!value) { values.erase(key(option, scope, object)); return; }
        const size_t size = size_of(type, value);
        if (!size) return;
        values[key(option, scope, object)] = Value{type, std::vector<char>((const char *)value, (const char *)value + size)};
    }

    enum Result { FOUND, INHERITED, TOO_SMALL, UNKNOWN };

    // [size]: the room in [out] on entry, the size of the value on return. A null [out] only asks for the size, which is answered TOO_SMALL.
    Result get(int option, int scope, int64_t object, int *type, void *out, size_t *size) {
        std::lock_guard<std::mutex> lock(mutex);
        auto found = values.find(key(option, scope, object));
        bool inherited = false;
        if (found == values.end()) {
            found = values.find(key(option, SCOPE_GLOBAL, 0));
            inherited = true;
        }
        if (found == values.end() || !size) return UNKNOWN;
        if (type) *type = found->second.type;
        const size_t room = *size;
        *size = found->second.bytes.size();
        if (!out || room < *size) return TOO_SMALL;
        memcpy(out, found->second.bytes.data(), *size);
        return inherited ? INHERITED : FOUND;
    }

    // The whole number set for [option] on the connection, its listen socket, or everywhere, the closest one first; [otherwise] when there is none.
    int64_t number(int option, uint32_t connection, uint32_t listen, int64_t otherwise) {
        std::lock_guard<std::mutex> lock(mutex);
        const Value *value = find(option, connection, listen);
        if (!value || value->type != TYPE_INT64) return otherwise;
        int64_t result = otherwise;
        memcpy(&result, value->bytes.data(), sizeof(result));
        return result;
    }

    // Keeps [data] for the function registered for [option] on the connection, its listen socket, or everywhere, the closest one first. Nothing registered: nothing is kept.
    void tell(int option, uint32_t connection, uint32_t listen, const void *data, size_t size) {
        std::lock_guard<std::mutex> lock(mutex);
        const Value *value = find(option, connection, listen);
        if (!value || value->type != TYPE_PTR) return;
        Function function = nullptr;
        memcpy(&function, value->bytes.data(), sizeof(function));
        if (function) waiting.emplace_back(function, std::vector<char>((const char *)data, (const char *)data + size));
    }

    // Calls the functions, on the thread of the game that runs its callbacks and with no lock held: a function may call Steam again, or close its connection.
    void run() {
        std::vector<std::pair<Function, std::vector<char>>> now;
        {
            std::lock_guard<std::mutex> lock(mutex);
            now.swap(waiting);
        }
        for (auto &one : now) one.first(one.second.data());
    }

    void forget(int scope, int64_t object) {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto it = values.begin(); it != values.end();) {
            if (std::get<1>(it->first) == scope && std::get<2>(it->first) == object) it = values.erase(it);
            else ++it;
        }
    }

    // Steam is shut down: a function kept here may be gone with the game's code.
    void clear() {
        std::lock_guard<std::mutex> lock(mutex);
        values.clear();
        waiting.clear();
    }
};

inline Config &config() {
    static Config *one = new Config(); // never destroyed: a thread of the game can still be here when the process ends
    return *one;
}

}

#endif
