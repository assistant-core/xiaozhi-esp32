#ifndef LUNAR_CALENDAR_H
#define LUNAR_CALENDAR_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// The Vietnamese lunar calendar, from the table in lunar_table.inc. It is
// computed in UTC+7, so some months start a day before the Chinese ones: in
// 2030 and 2053 Tet does.
//
// A day is a number of days since 1970-01-01, in local time.
struct LunarDate {
    int day = 0;
    int month = 0;
    int year = 0;
    bool leap = false;  // the second month of that number in its year
};

struct Occasion {
    const char* name;
    int days_left;  // 0 is today
    bool day_off;   // a public holiday, off work with pay
};

// A break from work: one holiday, with the days off around it.
struct Break {
    const char* name;
    int64_t first;
    int64_t last;
};

// Null outside the years of the table.
std::optional<LunarDate> ToLunarDate(int64_t day);

// Can chi names, such as "Bính Ngọ".
std::string LunarYearName(int lunar_year);
std::string LunarDayName(int64_t day);

// The holidays and observances of one day, by either calendar: days off first,
// then those of the lunar calendar.
std::vector<Occasion> OccasionsOn(int64_t day, bool vietnamese);

// Two to show on day: the nearest one, and what else that day has if it is
// today, or else the next day off after it.
std::vector<Occasion> NextOccasions(int64_t day, bool vietnamese);

// A public holiday, or a day off around one in the schedule for civil servants.
bool IsDayOff(int64_t day);

// The breaks of the next 12 months, the one on day included. Tet is only its
// first day in a year whose schedule is not in the table yet.
std::vector<Break> NextBreaks(int64_t day, bool vietnamese);

#endif  // LUNAR_CALENDAR_H
