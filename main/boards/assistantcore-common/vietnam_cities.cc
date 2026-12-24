#include "vietnam_cities.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

// Coordinates from GeoNames (CC BY 4.0) through Open-Meteo geocoding.
constexpr VietnamCity kCities[] = {
    {"Thành phố Hồ Chí Minh", "saigon hcm hcmc hochiminhcity", "10.8230", "106.6297"},
    {"Hà Nội", "hn", "21.0245", "105.8412"},
    {"Đà Nẵng", "", "16.0678", "108.2208"},
    {"Hải Phòng", "", "20.8648", "106.6835"},
    {"Cần Thơ", "", "10.0371", "105.7883"},
    {"Huế", "thuathienhue", "16.4619", "107.5955"},
    {"An Giang", "", "10.3864", "105.4352"},
    {"Bà Rịa", "bariavungtau", "10.4963", "107.1685"},
    {"Bạc Liêu", "", "9.2941", "105.7278"},
    {"Bảo Lộc", "", "11.5480", "107.8077"},
    {"Bắc Giang", "", "21.2731", "106.1946"},
    {"Bắc Kạn", "baccan", "22.1470", "105.8348"},
    {"Bắc Ninh", "", "21.1861", "106.0763"},
    {"Bến Tre", "", "10.2415", "106.3759"},
    {"Biên Hòa", "", "10.9447", "106.8243"},
    {"Bình Dương", "", "10.9804", "106.6519"},
    {"Bình Định", "", "13.7765", "109.2237"},
    {"Bình Phước", "", "11.5350", "106.8832"},
    {"Bình Thuận", "", "10.9289", "108.1021"},
    {"Buôn Ma Thuột", "banmethuot buonmethuot", "12.6675", "108.0378"},
    {"Cà Mau", "", "9.1768", "105.1524"},
    {"Cam Ranh", "", "11.9214", "109.1591"},
    {"Cao Bằng", "", "22.6657", "106.2579"},
    {"Cao Lãnh", "", "10.4602", "105.6329"},
    {"Châu Đốc", "", "10.7000", "105.1167"},
    {"Côn Đảo", "", "8.7029", "106.6489"},
    {"Đà Lạt", "", "11.9465", "108.4419"},
    {"Đắk Lắk", "daclac", "12.6675", "108.0378"},
    {"Đắk Nông", "dacnong", "12.0042", "107.6907"},
    {"Điện Biên", "", "21.3860", "103.0230"},
    {"Điện Biên Phủ", "", "21.3860", "103.0230"},
    {"Đông Hà", "", "16.8163", "107.1003"},
    {"Đồng Hới", "", "17.4689", "106.6223"},
    {"Đồng Nai", "", "10.9447", "106.8243"},
    {"Đồng Tháp", "", "10.4602", "105.6329"},
    {"Đồng Xoài", "", "11.5350", "106.8832"},
    {"Gia Lai", "", "13.9833", "108.0000"},
    {"Gia Nghĩa", "", "12.0042", "107.6907"},
    {"Hà Giang", "", "22.8233", "104.9836"},
    {"Hà Nam", "", "20.5453", "105.9122"},
    {"Hà Tiên", "", "10.3831", "104.4875"},
    {"Hà Tĩnh", "", "18.3428", "105.9057"},
    {"Hạ Long", "", "20.9505", "107.0734"},
    {"Hải Dương", "", "20.9410", "106.3330"},
    {"Hậu Giang", "", "9.7845", "105.4701"},
    {"Hòa Bình", "", "20.8172", "105.3376"},
    {"Hội An", "", "15.8794", "108.3350"},
    {"Hưng Yên", "", "20.6464", "106.0511"},
    {"Khánh Hòa", "", "12.2451", "109.1943"},
    {"Kiên Giang", "", "10.0125", "105.0809"},
    {"Kon Tum", "", "14.3545", "108.0076"},
    {"Lai Châu", "", "22.3964", "103.4582"},
    {"Lạng Sơn", "", "21.8526", "106.7610"},
    {"Lào Cai", "", "22.4856", "103.9707"},
    {"Lâm Đồng", "", "11.9465", "108.4419"},
    {"Long An", "", "10.5359", "106.4137"},
    {"Long Xuyên", "", "10.3864", "105.4352"},
    {"Móng Cái", "", "21.5247", "107.9662"},
    {"Mỹ Tho", "", "10.3600", "106.3600"},
    {"Nam Định", "", "20.4339", "106.1773"},
    {"Nghệ An", "", "18.6734", "105.6923"},
    {"Nha Trang", "", "12.2451", "109.1943"},
    {"Ninh Bình", "hoalu", "20.2581", "105.9797"},
    {"Ninh Thuận", "", "11.5643", "108.9886"},
    {"Phan Rang", "phanrangthapcham", "11.5643", "108.9886"},
    {"Phan Thiết", "muine", "10.9289", "108.1021"},
    {"Phú Quốc", "", "10.2241", "103.9716"},
    {"Phú Thọ", "", "21.3227", "105.4020"},
    {"Phú Yên", "", "13.0955", "109.3209"},
    {"Phủ Lý", "", "20.5453", "105.9122"},
    {"Pleiku", "playku playcu", "13.9833", "108.0000"},
    {"Quảng Bình", "", "17.4689", "106.6223"},
    {"Quảng Nam", "", "15.5736", "108.4740"},
    {"Quảng Ngãi", "", "15.1205", "108.7923"},
    {"Quảng Ninh", "", "20.9505", "107.0734"},
    {"Quảng Trị", "", "16.8163", "107.1003"},
    {"Quy Nhơn", "quinhon", "13.7765", "109.2237"},
    {"Rạch Giá", "", "10.0125", "105.0809"},
    {"Sa Đéc", "", "10.2909", "105.7564"},
    {"Sa Pa", "", "22.3402", "103.8442"},
    {"Sóc Trăng", "", "9.6000", "105.9719"},
    {"Sơn La", "", "21.3256", "103.9188"},
    {"Tam Kỳ", "", "15.5736", "108.4740"},
    {"Tân An", "", "10.5359", "106.4137"},
    {"Tây Ninh", "", "11.3100", "106.0983"},
    {"Thái Bình", "", "20.4500", "106.3400"},
    {"Thái Nguyên", "", "21.5942", "105.8482"},
    {"Thanh Hóa", "", "19.8000", "105.7667"},
    {"Thủ Dầu Một", "", "10.9804", "106.6519"},
    {"Thủ Đức", "", "10.8486", "106.7721"},
    {"Tiền Giang", "", "10.3600", "106.3600"},
    {"Trà Vinh", "", "9.9472", "106.3423"},
    {"Tuy Hòa", "", "13.0955", "109.3209"},
    {"Tuyên Quang", "", "21.8236", "105.2142"},
    {"Việt Trì", "", "21.3227", "105.4020"},
    {"Vinh", "", "18.6734", "105.6923"},
    {"Vĩnh Long", "", "10.2537", "105.9722"},
    {"Vĩnh Phúc", "", "21.3089", "105.6049"},
    {"Vĩnh Yên", "", "21.3089", "105.6049"},
    {"Vị Thanh", "", "9.7845", "105.4701"},
    {"Vũng Tàu", "", "10.3460", "107.0843"},
    {"Yên Bái", "", "21.7229", "104.9113"},
};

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

std::string Fold(std::string_view text) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        if (const char letter = BaseLetter(NextCodePoint(text, &at))) {
            out += letter;
        }
    }
    return out;
}

std::string_view WithoutPrefix(std::string_view key) {
    for (std::string_view prefix : {"thanhpho", "tinh", "tp"}) {
        if (key.size() > prefix.size() && key.starts_with(prefix)) {
            return key.substr(prefix.size());
        }
    }
    return key;
}

bool HasAlias(std::string_view aliases, std::string_view key) {
    while (!aliases.empty()) {
        const size_t space = aliases.find(' ');
        if (aliases.substr(0, space) == key) {
            return true;
        }
        aliases = space == std::string_view::npos ? "" : aliases.substr(space + 1);
    }
    return false;
}

const VietnamCity* FindPart(std::string_view part) {
    const std::string folded = Fold(part);
    const std::string_view key = WithoutPrefix(folded);
    if (key.empty()) {
        return nullptr;
    }
    for (const auto& city : kCities) {
        const std::string name = Fold(city.name);
        if (WithoutPrefix(name) == key || HasAlias(city.aliases, key)) {
            return &city;
        }
    }
    return nullptr;
}

}  // namespace

const VietnamCity* FindVietnamCity(std::string_view name) {
    while (true) {
        const size_t comma = name.find(',');
        if (const VietnamCity* city = FindPart(name.substr(0, comma))) {
            return city;
        }
        if (comma == std::string_view::npos) {
            return nullptr;
        }
        name = name.substr(comma + 1);
    }
}
