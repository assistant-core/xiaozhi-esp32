#ifndef URL_ENCODE_H
#define URL_ENCODE_H

#include <cctype>
#include <string>

// For one value in a URL's query, as encodeURIComponent does it.
inline std::string UrlEncode(const std::string& value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : value) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

#endif  // URL_ENCODE_H
