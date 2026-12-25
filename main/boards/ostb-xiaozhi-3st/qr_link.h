#ifndef QR_LINK_H
#define QR_LINK_H

#include <cctype>
#include <string>
#include <string_view>

// The site a web link opens, in lower case and without the port. Empty for
// anything that must not become a QR code: another scheme, or a link written so
// that the site shown under the code could differ from the one a phone opens.
inline std::string LinkHost(std::string_view url) {
    for (const char c : url) {
        // Spaces, control characters and anything outside ASCII must be
        // percent-encoded. Browsers read a backslash as a slash.
        if (c <= 0x20 || c >= 0x7F || c == '\\') {
            return "";
        }
    }
    std::string start(url.substr(0, 8));
    for (char& c : start) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (start == "https://") {
        url.remove_prefix(8);
    } else if (start.starts_with("http://")) {
        url.remove_prefix(7);
    } else {
        return "";
    }
    std::string_view host = url.substr(0, url.find_first_of("/?#"));
    if (const auto colon = host.find(':'); colon != std::string_view::npos) {
        const auto port = host.substr(colon + 1);
        if (port.empty() || port.find_first_not_of("0123456789") != std::string_view::npos) {
            return "";
        }
        host = host.substr(0, colon);
    }
    std::string name;
    for (const char c : host) {
        // No "@": in https://bank.vn@other.com the site is other.com.
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') {
            return "";
        }
        name += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return name;
}

#endif  // QR_LINK_H
