// Stands for Valve's client in thread_keys_test.cpp: it sits in a folder named steam-client, which is how its keys are told apart.
#include <pthread.h>

extern "C" int client_key_create(pthread_key_t *key, void (*destructor)(void *)) { return pthread_key_create(key, destructor); }
extern "C" int client_key_delete(pthread_key_t key) { return pthread_key_delete(key); }
extern "C" void *client_get(pthread_key_t key) { return pthread_getspecific(key); }
extern "C" int client_set(pthread_key_t key, const void *value) { return pthread_setspecific(key, value); }
