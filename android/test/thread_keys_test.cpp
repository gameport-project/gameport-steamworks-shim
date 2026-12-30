// Checks libgameport_keys.so on a device or an emulator (android/test_thread_keys.sh): a client's keys take no key of the system's, and behave as the system's do.
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>

#include <thread>

namespace {

int failures = 0;
int ended = 0;
void *ended_with = nullptr;

void check(bool good, const char *what)
{
    if (!good) {
        printf("FAILED: %s\n", what);
        failures++;
    }
}

int free_keys()
{
    void *libc = dlopen("libc.so", RTLD_NOW);
    auto create = reinterpret_cast<decltype(&pthread_key_create)>(dlsym(libc, "pthread_key_create"));
    auto remove = reinterpret_cast<decltype(&pthread_key_delete)>(dlsym(libc, "pthread_key_delete"));
    pthread_key_t keys[256];
    int n = 0;
    while (n < 256 && create(&keys[n], nullptr) == 0) n++;
    for (int i = 0; i < n; i++) remove(keys[i]);
    return n;
}

}  // namespace

int main(int, char **argv)
{
    if (!dlopen(argv[1], RTLD_NOW)) return printf("%s\n", dlerror()), 1;
    void *client = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!client) return printf("%s\n", dlerror()), 1;
    auto create = reinterpret_cast<int (*)(pthread_key_t *, void (*)(void *))>(dlsym(client, "client_key_create"));
    auto remove = reinterpret_cast<int (*)(pthread_key_t)>(dlsym(client, "client_key_delete"));
    auto get = reinterpret_cast<void *(*)(pthread_key_t)>(dlsym(client, "client_get"));
    auto set = reinterpret_cast<int (*)(pthread_key_t, const void *)>(dlsym(client, "client_set"));

    const int before = free_keys();
    pthread_key_t keys[200];
    for (auto &key : keys) check(create(&key, [](void *value) { ended++; ended_with = value; }) == 0, "a key is given past the system's limit");
    check(free_keys() >= before - 1, "all of them take one key of the system's at most");

    int here = 1, there = 2;
    check(get(keys[7]) == nullptr, "a new key holds nothing");
    check(set(keys[7], &here) == 0 && get(keys[7]) == &here, "a value is kept");
    std::thread([&] {
        check(get(keys[7]) == nullptr, "a thread has its own values");
        check(set(keys[7], &there) == 0 && get(keys[7]) == &there, "a value is kept in another thread");
    }).join();
    check(ended == 1 && ended_with == &there, "the destructor runs when the thread ends");
    check(get(keys[7]) == &here, "the first thread's value is untouched");

    static pthread_key_t twice;
    static int (*set_again)(pthread_key_t, const void *);
    static int rounds = 0;
    set_again = set;
    check(create(&twice, [](void *value) { if (++rounds < 3) set_again(twice, value); }) == 0, "a key whose destructor sets it again");
    std::thread([&] { set(twice, &here); }).join();
    check(rounds == 3, "a value set again by its destructor is destroyed again");

    check(remove(keys[7]) == 0, "a key is deleted");
    check(remove(keys[7]) != 0 && set(keys[7], &here) != 0, "a deleted key is refused");
    pthread_key_t again;
    check(create(&again, nullptr) == 0 && get(again) == nullptr, "a key given again holds nothing of the old one");

    pthread_key_t own;
    check(pthread_key_create(&own, nullptr) == 0 && pthread_setspecific(own, &here) == 0 && pthread_getspecific(own) == &here, "others keep the system's keys");

    printf("%s\n", failures ? "thread keys: FAILED" : "thread keys: OK");
    return failures ? 1 : 0;
}
