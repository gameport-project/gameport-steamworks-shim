#pragma once
// GamePort: a short trace of what the game does with its Steam tickets, for the problem report. One line per call (session ticket, web api ticket, cancel, begin/end of a session, encrypted
// app ticket): a sequence number, the time since the process started, the handle, the service name the game gave (not secret), the size, how old the ticket was when it was handed or cancelled,
// whether its bytes are the same as the previous ticket of the same kind, and what the game was answered. It answers questions such as "does the game replay a stale or a cancelled ticket
// after the app was paused and resumed".
//
// Never kept: the bytes of a ticket, or any hash of them. The bytes are compared through a 64-bit hash that lives in memory only and is never written.
// Nothing here may fail or slow the game: the table is small and bounded (64 lines, the oldest dropped), the file is rewritten whole, at most every 250 ms, and a failure to write is ignored.
// The file is ticket-trace.txt in the game's folder files/gameport (the run before is kept as ticket-trace.previous.txt).
#ifdef GP_LOGCAT
#include <mutex>
#include <string>
#include <vector>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

namespace gp_ticket_trace {

constexpr size_t MAX_LINES = 64;
constexpr size_t MAX_HANDLES = 64;
constexpr size_t MAX_KINDS = 16;
constexpr int64_t WRITE_EVERY_MS = 250;
constexpr int64_t PAUSE_GAP_MS = 2000; // no RunCallbacks for this long = the game was not running (app paused)

inline int64_t boot_ms()
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/** FNV-1a, 64 bits, of [size] bytes. Only used to compare two tickets; never written. */
inline uint64_t fnv64(const void *data, size_t size)
{
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < size; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

class Trace {
public:
    Trace()
    {
        started_boot_ = boot_ms();
        dirty_flag_.value = 0;
        // Start of the process (field 22 of /proc/self/stat, in clock ticks since boot): the times are counted from there, whenever the shim was first used.
        if (FILE *f = fopen("/proc/self/stat", "r")) {
            char buf[1024] = {0};
            const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            buf[n] = 0;
            const char *close = strrchr(buf, ')');
            if (close != nullptr) {
                unsigned long long ticks = 0;
                int field = 2;
                const char *p = close + 1;
                while (*p != 0 && field < 22) {
                    while (*p == ' ') p++;
                    if (field == 21) { ticks = strtoull(p, nullptr, 10); }
                    while (*p != 0 && *p != ' ') p++;
                    field++;
                }
                const long hz = sysconf(_SC_CLK_TCK);
                if (ticks > 0 && hz > 0) {
                    const int64_t at = (int64_t)(ticks * 1000ull / (unsigned long long)hz);
                    if (at > 0 && at <= started_boot_) started_boot_ = at;
                }
            }
        }
        char cmd[256] = {0};
        if (FILE *f = fopen("/proc/self/cmdline", "r")) {
            const size_t n = fread(cmd, 1, sizeof(cmd) - 1, f);
            fclose(f);
            cmd[n] = 0;
        }
        if (cmd[0] != 0) {
            folder_ = std::string("/storage/emulated/0/Android/data/") + cmd + "/files/gameport/";
            mkdir((std::string("/storage/emulated/0/Android/data/") + cmd + "/files/gameport").c_str(), 0770);
            rename((folder_ + "ticket-trace.txt").c_str(), (folder_ + "ticket-trace.previous.txt").c_str());
        }
    }

    int64_t t_ms() const { return boot_ms() - started_boot_; }

    /** The game's loop is alive: a long silence before this call means the app was paused. */
    void alive()
    {
        const int64_t now = t_ms();
        const int64_t before = last_alive_.exchange_value(now);
        if (before >= 0 && now - before >= PAUSE_GAP_MS) {
            gap_ms_.store_value(now - before);
            resumed_at_.store_value(now);
            paused_at_.store_value(before);
        }
        if (dirty_flag_.load_value() != 0 && now - last_write_.load_value() >= WRITE_EVERY_MS) {
            std::lock_guard<std::mutex> lock(lock_);
            flush_locked(now);
        }
    }

    /** A ticket given to the game (or asked for): remembers when it was issued. */
    void issued(const char *call, const char *identity, uint32_t handle, int bytes, const void *data, const char *source, int result)
    {
        const int64_t now = t_ms();
        std::lock_guard<std::mutex> lock(lock_);
        const bool same = compare_locked(call, identity, bytes > 0 ? data : nullptr, bytes);
        if (handle != 0) remember_locked(handle, now, call);
        add_locked(now, call, handle, identity, bytes, 0, same ? "yes" : "no", source, result, true);
    }

    /** A call that has a handle and ends or uses a ticket (cancel). */
    void handle_event(const char *call, uint32_t handle, int result)
    {
        const int64_t now = t_ms();
        std::lock_guard<std::mutex> lock(lock_);
        int64_t age = -1;
        const char *kind = nullptr;
        for (auto &h : handles_) {
            if (h.handle == handle) { age = now - h.issued; kind = h.kind; h.cancelled = true; break; }
        }
        add_locked(now, call, handle, nullptr, -1, age, "n/a", kind != nullptr ? kind : "unknown-handle", result, age >= 0);
    }

    /** A call without a ticket of ours (begin/end of a session, size only). */
    void plain(const char *call, int bytes, int result)
    {
        const int64_t now = t_ms();
        std::lock_guard<std::mutex> lock(lock_);
        add_locked(now, call, 0, nullptr, bytes, -1, "n/a", nullptr, result, false);
    }

private:
    struct Atomic64 {
        int64_t value = -1;
        int64_t load_value() const { return __atomic_load_n(&value, __ATOMIC_RELAXED); }
        void store_value(int64_t v) { __atomic_store_n(&value, v, __ATOMIC_RELAXED); }
        int64_t exchange_value(int64_t v) { return __atomic_exchange_n(&value, v, __ATOMIC_RELAXED); }
    };
    struct Handle { uint32_t handle; int64_t issued; const char *kind; bool cancelled; };
    struct Kind { std::string key; uint64_t hash; bool has; };

    bool compare_locked(const char *call, const char *identity, const void *data, int bytes)
    {
        if (data == nullptr || bytes <= 0) return false;
        std::string key = std::string(call) + ":" + (identity != nullptr ? std::string(identity, strnlen(identity, 24)) : std::string());
        const uint64_t h = fnv64(data, (size_t)bytes);
        for (auto &k : kinds_) {
            if (k.key == key) {
                const bool same = k.has && k.hash == h;
                k.hash = h;
                k.has = true;
                return same;
            }
        }
        if (kinds_.size() < MAX_KINDS) kinds_.push_back({key, h, true});
        return false;
    }

    void remember_locked(uint32_t handle, int64_t now, const char *call)
    {
        if (handles_.size() >= MAX_HANDLES) handles_.erase(handles_.begin());
        handles_.push_back({handle, now, call, false});
    }

    void add_locked(int64_t now, const char *call, uint32_t handle, const char *identity, int bytes, int64_t age, const char *same, const char *source, int result, bool has_age)
    {
        char id[40] = {0};
        if (identity != nullptr) {
            size_t j = 0;
            for (size_t i = 0; identity[i] != 0 && j < 32; i++) {
                const char c = identity[i];
                id[j++] = (c == ' ' || c == '\n' || c == '\r' || c == '=') ? '_' : c;
            }
        }
        const int64_t resumed = resumed_at_.load_value();
        const int64_t gap = gap_ms_.load_value();
        char line[320];
        snprintf(line, sizeof line, "seq=%u t=%lld call=%s handle=%u%s%s bytes=%d ageMs=%lld same=%s%s%s result=%d sinceResumeMs=%lld lastPauseMs=%lld",
                 (unsigned)(++seq_), (long long)now, call, (unsigned)handle,
                 identity != nullptr ? " identity=" : "", id, bytes,
                 (long long)(has_age ? age : -1), same,
                 source != nullptr ? " src=" : "", source != nullptr ? source : "", result,
                 (long long)(resumed >= 0 ? now - resumed : -1), (long long)(gap >= 0 ? gap : -1));
        if (lines_.size() >= MAX_LINES) lines_.erase(lines_.begin());
        lines_.push_back(line);
        if (now - last_write_.load_value() >= WRITE_EVERY_MS) flush_locked(now);
        else dirty_flag_.store_value(1);
    }

    void flush_locked(int64_t now)
    {
        last_write_.store_value(now);
        dirty_flag_.store_value(0);
        if (folder_.empty()) return;
        std::string text;
        for (const auto &l : lines_) { text += l; text += '\n'; }
        const std::string path = folder_ + "ticket-trace.txt";
        const std::string temporary = path + ".tmp";
        FILE *out = fopen(temporary.c_str(), "w");
        if (out == nullptr) return;
        const bool ok = fwrite(text.data(), 1, text.size(), out) == text.size();
        fclose(out);
        if (ok) rename(temporary.c_str(), path.c_str()); else remove(temporary.c_str());
    }

    int64_t started_boot_ = 0;
    std::string folder_;
    std::mutex lock_;
    std::vector<std::string> lines_;
    std::vector<Handle> handles_;
    std::vector<Kind> kinds_;
    uint32_t seq_ = 0;
    Atomic64 last_alive_, gap_ms_, resumed_at_, paused_at_, last_write_, dirty_flag_;
};

inline Trace &trace()
{
    static Trace *instance = new Trace();
    return *instance;
}

} // namespace gp_ticket_trace

#define GP_TT_ALIVE() gp_ticket_trace::trace().alive()
#define GP_TT_ISSUED(call, identity, handle, bytes, data, source, result) gp_ticket_trace::trace().issued((call), (identity), (handle), (bytes), (data), (source), (result))
#define GP_TT_HANDLE(call, handle, result) gp_ticket_trace::trace().handle_event((call), (handle), (result))
#define GP_TT_PLAIN(call, bytes, result) gp_ticket_trace::trace().plain((call), (bytes), (result))
#endif
