// Tries dll/gp_text.h on a computer (android/test_text.sh).
#include "../../dll/gp_text.h"
#include <cstdio>

using namespace gp_text;
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    char small[4] = {'x', 'x', 'x', 'x'};
    CHECK(copy(small, 4, "hello") == 3 && !strcmp(small, "hel"));
    CHECK(copy(small, 4, nullptr) == 0 && !small[0]);
    small[0] = 'x';
    CHECK(copy(small, 0, "a") == 0 && small[0] == 'x');
    CHECK(copy(small, -1, "a") == 0 && small[0] == 'x');
    CHECK(copy(nullptr, 4, "a") == 0);

    std::string address;
    int port = -1;
    CHECK(bracketed_address("[::1]:27015", address, port) && address == "::1" && port == 27015);
    CHECK(bracketed_address("[fe80::1]", address, port) && address == "fe80::1" && port == 0);
    for (const char *bad : {"", "::1", "[::1", "[::1]:", "[::1]x", "[::1]:x", "[::1]:70000", "[::1]:123456789", "1.2.3.4:5"}) CHECK(!bracketed_address(bad, address, port));

    printf("text: all passed\n");
    return 0;
}
