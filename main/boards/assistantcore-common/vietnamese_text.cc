#include "vietnamese_text.h"

#include <cstddef>
#include <cstdint>

namespace {

// The next code point; a broken sequence gives 0 and moves on one byte.
uint32_t NextCodePoint(std::string_view text, size_t* at) {
    const auto lead = static_cast<unsigned char>(text[(*at)++]);
    if (lead < 0x80) {
        return lead;
    }
    const int more = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
    if (more == 0 || *at + more > text.size()) {
        return 0;
    }
    uint32_t code = lead & (0x3F >> more);
    for (int i = 0; i < more; i++) {
        const auto next = static_cast<unsigned char>(text[*at + i]);
        if ((next & 0xC0) != 0x80) {
            return 0;
        }
        code = code << 6 | (next & 0x3F);
    }
    *at += more;
    return code;
}

// The plain letter under a Vietnamese one, 0 for anything that is not a letter
// or a digit, combining accents included.
char BaseLetter(uint32_t code) {
    if ((code >= 'a' && code <= 'z') || (code >= '0' && code <= '9')) {
        return static_cast<char>(code);
    }
    if (code >= 'A' && code <= 'Z') {
        return static_cast<char>(code + ('a' - 'A'));
    }
    if (code >= 0x1EA0 && code <= 0x1EF9) {
        return code <= 0x1EB7   ? 'a'
               : code <= 0x1EC7 ? 'e'
               : code <= 0x1ECB ? 'i'
               : code <= 0x1EE3 ? 'o'
               : code <= 0x1EF1 ? 'u'
                                : 'y';
    }
    if (code == 0xD0 || code == 0x110 || code == 0x111) {  // Ð is often typed for Đ
        return 'd';
    }
    if (code == 0x102 || code == 0x103) {
        return 'a';
    }
    if (code == 0x128 || code == 0x129) {
        return 'i';
    }
    if (code == 0x1A0 || code == 0x1A1) {
        return 'o';
    }
    if (code == 0x168 || code == 0x169 || code == 0x1AF || code == 0x1B0) {
        return 'u';
    }
    if (code >= 0xC0 && code <= 0xFF) {
        const uint32_t low = code & 0x1F;
        return low <= 0x03                   ? 'a'
               : low >= 0x08 && low <= 0x0A  ? 'e'
               : low == 0x0C || low == 0x0D  ? 'i'
               : low >= 0x12 && low <= 0x15  ? 'o'
               : low == 0x19 || low == 0x1A  ? 'u'
               : low == 0x1D && code != 0xDF ? 'y'
                                             : 0;
    }
    return 0;
}

uint32_t LowerCase(uint32_t code) {
    if ((code >= 'A' && code <= 'Z') || (code >= 0xC0 && code <= 0xDE && code != 0xD7)) {
        return code + 0x20;
    }
    if (code == 0x1AF) {  // Ư, the one pair that starts on an odd code
        return 0x1B0;
    }
    if ((code >= 0x100 && code <= 0x137) || code == 0x168 || code == 0x1A0 ||
        (code >= 0x1EA0 && code <= 0x1EF9)) {
        return code | 1;
    }
    return code;
}

void Append(std::string* out, uint32_t code) {
    if (code < 0x80) {
        *out += static_cast<char>(code);
    } else if (code < 0x800) {
        *out += static_cast<char>(0xC0 | code >> 6);
        *out += static_cast<char>(0x80 | (code & 0x3F));
    } else if (code < 0x10000) {
        *out += static_cast<char>(0xE0 | code >> 12);
        *out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
        *out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        *out += static_cast<char>(0xF0 | code >> 18);
        *out += static_cast<char>(0x80 | (code >> 12 & 0x3F));
        *out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
        *out += static_cast<char>(0x80 | (code & 0x3F));
    }
}

}  // namespace

std::string FoldVietnamese(std::string_view text) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        if (const char letter = BaseLetter(NextCodePoint(text, &at))) {
            out += letter;
        }
    }
    return out;
}

std::string LowerLetters(std::string_view text) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        const uint32_t code = NextCodePoint(text, &at);
        if (code >= 0x80 || BaseLetter(code)) {
            Append(&out, LowerCase(code));
        }
    }
    return out;
}
