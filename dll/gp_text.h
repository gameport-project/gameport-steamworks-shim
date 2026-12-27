// GamePort: small pieces of text handling that games depend on. No dependency on the rest of the library: android/test/text_test.cpp tries
// them on a computer.
#pragma once

#include <cstddef>
#include <cstring>
#include <string>

namespace gp_text {

// A text the game may leave out.
inline const char *or_empty(const char *text) { return text ? text : ""; }

// Copies a text into the game's buffer, cut if it is too long, always ended. Nothing is written without a buffer.
inline size_t copy(char *to, long long size, const char *from) {
    if (!to || size <= 0) return 0;
    size_t length = strlen(or_empty(from));
    if (length > (size_t)size - 1) length = (size_t)size - 1;
    memcpy(to, or_empty(from), length);
    to[length] = 0;
    return length;
}

// "[::1]:27015", the way an IPv6 address is written with its port, or "[::1]". False for anything else.
inline bool bracketed_address(const std::string &text, std::string &address, int &port) {
    const size_t end = text.find(']');
    if (text.empty() || text[0] != '[' || end == std::string::npos) return false;
    int number = 0;
    if (end + 1 < text.size()) {
        const std::string digits = text.substr(end + 1);
        if (digits.size() < 2 || digits.size() > 6 || digits[0] != ':' || digits.find_first_not_of("0123456789", 1) != std::string::npos) return false;
        number = std::stoi(digits.substr(1));
        if (number > 65535) return false;
    }
    address = text.substr(1, end - 1);
    port = number;
    return true;
}

}  // namespace gp_text
