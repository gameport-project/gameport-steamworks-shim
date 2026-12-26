// The names of the players this library was told of outside of the friends list (the ones of a leaderboard), for the game that then asks their name.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace gp_people {

class Names {
    std::mutex lock;
    std::map<uint64_t, std::string> names;

public:
    void add(uint64_t id, const std::string &name)
    {
        if (name.empty()) return;
        std::lock_guard<std::mutex> hold(lock);
        // Never changed once told: the game may hold on to the text.
        names.emplace(id, name);
    }

    const char *find(uint64_t id)
    {
        std::lock_guard<std::mutex> hold(lock);
        auto known = names.find(id);
        return known == names.end() ? nullptr : known->second.c_str();
    }
};

inline Names &names() { static Names *all = new Names(); return *all; }

}
