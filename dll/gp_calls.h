#pragma once
// GamePort: what a game asks of Steam, counted. Every call of the game that goes through gp_debug is counted here whatever the log level, in a table of fixed size that lives in a file
// the game's own folder holds (files/gameport/steam-calls.bin): the file is mapped into memory, so the counts are on disk when the process is killed or crashes, and the hook of
// GamePort sends them with the report. Only what the code says is kept (the text of the call's format, how many times, when first and last, how long for the few timed ones),
// never a value the game or the account gave: no account number, name, ticket or address ever reaches this table.
//
// Nothing here may fail the game: when the file cannot be made the table lives in memory only, and when it is full the new calls are not counted.
#ifdef GP_LOGCAT
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

namespace gp_calls {

constexpr uint32_t SLOTS = 2048;
constexpr uint32_t TABLE = 8192;

struct Header {
    char magic[4];       // "GPSC"
    uint32_t version;    // 1
    uint32_t slots;
    uint32_t used;
    int64_t started_ms;  // wall clock at the start of the run
};

struct Slot {
    char text[64];
    uint32_t count;
    uint32_t reserved;
    int64_t first_ms;
    int64_t last_ms;
    uint64_t total_us;
    uint32_t max_us;
    uint32_t timed;
};

inline int64_t now_ms()
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

inline int64_t now_us()
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

class Store {
public:
    Store()
    {
        for (uint32_t i = 0; i < TABLE; i++) index_[i].store(-1, std::memory_order_relaxed);
        const size_t size = sizeof(Header) + (size_t)SLOTS * sizeof(Slot);
        void *base = open_file(size);
        if (base == nullptr) base = calloc(1, size);
        header_ = (Header *)base;
        slots_ = (Slot *)((char *)base + sizeof(Header));
        if (header_ != nullptr) {
            memcpy(header_->magic, "GPSC", 4);
            header_->version = 1;
            header_->slots = SLOTS;
            header_->used = 0;
            header_->started_ms = now_ms();
        }
    }

    /** One more call of the code that gave [key] (a pointer to its format, or an id): [text] says what it is, the first time. */
    void hit(uint64_t key, const char *text, const char *prefix, int id, bool with_id)
    {
        if (header_ == nullptr) return;
        const int32_t s = lookup(key, text, prefix, id, with_id);
        if (s >= 0) count(slots_[s], 0);
    }

    /** A named event, counted once per call; the name may be built at run time (a service name, a size). */
    void note(const char *label, int64_t us)
    {
        if (header_ == nullptr || label == nullptr) return;
        int32_t s;
        {
            std::lock_guard<std::mutex> lock(text_lock_);
            auto found = by_text_.find(label);
            if (found != by_text_.end()) {
                s = found->second;
            } else {
                const uint32_t next = next_.fetch_add(1);
                if (next >= SLOTS) return;
                fill(slots_[next], label, nullptr, 0, false);
                header_->used = next + 1;
                by_text_[label] = (int32_t)next;
                s = (int32_t)next;
            }
        }
        count(slots_[s], us);
    }

private:
    static void *open_file(size_t size)
    {
        char cmd[256] = {0};
        FILE *f = fopen("/proc/self/cmdline", "r");
        if (f == nullptr) return nullptr;
        const size_t n = fread(cmd, 1, sizeof(cmd) - 1, f);
        fclose(f);
        cmd[n] = 0;
        if (cmd[0] == 0) return nullptr;
        const std::string dir = std::string("/storage/emulated/0/Android/data/") + cmd + "/files/gameport";
        mkdir(dir.c_str(), 0770);
        const std::string path = dir + "/steam-calls.bin";
        const std::string previous = dir + "/steam-calls.previous.bin";
        // The table of the run before is kept apart: a game that was killed leaves the one that explains how it ended, and the hook sends it.
        rename(path.c_str(), previous.c_str());
        const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0660);
        if (fd < 0) return nullptr;
        void *base = MAP_FAILED;
        if (ftruncate(fd, (off_t)size) == 0) base = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        return base == MAP_FAILED ? nullptr : base;
    }

    static void fill(Slot &slot, const char *text, const char *prefix, int id, bool with_id)
    {
        char label[64];
        if (with_id) snprintf(label, sizeof label, "%s %d", prefix, id);
        else snprintf(label, sizeof label, "%s", text);
        size_t length = strlen(label);
        while (length > 0 && (label[length - 1] == '\n' || label[length - 1] == ' ')) label[--length] = 0;
        memcpy(slot.text, label, sizeof slot.text);
        slot.text[sizeof slot.text - 1] = 0;
        slot.first_ms = now_ms();
    }

    static void count(Slot &slot, int64_t us)
    {
        __atomic_fetch_add(&slot.count, 1u, __ATOMIC_RELAXED);
        slot.last_ms = now_ms();
        if (us > 0) {
            __atomic_fetch_add(&slot.total_us, (uint64_t)us, __ATOMIC_RELAXED);
            __atomic_fetch_add(&slot.timed, 1u, __ATOMIC_RELAXED);
            uint32_t seen = __atomic_load_n(&slot.max_us, __ATOMIC_RELAXED);
            const uint32_t now = us > 0xFFFFFFFFll ? 0xFFFFFFFFu : (uint32_t)us;
            while (now > seen && !__atomic_compare_exchange_n(&slot.max_us, &seen, now, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
        }
    }

    /** The slot of [key], made when it is the first time. Lock-free: the table is claimed with one compare-and-swap, and a call seen before its slot is ready is not counted. */
    int32_t lookup(uint64_t key, const char *text, const char *prefix, int id, bool with_id)
    {
        if (key == 0) key = 1;
        uint32_t at = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 51) & (TABLE - 1);
        for (uint32_t probe = 0; probe < TABLE; probe++, at = (at + 1) & (TABLE - 1)) {
            uint64_t seen = keys_[at].load(std::memory_order_acquire);
            if (seen == key) return index_[at].load(std::memory_order_acquire);
            if (seen != 0) continue;
            uint64_t expected = 0;
            if (keys_[at].compare_exchange_strong(expected, key, std::memory_order_acq_rel)) {
                const uint32_t next = next_.fetch_add(1);
                if (next >= SLOTS) {
                    index_[at].store(-2, std::memory_order_release);
                    return -2;
                }
                fill(slots_[next], text, prefix, id, with_id);
                header_->used = next + 1;
                index_[at].store((int32_t)next, std::memory_order_release);
                return (int32_t)next;
            }
            if (expected == key) return index_[at].load(std::memory_order_acquire);
        }
        return -2;
    }

    Header *header_ = nullptr;
    Slot *slots_ = nullptr;
    std::atomic<uint64_t> keys_[TABLE] = {};
    std::atomic<int32_t> index_[TABLE];
    std::atomic<uint32_t> next_{0};
    std::mutex text_lock_;
    std::map<std::string, int32_t> by_text_;
};

inline Store &store()
{
    static Store *instance = new Store();
    return *instance;
}

/** A call of the shim that gp_debug is told of: counted by the address of its format (one per place in the code). */
inline void hit(const char *format)
{
    if (format == nullptr) return;
    store().hit((uint64_t)(uintptr_t)format, format, nullptr, 0, false);
}

/** A kind of event that comes with a number (a callback's id): counted by the prefix and the number. */
inline void hit_id(const char *prefix, int id)
{
    store().hit(((uint64_t)(uintptr_t)prefix * 1000003ull) + (uint64_t)(uint32_t)id + 1, nullptr, prefix, id, true);
}

} // namespace gp_calls

#define GP_NOTE(label) gp_calls::store().note((label), 0)
#define GP_NOTE_TIMED(label, us) gp_calls::store().note((label), (us))
#define GP_NOTE_ID(prefix, id) gp_calls::hit_id((prefix), (id))
#define GP_TICK() gp_calls::now_us()
#endif
