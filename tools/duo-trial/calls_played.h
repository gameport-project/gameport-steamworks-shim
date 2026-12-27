// Counts which messages Valve's client writes for Steam, by their kind only, in the build known here: their tables of functions are replaced in memory. For the test program, never in the shim.
#pragma once
#include <atomic>
#include <link.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

struct Watched { const char *name; uintptr_t at; std::atomic<int> count; void *was[16]; };
static Watched watched[] = {{"GamesPlayed", 0x23010d0}, {"MMSCreateLobby", 0x230e430}, {"MMSGetLobbyList", 0x230e9b0}, {"AuthList", 0x2301390}};
typedef uint64_t (*Any)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
template <int K, int I> uint64_t passing(uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e, uint64_t f)
{
    ++watched[K].count;
    return ((Any)watched[K].was[I])(a, b, c, d, e, f);
}
template <int K, int I> void put(uintptr_t base)
{
    void **slot = (void **)(base + watched[K].at) + I;
    mprotect((void *)((uintptr_t)slot & ~4095ul), 8192, PROT_READ | PROT_WRITE);
    if (*slot) { watched[K].was[I] = *slot; *slot = (void *)&passing<K, I>; }
}
template <int K> void watch(uintptr_t base) { put<K, 9>(base); put<K, 11>(base); put<K, 12>(base); }
static bool watch_client()
{
    uintptr_t base = 0;
    dl_iterate_phdr([](dl_phdr_info *i, size_t, void *out) { if (i->dlpi_name && strstr(i->dlpi_name, "/valve/")) *(uintptr_t *)out = i->dlpi_addr; return 0; }, &base);
    if (!base) return false;
    watch<0>(base); watch<1>(base); watch<2>(base); watch<3>(base);
    return true;
}
