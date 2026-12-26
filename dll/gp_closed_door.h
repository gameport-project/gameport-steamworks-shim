#pragma once

#include <arpa/inet.h>
#include <elf.h>
#include <errno.h>
#include <link.h>
#include <linux/filter.h>
#include <netinet/in.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

// Valve's client opens two ports of the device, one of them for any program that wants to speak to it: on Android that is any app installed, which would then use the player's account
// while a game runs. Nothing needs them inside the game's own process, but the client does not start without them: they stay, on a number the system picks, and the
// system itself throws away everything that comes to them.
namespace gp_door {

inline bool close(int socket)
{
    sock_filter nothing[] = {{BPF_RET | BPF_K, 0, 0, 0}};
    sock_fprog program{1, nothing};
    int on = 1;
    return setsockopt(socket, SOL_SOCKET, SO_ATTACH_FILTER, &program, sizeof(program)) == 0 && setsockopt(socket, SOL_SOCKET, SO_LOCK_FILTER, &on, sizeof(on)) == 0;
}

// Whether this device lets a port be closed that way, seen on a socket of our own.
inline bool can_close()
{
    const int trial = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (trial < 0) return false;
    const bool closed = close(trial);
    ::close(trial);
    return closed;
}

inline int listen_closed(int socket, int backlog)
{
    // The filter only holds for the network: any other way in is refused.
    sockaddr_storage own = {};
    socklen_t size = sizeof(own);
    const bool network = getsockname(socket, reinterpret_cast<sockaddr *>(&own), &size) == 0 && (own.ss_family == AF_INET || own.ss_family == AF_INET6);
    if (!network || !close(socket)) {
        errno = EACCES;
        return -1;
    }
    return ::listen(socket, backlog);
}

inline int bind_anywhere(int socket, const sockaddr *address, socklen_t size)
{
    int kind = 0;
    socklen_t kind_size = sizeof(kind);
    if (address && address->sa_family == AF_INET && size >= sizeof(sockaddr_in) && getsockopt(socket, SOL_SOCKET, SO_TYPE, &kind, &kind_size) == 0 && kind == SOCK_STREAM) {
        sockaddr_in local;
        memcpy(&local, address, sizeof(local));
        if (local.sin_addr.s_addr == htonl(INADDR_LOOPBACK)) {
            // Two games can run one after the other, or at the same time: a fixed number would be taken.
            local.sin_port = 0;
            return ::bind(socket, reinterpret_cast<const sockaddr *>(&local), sizeof(local));
        }
    }
    return ::bind(socket, address, size);
}

struct Wanted {
    uintptr_t inside;
    const char *name;
    void *with;
    int replaced, missed;
};

inline int visit(dl_phdr_info *info, size_t, void *data)
{
    Wanted *wanted = static_cast<Wanted *>(data);
    const ElfW(Dyn) *dynamic = nullptr;
    bool here = false;
    for (int i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) &part = info->dlpi_phdr[i];
        const uintptr_t from = info->dlpi_addr + part.p_vaddr;
        if (part.p_type == PT_LOAD && wanted->inside >= from && wanted->inside - from < part.p_memsz) here = true;
        if (part.p_type == PT_DYNAMIC) dynamic = reinterpret_cast<const ElfW(Dyn) *>(from);
    }
    if (!here) return 0;
    if (!dynamic) return 1;

    const ElfW(Sym) *symbols = nullptr;
    const char *names = nullptr;
    const ElfW(Rela) *tables[2] = {nullptr, nullptr};
    size_t sizes[2] = {0, 0};
    for (; dynamic->d_tag != DT_NULL; ++dynamic) {
        const uintptr_t at = info->dlpi_addr + dynamic->d_un.d_ptr;
        switch (dynamic->d_tag) {
            case DT_SYMTAB: symbols = reinterpret_cast<const ElfW(Sym) *>(at); break;
            case DT_STRTAB: names = reinterpret_cast<const char *>(at); break;
            case DT_JMPREL: tables[0] = reinterpret_cast<const ElfW(Rela) *>(at); break;
            case DT_PLTRELSZ: sizes[0] = dynamic->d_un.d_val; break;
            case DT_RELA: tables[1] = reinterpret_cast<const ElfW(Rela) *>(at); break;
            case DT_RELASZ: sizes[1] = dynamic->d_un.d_val; break;
        }
    }
    if (!symbols || !names) return 1;
    const uintptr_t page_size = static_cast<uintptr_t>(getpagesize());
    for (int table = 0; table < 2; ++table) {
        for (size_t i = 0; tables[table] && i < sizes[table] / sizeof(ElfW(Rela)); ++i) {
            const auto symbol = ELF64_R_SYM(tables[table][i].r_info);
            if (!symbol || strcmp(names + symbols[symbol].st_name, wanted->name) != 0) continue;
            void **slot = reinterpret_cast<void **>(info->dlpi_addr + tables[table][i].r_offset);
            void *page = reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(slot) & ~(page_size - 1));
            if (mprotect(page, page_size, PROT_READ | PROT_WRITE) != 0) {
                ++wanted->missed;
                continue;
            }
            *slot = wanted->with;
            // As the system had left it. The client is bound whole when it loads: nothing else is written there.
            mprotect(page, page_size, PROT_READ);
            ++wanted->replaced;
        }
    }
    return 1;
}

inline bool replace(void *inside, const char *name, void *with)
{
    Wanted wanted{reinterpret_cast<uintptr_t>(inside), name, with, 0, 0};
    dl_iterate_phdr(visit, &wanted);
    return wanted.replaced > 0 && wanted.missed == 0;
}

// Before the client creates anything. `inside` is any function of its library. False: it must not be started.
inline bool shut(void *inside)
{
    return can_close() && replace(inside, "listen", reinterpret_cast<void *>(listen_closed)) && replace(inside, "bind", reinterpret_cast<void *>(bind_anywhere));
}

}
