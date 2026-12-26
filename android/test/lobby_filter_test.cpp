// Tries dll/gp_lobby_filter.h on a computer (android/test_lobby_filter.sh).
#include "../../dll/gp_lobby_filter.h"
#include <climits>
#include <cstdio>

using namespace gp_lobby;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    CHECK(compare(3, -2, 3) && compare(2, -2, 3) && !compare(4, -2, 3));
    CHECK(compare(2, -1, 3) && !compare(3, -1, 3));
    CHECK(compare(3, 0, 3) && !compare(4, 0, 3));
    CHECK(compare(4, 1, 3) && !compare(3, 1, 3));
    CHECK(compare(3, 2, 3) && !compare(2, 2, 3));
    CHECK(compare(4, 3, 3) && !compare(3, 3, 3));
    CHECK(compare(4, 99, 3)); // unknown: rules nothing out
    CHECK(compare(std::string("eu"), 0, std::string("eu")) && compare(std::string("eu"), 3, std::string("us")));

    long long n = 5;
    CHECK(number("", n) && n == 0);
    CHECK(number("42", n) && n == 42);
    CHECK(number("-7", n) && n == -7);
    CHECK(number("0x10", n) && n == 16);
    CHECK(!number("abc", n));

    CHECK(number("3000000000", n) && compare(as_asked(n), 0, (int)3000000000u) && as_asked(-7) == -7);

    CHECK(has_room(0, 50, 4)); // no limit
    CHECK(has_room(4, 3, 0) && !has_room(4, 4, 0)); // a full lobby is never listed
    CHECK(has_room(4, 2, 2) && !has_room(4, 3, 2));

    CHECK(distance(true, 10, 7) == 3 && distance(true, 4, 7) == 3 && distance(true, 7, 7) == 0);
    CHECK(distance(true, LLONG_MIN, LLONG_MAX) < distance(false, 0, 0)); // without the value: last
    puts("lobby_filter_test: all passed");
}
