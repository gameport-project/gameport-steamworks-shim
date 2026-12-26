// What this library asks the hook of GamePort to do for the game, in the same process: a web request, a score to send or to read (steam_http.cpp, steam_user_stats.h).
// The two talk through small files in the private folder of the game (never the shared storage: a request can hold a key of the player's session with the game's service).
//
//   hook.ready      written by the hook when it listens, holds the number of its process. Nothing is asked without it, and the caller goes on as if there was no connection.
//   <id>.request    the question, put in place whole (written aside, then renamed). The hook takes it away as soon as it has read it.
//   <id>.body       the content that goes with it, when there is one (written before the question).
//   <id>.head       the beginning of the answer (web requests: status and headers), then <id>.data grows with the content.
//   <id>.done       the end of the answer, put in place whole.
//   <id>.cancel     the game does not want the answer any more: the hook stops and clears everything of this id.
//
// A question and an answer are lines "key<tab>value", the value in hexadecimal so that it can hold anything. A key can come several times.
// Plain C++, tried on a computer by android/test_hook_calls.sh.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace gp_hook {

class Fields {
    std::vector<std::pair<std::string, std::string>> all;

    static int digit(char c)
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

public:
    void add(const std::string &key, const std::string &value) { all.emplace_back(key, value); }
    void add(const std::string &key, long long value) { all.emplace_back(key, std::to_string(value)); }

    // The first value of this key, or [none].
    std::string get(const std::string &key, const std::string &none = std::string()) const
    {
        for (auto &field : all) if (field.first == key) return field.second;
        return none;
    }

    long long number(const std::string &key, long long none = 0) const
    {
        for (auto &field : all) if (field.first == key) return strtoll(field.second.c_str(), nullptr, 10);
        return none;
    }

    std::vector<std::string> every(const std::string &key) const
    {
        std::vector<std::string> out;
        for (auto &field : all) if (field.first == key) out.push_back(field.second);
        return out;
    }

    std::string text() const
    {
        static const char digits[] = "0123456789abcdef";
        std::string out;
        for (auto &field : all) {
            out += field.first;
            out += '\t';
            for (unsigned char c : field.second) { out += digits[c >> 4]; out += digits[c & 15]; }
            out += '\n';
        }
        return out;
    }

    static Fields parse(const std::string &text)
    {
        Fields out;
        size_t start = 0;
        while (start < text.size()) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos) end = text.size();
            const size_t tab = text.find('\t', start);
            if (tab != std::string::npos && tab < end && (end - tab - 1) % 2 == 0) {
                std::string value;
                bool good = true;
                for (size_t i = tab + 1; i < end; i += 2) {
                    const int high = digit(text[i]), low = digit(text[i + 1]);
                    if (high < 0 || low < 0) { good = false; break; }
                    value += (char)(high << 4 | low);
                }
                if (good) out.all.emplace_back(text.substr(start, tab - start), value);
            }
            start = end + 1;
        }
        return out;
    }
};

inline bool read_file(const std::string &path, std::string &out)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char part[4096];
    size_t n;
    while ((n = fread(part, 1, sizeof part, f)) > 0) out.append(part, n);
    fclose(f);
    return true;
}

inline bool write_file(const std::string &path, const void *data, size_t size)
{
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool whole = size == 0 || fwrite(data, 1, size, f) == size;
    const bool closed = fclose(f) == 0;
    if (!whole || !closed) unlink(path.c_str());
    return whole && closed;
}

inline bool exists(const std::string &path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

class Calls {
    std::mutex lock;
    std::string folder;
    bool listening = false;
    std::atomic<unsigned> last{0};

    // The private folder of the game that runs this library: the name of the process is the one of the package, and each user of the device has a folder of their own.
    static std::string own_folder()
    {
        char name[256] = {0};
        FILE *f = fopen("/proc/self/cmdline", "r");
        if (!f) return std::string();
        const size_t n = fread(name, 1, sizeof(name) - 1, f);
        fclose(f);
        name[n] = 0;
        if (char *part = strchr(name, ':')) *part = 0;
        if (!*name) return std::string();
        return "/data/user/" + std::to_string((unsigned)getuid() / 100000) + "/" + name + "/cache/gameport-calls";
    }

public:
    // For the tests on a computer.
    void use(const std::string &path) { std::lock_guard<std::mutex> hold(lock); folder = path; listening = false; }

    std::string path(const std::string &id, const char *what)
    {
        std::lock_guard<std::mutex> hold(lock);
        return folder + "/" + id + "." + what;
    }

    // The hook listens, in this very process. What another process or an earlier run left does not count.
    bool available()
    {
        std::lock_guard<std::mutex> hold(lock);
        if (listening) return true;
        if (folder.empty()) folder = own_folder();
        std::string who;
        if (folder.empty() || !read_file(folder + "/hook.ready", who)) return false;
        listening = strtol(who.c_str(), nullptr, 10) == (long)getpid();
        return listening;
    }

    // Puts the question; its id, or an empty text when it could not be written.
    std::string ask(const std::string &kind, const Fields &fields, const std::string *body = nullptr)
    {
        if (!available()) return std::string();
        const std::string id = std::to_string((long)getpid()) + "-" + std::to_string(++last);
        if (body && !write_file(path(id, "body"), body->data(), body->size())) return std::string();
        Fields whole;
        whole.add("kind", kind);
        if (body) whole.add("body", (long long)body->size());
        const std::string text = whole.text() + fields.text();
        const std::string aside = path(id, "tmp");
        if (!write_file(aside, text.data(), text.size()) || rename(aside.c_str(), path(id, "request").c_str()) != 0) {
            unlink(aside.c_str());
            unlink(path(id, "body").c_str());
            return std::string();
        }
        return id;
    }

    // The hook has read the question.
    bool taken(const std::string &id) { return !exists(path(id, "request")); }

    bool answer(const std::string &id, const char *what, Fields &out)
    {
        std::string text;
        if (!read_file(path(id, what), text)) return false;
        out = Fields::parse(text);
        return true;
    }

    unsigned long long content_size(const std::string &id)
    {
        struct stat st;
        return stat(path(id, "data").c_str(), &st) == 0 ? (unsigned long long)st.st_size : 0;
    }

    bool content(const std::string &id, unsigned long long offset, void *out, size_t size)
    {
        if (!size) return true;
        FILE *f = fopen(path(id, "data").c_str(), "rb");
        if (!f) return false;
        const bool good = fseeko(f, (off_t)offset, SEEK_SET) == 0 && fread(out, 1, size, f) == size;
        fclose(f);
        return good;
    }

    // Clears an answer that was read to its end.
    void forget(const std::string &id)
    {
        for (const char *what : {"head", "data", "done", "body", "request"}) unlink(path(id, what).c_str());
    }

    // The answer is not wanted any more, and may not have come yet.
    void cancel(const std::string &id)
    {
        if (exists(path(id, "done"))) { forget(id); return; }
        if (unlink(path(id, "request").c_str()) == 0) { forget(id); return; }
        write_file(path(id, "cancel"), "", 0);
    }
};

inline Calls &calls() { static Calls *all = new Calls(); return *all; }

}
