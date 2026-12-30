// Android gives a process 128 keys for per-thread data, shared by everything in it. Valve's client takes about twenty as soon as it loads, and a game that was already close to the
// limit then dies: the device's own graphics driver aborts when it cannot take its key at the first pipeline (libllvm-qgl, __emutls_get_address), and other libraries do alike.
// GamePort answers the client's demands itself and serves all of its keys from a single one of the system's.
//
// A library of its own (libgameport_keys.so), linked as global (-z global) and loaded just before Valve's client: its four functions then take the place of the C library's for
// what is loaded after it. Only Valve's client is given keys of GamePort's, everything else is passed on to the C library. It is not part of the stand-in, whose Steam functions
// must never stand in for the client's own.
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>

namespace {

// A key of GamePort's has no top bit, which every key of bionic's has.
constexpr int kOwnKeys = 0x47500000;
constexpr int kSlots = 512;

struct Slot {
    std::atomic<uint32_t> generation{0};  // odd while the key is in use
    std::atomic<void (*)(void *)> destructor{nullptr};
};

struct Values {
    void *value[kSlots];
    uint32_t generation[kSlots];
};

struct Real {
    int (*create)(pthread_key_t *, void (*)(void *));
    int (*remove)(pthread_key_t);
    void *(*get)(pthread_key_t);
    int (*set)(pthread_key_t, const void *);
};

Slot slots[kSlots];
pthread_key_t shared;
std::atomic<bool> shared_made{false};

const Real &real()
{
    static const Real found = [] {
        void *libc = dlopen("libc.so", RTLD_NOW);
        return Real{reinterpret_cast<decltype(Real::create)>(dlsym(libc, "pthread_key_create")), reinterpret_cast<decltype(Real::remove)>(dlsym(libc, "pthread_key_delete")),
                    reinterpret_cast<decltype(Real::get)>(dlsym(libc, "pthread_getspecific")), reinterpret_cast<decltype(Real::set)>(dlsym(libc, "pthread_setspecific"))};
    }();
    return found;
}

bool own(pthread_key_t key)
{
    return (static_cast<unsigned>(key) & ~static_cast<unsigned>(kSlots - 1)) == static_cast<unsigned>(kOwnKeys);
}

// A thread ends: the destructors of the client's keys run as the C library would run them, a few rounds for those that set a value again.
void end_of_thread(void *block)
{
    Values *values = static_cast<Values *>(block);
    real().set(shared, values);
    for (int round = 0; round < 4; round++) {
        bool ran = false;
        for (int i = 0; i < kSlots; i++) {
            void *value = values->value[i];
            const auto destructor = slots[i].destructor.load();
            if (!value || !destructor || values->generation[i] != slots[i].generation.load()) continue;
            values->value[i] = nullptr;
            destructor(value);
            ran = true;
        }
        if (!ran) break;
    }
    real().set(shared, nullptr);
    free(values);
}

bool make_shared()
{
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, [] { shared_made = real().create(&shared, end_of_thread) == 0; });
    return shared_made;
}

// Whether [caller] is in a library of the client's folder. Read from the process's map and not asked of the linker (dladdr): the linker takes a lock, which the C library's own
// pthread_key_create never does, and a game that waits for a thread while loading a library would then stop for good. Keys are made rarely, so reading the map costs little.
bool from_the_client(const void *caller)
{
    const int before = errno;
    const int map = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    bool found = false;
    if (map >= 0) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(caller);
        char block[1024], line[512];
        size_t length = 0;
        bool searching = true;
        while (searching) {
            const ssize_t got = read(map, block, sizeof(block));
            if (got <= 0) break;
            for (ssize_t i = 0; i < got && searching; i++) {
                if (block[i] != '\n') {
                    if (length < sizeof(line) - 1) line[length++] = block[i];
                    continue;
                }
                line[length] = 0;
                length = 0;
                char *dash = nullptr;
                const uintptr_t from = strtoull(line, &dash, 16);
                if (!dash || *dash != '-') continue;
                const uintptr_t to = strtoull(dash + 1, nullptr, 16);
                if (address >= to) continue;
                found = address >= from && strstr(line, "/steam-client/") != nullptr;
                searching = false;
            }
        }
        close(map);
    }
    errno = before;
    return found;
}

// Found when the library loads, so that no later call has to ask the linker for them: one could come from a thread while another holds the linker's lock.
__attribute__((constructor)) void prepare()
{
    real();
    make_shared();
}

}  // namespace

extern "C" {

__attribute__((visibility("default"))) int pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    if (key && from_the_client(__builtin_return_address(0)) && make_shared()) {
        for (int i = 0; i < kSlots; i++) {
            uint32_t free_one = slots[i].generation.load();
            if ((free_one & 1) || !slots[i].generation.compare_exchange_strong(free_one, free_one + 1)) continue;
            slots[i].destructor = destructor;
            *key = static_cast<pthread_key_t>(kOwnKeys | i);
            return 0;
        }
    }
    return real().create(key, destructor);
}

__attribute__((visibility("default"))) int pthread_key_delete(pthread_key_t key)
{
    if (!own(key)) return real().remove(key);
    Slot &slot = slots[static_cast<unsigned>(key) & (kSlots - 1)];
    uint32_t used = slot.generation.load();
    if (!(used & 1)) return EINVAL;
    slot.destructor = nullptr;
    return slot.generation.compare_exchange_strong(used, used + 1) ? 0 : EINVAL;
}

__attribute__((visibility("default"))) void *pthread_getspecific(pthread_key_t key)
{
    if (!own(key)) return real().get(key);
    const int i = static_cast<unsigned>(key) & (kSlots - 1);
    const Values *values = static_cast<const Values *>(real().get(shared));
    return values && values->generation[i] == slots[i].generation.load() ? values->value[i] : nullptr;
}

__attribute__((visibility("default"))) int pthread_setspecific(pthread_key_t key, const void *value)
{
    if (!own(key)) return real().set(key, value);
    const int i = static_cast<unsigned>(key) & (kSlots - 1);
    const uint32_t generation = slots[i].generation.load();
    if (!(generation & 1)) return EINVAL;
    Values *values = static_cast<Values *>(real().get(shared));
    if (!values) {
        values = static_cast<Values *>(calloc(1, sizeof(Values)));
        if (!values) return ENOMEM;
        const int result = real().set(shared, values);
        if (result != 0) {
            free(values);
            return result;
        }
    }
    values->value[i] = const_cast<void *>(value);
    values->generation[i] = generation;
    return 0;
}

}  // extern "C"
