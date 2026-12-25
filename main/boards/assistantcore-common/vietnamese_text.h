#ifndef VIETNAMESE_TEXT_H
#define VIETNAMESE_TEXT_H

#include <string>
#include <string_view>

// To compare names as people say or type them.

// The plain letters and digits, in lower case: "Diễm Xưa" gives "diemxua".
// Empty for a text in another script.
std::string FoldVietnamese(std::string_view text);

// The same with accents and other scripts kept: "Diễm Xưa" gives "diễmxưa".
std::string LowerLetters(std::string_view text);

#endif  // VIETNAMESE_TEXT_H
