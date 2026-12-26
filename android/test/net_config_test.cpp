// Tries dll/gp_net_config.h on a computer (android/test_net_config.sh).
#include "../../dll/gp_net_config.h"
#include <cstdio>
#include <cstdlib>

using namespace gp_net;
static int first, second, last;
static void on_first(void *data) { ++first; last = *(int *)data; }
static void on_second(void *data) { ++second; last = *(int *)data; }
static Config *current;
static void on_again(void *data) { ++first; last = *(int *)data; current->run(); current->tell(201, 0, 0, data, sizeof(int)); }

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

int main() {
    Config c;
    int data = 7;
    void (*f1)(void *) = on_first, (*f2)(void *) = on_second, (*none)(void *) = nullptr;

    c.tell(201, 5, 0, &data, sizeof(data)); c.run();
    CHECK(first == 0); // nothing registered

    c.set(201, SCOPE_GLOBAL, 0, TYPE_PTR, &f1);
    c.tell(201, 5, 0, &data, sizeof(data));
    CHECK(first == 0); // only when the game runs its callbacks
    c.run(); c.run();
    CHECK(first == 1 && last == 7); // once

    c.set(201, SCOPE_LISTEN, 9, TYPE_PTR, &f2);
    c.tell(201, 5, 9, &data, sizeof(data)); c.run();
    CHECK(second == 1 && first == 1); // the listen socket's before the global one
    c.set(201, SCOPE_CONNECTION, 5, TYPE_PTR, &f1);
    c.tell(201, 5, 9, &data, sizeof(data)); c.run();
    CHECK(first == 2 && second == 1); // the connection's before all
    c.forget(SCOPE_CONNECTION, 5);
    c.tell(201, 5, 9, &data, sizeof(data)); c.run();
    CHECK(second == 2);
    c.set(201, SCOPE_LISTEN, 9, TYPE_PTR, &none);
    c.tell(201, 5, 9, &data, sizeof(data)); c.run();
    CHECK(first == 2 && second == 2); // a null function silences this place

    int32_t number = 30000, out = 0; int type = 0; size_t size = 0;
    c.set(24, SCOPE_INTERFACE, 1234, TYPE_INT32, &number);
    CHECK(c.get(24, SCOPE_GLOBAL, 0, &type, nullptr, &size) == Config::TOO_SMALL && size == 4 && type == TYPE_INT32);
    CHECK(c.get(24, SCOPE_GLOBAL, 0, &type, &out, &size) == Config::FOUND && out == 30000);
    CHECK(c.get(24, SCOPE_CONNECTION, 5, nullptr, &out, &size) == Config::INHERITED);
    size = 2; CHECK(c.get(24, SCOPE_GLOBAL, 0, nullptr, &out, &size) == Config::TOO_SMALL);
    size = 4; CHECK(c.get(25, SCOPE_GLOBAL, 0, nullptr, &out, &size) == Config::UNKNOWN);
    CHECK(c.get(24, SCOPE_GLOBAL, 0, nullptr, &out, nullptr) == Config::UNKNOWN);
    c.set(24, SCOPE_GLOBAL, 0, TYPE_INT32, nullptr);
    CHECK(c.get(24, SCOPE_GLOBAL, 0, nullptr, &out, &size) == Config::UNKNOWN);
    c.set(104, SCOPE_GLOBAL, 0, TYPE_STRING, "abc"); char text[8]; size = sizeof(text);
    CHECK(c.get(104, SCOPE_GLOBAL, 0, nullptr, text, &size) == Config::FOUND && size == 4 && !strcmp(text, "abc"));

    // The number a game attaches to its connections: the connection's, its listen socket's, then everyone's; only a whole number of 64 bits counts.
    int64_t all = 11, listener = 22, own = 33;
    CHECK(c.number(40, 5, 9, -1) == -1);
    c.set(40, SCOPE_GLOBAL, 0, TYPE_INT64, &all); CHECK(c.number(40, 5, 9, -1) == 11);
    c.set(40, SCOPE_LISTEN, 9, TYPE_INT64, &listener); CHECK(c.number(40, 0, 9, -1) == 22 && c.number(40, 0, 8, -1) == 11);
    c.set(40, SCOPE_CONNECTION, 5, TYPE_INT64, &own); CHECK(c.number(40, 5, 9, -1) == 33);
    c.set(40, SCOPE_CONNECTION, 5, TYPE_INT32, &number); CHECK(c.number(40, 5, 9, -1) == -1);

    // A function that runs the callbacks again, and causes another event, is neither lost nor called for ever.
    Config again; current = &again; void (*f3)(void *) = on_again; first = 0;
    again.set(201, SCOPE_GLOBAL, 0, TYPE_PTR, &f3);
    again.tell(201, 0, 0, &data, sizeof(data)); again.run(); CHECK(first == 1); again.run(); CHECK(first == 2);
    again.clear(); again.run(); CHECK(first == 2);
    puts("net_config_test: all passed");
}
