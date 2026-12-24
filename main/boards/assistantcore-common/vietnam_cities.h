#ifndef VIETNAM_CITIES_H
#define VIETNAM_CITIES_H

#include <string_view>

// Vietnamese cities and provinces by the names people say, so the weather does
// not depend on a geocoder that puts "Sài Gòn" in Hong Kong. Has the provinces
// from before and after the 2025 mergers, each at its main city.
struct VietnamCity {
    const char* name;
    const char* aliases;  // folded, separated by spaces; "" if none
    const char* latitude;
    const char* longitude;
};

// Ignores case, accents, spaces, punctuation and a leading "thành phố", "TP"
// or "tỉnh". Of "Biên Hòa, Đồng Nai" it takes the first part that it knows.
// nullptr if it knows none.
const VietnamCity* FindVietnamCity(std::string_view name);

#endif  // VIETNAM_CITIES_H
