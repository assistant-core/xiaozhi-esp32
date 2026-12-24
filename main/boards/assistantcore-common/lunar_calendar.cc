#include "lunar_calendar.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <string_view>

namespace {

#include "lunar_table.inc"

struct FixedDay {
    int month;
    int day;
    const char* vi;
    const char* en;
    bool day_off = false;
};

// Days off are those of the Labour Code from 2027 on; the days around them are
// in kExtraDaysOff. The others are days that Vietnam as a whole marks: no days
// of single provinces or trades, and few of the many international ones. The
// names are short: a line of the screen has room for 187 px beside the days
// left.
constexpr FixedDay kSolarDays[] = {
    {1, 1, "Tết Dương lịch", "New Year's Day", true},
    {1, 9, "Ngày Sinh viên", "Students' Day"},
    {2, 3, "Thành lập Đảng", "Party Founding Day"},
    {2, 14, "Lễ Tình nhân", "Valentine's Day"},
    {2, 27, "Ngày Thầy thuốc", "Physicians' Day"},
    {3, 8, "Quốc tế Phụ nữ", "Women's Day"},
    {3, 20, "Quốc tế Hạnh phúc", "Happiness Day"},
    {3, 26, "Thành lập Đoàn", "Youth Union Day"},
    {4, 21, "Ngày Sách", "Book Day"},
    {4, 30, "Giải phóng 30/4", "Reunification Day", true},
    {5, 1, "Quốc tế Lao động", "Labour Day", true},
    {5, 7, "Điện Biên Phủ", "Dien Bien Phu Day"},
    {5, 15, "Thành lập Đội", "Young Pioneers Day"},
    {5, 19, "Sinh nhật Bác Hồ", "Ho Chi Minh's Birthday"},
    {6, 1, "Quốc tế Thiếu nhi", "Children's Day"},
    {6, 5, "Ngày Môi trường", "Environment Day"},
    {6, 21, "Ngày Báo chí", "Press Day"},
    {6, 28, "Ngày Gia đình", "Family Day"},
    {7, 27, "Thương binh Liệt sĩ", "Martyrs' Day", true},
    {7, 28, "Ngày Công đoàn", "Trade Union Day"},
    {8, 19, "Cách mạng 19/8", "August Revolution"},
    {9, 2, "Quốc khánh", "National Day", true},
    {9, 5, "Khai giảng", "First school day"},
    {9, 10, "Mặt trận Tổ quốc", "Fatherland Front"},
    {10, 1, "Người cao tuổi", "Older Persons' Day"},
    {10, 10, "Giải phóng Thủ đô", "Hanoi Liberation"},
    {10, 13, "Ngày Doanh nhân", "Entrepreneurs' Day"},
    {10, 14, "Hội Nông dân", "Farmers' Union Day"},
    {10, 20, "Phụ nữ Việt Nam", "VN Women's Day"},
    {10, 31, "Halloween", "Halloween"},
    {11, 9, "Ngày Pháp luật", "Law Day"},
    {11, 18, "Ngày Đại đoàn kết", "National Unity Day"},
    {11, 19, "Quốc tế Nam giới", "Men's Day"},
    {11, 20, "Ngày Nhà giáo", "Teachers' Day"},
    {11, 23, "Di sản Văn hóa", "Heritage Day"},
    {11, 24, "Văn hóa Việt Nam", "VN Culture Day", true},
    {12, 19, "Kháng chiến 19/12", "Resistance Day"},
    {12, 22, "Quân đội Nhân dân", "People's Army Day"},
    {12, 24, "Đêm Giáng sinh", "Christmas Eve"},
    {12, 25, "Giáng sinh", "Christmas"},
};

constexpr FixedDay kLunarDays[] = {
    {1, 1, "Tết Nguyên Đán", "Lunar New Year", true},
    {1, 2, "Mùng 2 Tết", "Tet, day 2", true},
    {1, 3, "Mùng 3 Tết", "Tet, day 3", true},
    {1, 5, "Hội Gò Đống Đa", "Dong Da Festival"},
    {1, 9, "Vía Ngọc Hoàng", "Jade Emperor Day"},
    {1, 10, "Vía Thần Tài", "God of Wealth"},
    {1, 15, "Rằm tháng Giêng", "First full moon"},
    {3, 3, "Tết Hàn Thực", "Han Thuc"},
    {3, 10, "Giỗ Tổ Hùng Vương", "Hung Kings' Day", true},
    {4, 15, "Lễ Phật Đản", "Vesak"},
    {5, 5, "Tết Đoan Ngọ", "Doan Ngo"},
    {7, 7, "Lễ Thất Tịch", "That Tich"},
    {7, 15, "Lễ Vu Lan", "Vu Lan"},
    {8, 12, "Giỗ Tổ Sân khấu", "Theatre Day"},
    {8, 15, "Tết Trung Thu", "Mid-Autumn"},
    {9, 9, "Tết Trùng Cửu", "Double Ninth"},
    {10, 10, "Tết Trùng Thập", "Double Tenth"},
    {10, 15, "Tết Hạ Nguyên", "Ha Nguyen"},
    {12, 23, "Ông Công Ông Táo", "Kitchen Gods' Day"},
};

// The days off around the holidays, for civil servants, with the weekends in
// between. Employers may pick others. Add each year once it is announced, in
// about October of the year before.
struct ExtraDaysOff {
    int year;
    int month;
    int first;
    int last;
};
constexpr ExtraDaysOff kExtraDaysOff[] = {
    // Announced by the Ministry of Home Affairs on 2026-10-10.
    {2027, 2, 4, 5},
    {2027, 2, 9, 10},
    {2027, 9, 3, 5},
    // Not announced: 1 May is a Saturday, so the Labour Code gives the Monday.
    {2027, 5, 2, 3},
};

constexpr const char* kStems[] = {"Giáp", "Ất",   "Bính", "Đinh", "Mậu",
                                  "Kỷ",   "Canh", "Tân",  "Nhâm", "Quý"};
constexpr const char* kBranches[] = {"Tý",  "Sửu", "Dần",  "Mão", "Thìn", "Tỵ",
                                     "Ngọ", "Mùi", "Thân", "Dậu", "Tuất", "Hợi"};

int64_t DaysFromCivil(int year, unsigned month, unsigned day) {
    using namespace std::chrono;
    return sys_days{std::chrono::year{year} / static_cast<int>(month) / static_cast<int>(day)}
        .time_since_epoch()
        .count();
}

int64_t TetDay(size_t index) {
    return DaysFromCivil(kFirstLunarYear + static_cast<int>(index), 1, 1) +
           (kLunarYears[index] >> 17 & 0x3F);
}

std::chrono::year_month_day ToDate(int64_t day) {
    using namespace std::chrono;
    return sys_days{days{static_cast<int>(day)}};
}

bool HasSchedule(int year) {
    return std::ranges::any_of(kExtraDaysOff,
                               [year](const auto& extra) { return extra.year == year; });
}

bool IsTet(int64_t day) {
    const auto lunar = ToLunarDate(day);
    return lunar && !lunar->leap && lunar->month == 1 && lunar->day <= 3;
}

// The holiday whose break the day belongs to: Tet has three days, and 30 April
// and 1 May make one break. Null if the day itself is no public holiday.
const char* HolidayOn(int64_t day, bool vietnamese) {
    using namespace std::chrono;
    const auto occasions = OccasionsOn(day, vietnamese);
    if (occasions.empty() || !occasions[0].day_off) {
        return nullptr;
    }
    const auto date = ToDate(day);
    const month_day solar{date.month(), date.day()};
    if (solar == April / 30 || solar == May / 1) {
        return vietnamese ? "Lễ 30/4 và 1/5" : "30 Apr and 1 May";
    }
    if (IsTet(day)) {
        return vietnamese ? "Tết Nguyên Đán" : "Lunar New Year";
    }
    return occasions[0].name;
}

std::string Name(int stem, int branch) {
    return std::string(kStems[stem]) + " " + kBranches[branch];
}

}  // namespace

std::optional<LunarDate> ToLunarDate(int64_t day) {
    using namespace std::chrono;
    const auto date = ToDate(day);
    int index = static_cast<int>(date.year()) - kFirstLunarYear;
    if (index >= 0 && index < static_cast<int>(std::size(kLunarYears)) && day < TetDay(index)) {
        --index;  // January and February before Tet
    }
    if (index < 0 || index >= static_cast<int>(std::size(kLunarYears))) {
        return std::nullopt;
    }
    const uint32_t bits = kLunarYears[index];
    const int leap_month = bits >> 13 & 0xF;
    int left = static_cast<int>(day - TetDay(index));
    LunarDate lunar{.year = kFirstLunarYear + index};
    for (int i = 0; i < (leap_month != 0 ? 13 : 12); i++) {
        const int length = 29 + (bits >> i & 1);
        if (left < length) {
            // The leap month follows the month whose number it repeats.
            const bool after = leap_month != 0 && i >= leap_month;
            lunar.day = left + 1;
            lunar.month = after ? i : i + 1;
            lunar.leap = after && i == leap_month;
            return lunar;
        }
        left -= length;
    }
    return std::nullopt;  // the year after the last one of the table
}

std::string LunarYearName(int lunar_year) {
    return Name((lunar_year + 6) % 10, (lunar_year + 8) % 12);
}

std::string LunarDayName(int64_t day) {
    const int64_t julian = day + 2440588;
    return Name((julian + 9) % 10, (julian + 1) % 12);
}

std::vector<Occasion> OccasionsOn(int64_t day, bool vietnamese) {
    using namespace std::chrono;
    const auto date = ToDate(day);
    const int year = static_cast<int>(date.year());
    const int month = static_cast<int>(static_cast<unsigned>(date.month()));
    const int day_of_month = static_cast<int>(static_cast<unsigned>(date.day()));

    std::vector<Occasion> found;
    const auto add = [&](const char* vi, const char* en, bool day_off = false) {
        found.insert(day_off ? found.begin() : found.end(), {vietnamese ? vi : en, 0, day_off});
    };
    const auto lunar = ToLunarDate(day);
    if (lunar && !lunar->leap) {
        for (const auto& fixed : kLunarDays) {
            if (fixed.month == lunar->month && fixed.day == lunar->day) {
                add(fixed.vi, fixed.en, fixed.day_off);
            }
        }
    }
    // The last month has 29 or 30 days.
    if (const auto next = ToLunarDate(day + 1); next && next->month == 1 && next->day == 1) {
        add("Giao thừa", "Lunar New Year's Eve");
    }
    const int index = year - kFirstLunarYear;
    if (index >= 0 && index < static_cast<int>(std::size(kLunarYears)) && month == 4 &&
        day_of_month == 3 + static_cast<int>(kLunarYears[index] >> 23 & 3)) {
        add("Tết Thanh Minh", "Thanh Minh");
    }
    for (const auto& fixed : kSolarDays) {
        if (fixed.month == month && fixed.day == day_of_month) {
            add(fixed.vi, fixed.en, fixed.day_off);
        }
    }
    if (weekday{sys_days{date}} == Sunday) {
        const int week = (day_of_month + 6) / 7;
        if (month == 5 && week == 2) {
            add("Ngày của Mẹ", "Mother's Day");
        } else if (month == 6 && week == 3) {
            add("Ngày của Cha", "Father's Day");
        }
    }
    return found;
}

std::vector<Occasion> NextOccasions(int64_t day, bool vietnamese) {
    std::vector<Occasion> next;
    for (int ahead = 0; ahead <= 366 && next.size() < 2; ahead++) {
        for (auto& occasion : OccasionsOn(day + ahead, vietnamese)) {
            if (next.size() < 2 && (next.empty() || ahead == 0 || occasion.day_off)) {
                occasion.days_left = ahead;
                next.push_back(occasion);
            }
        }
    }
    return next;
}

bool IsDayOff(int64_t day) {
    const auto date = ToDate(day);
    const int year = static_cast<int>(date.year());
    const int month = static_cast<int>(static_cast<unsigned>(date.month()));
    const int day_of_month = static_cast<int>(static_cast<unsigned>(date.day()));
    return HolidayOn(day, false) != nullptr ||
           std::ranges::any_of(kExtraDaysOff, [&](const auto& extra) {
               return extra.year == year && extra.month == month && extra.first <= day_of_month &&
                      day_of_month <= extra.last;
           });
}

std::vector<Break> NextBreaks(int64_t day, bool vietnamese) {
    constexpr int kLongest = 14;  // more than any break: none is seen cut off
    std::vector<Break> breaks;
    for (int64_t d = day - kLongest; d <= day + 365 + kLongest; d++) {
        if (!IsDayOff(d)) {
            continue;
        }
        const char* holiday = HolidayOn(d, vietnamese);
        Break* open = !breaks.empty() && breaks.back().last == d - 1 ? &breaks.back() : nullptr;
        if (open == nullptr || (open->name != nullptr && holiday != nullptr &&
                                std::string_view(open->name) != holiday)) {
            breaks.push_back({holiday, d, d});
            continue;
        }
        open->last = d;
        if (open->name == nullptr) {
            open->name = holiday;
        }
    }
    std::erase_if(breaks, [day](const Break& b) {
        return b.name == nullptr || b.last < day || b.first > day + 365;
    });
    for (auto& b : breaks) {
        // Tet is always longer than its three days, but not yet known how.
        const int year = static_cast<int>(ToDate(b.first).year());
        if (b.first > day && IsTet(b.first) && !HasSchedule(year)) {
            b.last = b.first;
        }
    }
    return breaks;
}
