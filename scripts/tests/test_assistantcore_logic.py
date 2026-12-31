"""Run the Assistant Core power, touch, link, background check and alarm logic on the host."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SHARED = ROOT / "main/boards/assistantcore-common"
TOUCH = ROOT / "main/boards/ostb-xiaozhi-3st"

CHECK = r'''
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <map>
#include <string>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
'''

EXTERNAL_POWER = r'''
int main() {
    const int64_t s = 1000000;
    // Unplugged from boot, at any level below full.
    ExternalPower p;
    CHECK(!p.Update(false, 94, s, s) && !p.connected());
    // Charges to full. The charger then stops, so the screen may turn off, and
    // the cable still counts as in.
    CHECK(p.Update(true, 94, s, s) && p.charging() && p.connected());
    CHECK(!p.Update(true, 99, s, s) && p.charging());
    CHECK(p.Update(false, 99, s, s) && !p.charging() && p.connected());
    CHECK(!p.Update(false, 90, s, s) && !p.charging() && p.connected());
    // Unplugged: known once it has drained a little, and it does not flap.
    CHECK(!p.Update(false, 89, s, s) && !p.connected());
    CHECK(!p.Update(false, 94, s, s) && !p.connected());
    // The cable comes out in the middle of a charge.
    CHECK(p.Update(true, 50, s, s));
    CHECK(p.Update(false, 50, s, s) && !p.connected());
    // Booted on the cable with a full battery.
    ExternalPower boot;
    CHECK(!boot.Update(false, 98, s, s) && !boot.charging() && boot.connected());
    // The placeholder level before the first reading is not a full battery.
    ExternalPower unread;
    CHECK(!unread.Update(false, 100, 0, s) && !unread.connected());
    // Neither is one read long ago.
    CHECK(!boot.Update(false, 98, s, s + ExternalPower::kMaxReadingAgeUs + 1) && !boot.connected());
}
'''

TOUCH_FILTER = r'''
int main() {
    const int64_t s = 1000 * 1000;
    CHECK(!TouchFilter::IsTouch(0));
    CHECK(TouchFilter::IsTouch(1));
    CHECK(!TouchFilter::IsTouch(0xFF));  // some parts, while idle
    {   // A finger that reads as lifted for one poll stays down
        TouchFilter f;
        CHECK(!f.Update(false, 0));
        CHECK(f.Update(true, 1, 10, 20));
        CHECK(f.Update(false, 2));
        CHECK(f.Update(true, 3, 30, 40));
        CHECK(f.Update(false, 4));
        CHECK(!f.Update(false, 5));
        CHECK(f.x() == 30 && f.y() == 40);  // where it let go
    }
    {   // The longest hold is left alone
        TouchFilter f;
        for (int t = 0; t <= 60; t++) CHECK(f.Update(true, t * s, 100, 100));
        CHECK(!f.stuck());
    }
    {   // A ghost ends, and a finger elsewhere is a new touch
        TouchFilter f;
        for (int t = 0; t < 65; t++) CHECK(f.Update(true, t * s, 100, 100));
        f.Update(true, 65 * s, 100, 100);
        for (int t = 66; t < 4000; t++) CHECK(!f.Update(true, t * s, 101, 99));
        CHECK(f.stuck());
        CHECK(f.Update(true, 4000 * s, 200, 100));
        CHECK(!f.stuck());
        CHECK(f.Update(true, 4030 * s, 200, 100));  // counted from the new touch
    }
    {   // A ghost that goes away: the same place works again
        TouchFilter f;
        f.Update(true, 0, 100, 100);
        f.Update(true, 65 * s, 100, 100);
        CHECK(!f.Update(false, 66 * s));
        CHECK(f.Update(true, 67 * s, 100, 100));
    }
    {   // The controller goes silent in a touch
        TouchFilter f;
        CHECK(f.Update(true, 0, 100, 100));
        for (int i = 1; i < TouchFilter::kMaxFailures; i++) CHECK(f.Failed());
        CHECK(!f.Failed());
        CHECK(!f.Failed());
        CHECK(f.Update(true, 9 * s, 100, 100));
        CHECK(f.failures() == 0 && f.Failed());  // one glitch is not a release
    }
}
'''

TOUCH_GESTURE = r'''
using E = TouchGesture::Event;
int main() {
    const int64_t ms = 1000;
    {   // Double tap
        TouchGesture g;
        CHECK(g.Update(false, 0) == E::kNone);
        CHECK(g.Update(true, 100 * ms) == E::kPress);
        CHECK(g.Update(false, 200 * ms) == E::kTap);
        CHECK(g.Update(true, 400 * ms) == E::kPress);
        CHECK(g.Update(false, 500 * ms) == E::kDoubleTap);
        // A third tap starts over.
        CHECK(g.Update(true, 600 * ms) == E::kPress);
        CHECK(g.Update(false, 700 * ms) == E::kTap);
    }
    {   // Two slow taps, and a press too long for a tap but too short for a hold
        TouchGesture g;
        g.Update(true, 0); g.Update(false, 100 * ms);
        g.Update(true, 600 * ms);
        CHECK(g.Update(false, 700 * ms) == E::kTap);
        g.Update(true, 800 * ms);
        CHECK(g.Update(false, 1200 * ms) == E::kTap);
        g.Update(true, 1300 * ms);
        CHECK(g.Update(false, 1400 * ms) == E::kTap);
    }
    {   // Quick taps on a button are taps each, never a double tap
        TouchGesture g;
        for (int t = 0; t < 1000; t += 200) {
            CHECK(g.Update(true, t * ms) == E::kPress);
            CHECK(g.Update(false, (t + 100) * ms) == E::kTap);
            g.UseTap();
        }
    }
    {   // Hold, once per touch, and a tap after it is a first tap
        TouchGesture g;
        g.Update(true, 0);
        CHECK(g.Update(true, 450 * ms) == E::kNone);
        CHECK(g.Update(true, 500 * ms) == E::kHoldStart);
        CHECK(g.Update(true, 5000 * ms) == E::kNone);
        CHECK(g.Update(false, 5050 * ms) == E::kHoldEnd);
        g.Update(true, 5100 * ms);
        CHECK(g.Update(false, 5200 * ms) == E::kTap);
    }
    {   // The controller never reports the release
        TouchGesture g;
        g.Update(true, 0);
        CHECK(g.Update(true, 500 * ms) == E::kHoldStart);
        CHECK(g.Update(true, TouchGesture::kHoldMaxUs) == E::kHoldEnd);
        CHECK(g.Update(true, TouchGesture::kHoldMaxUs + 1000 * ms) == E::kNone);
        CHECK(g.Update(false, TouchGesture::kHoldMaxUs + 2000 * ms) == E::kNone);
    }
    {   // The touch that woke the screen
        TouchGesture g;
        g.Update(true, 0); g.IgnorePress();
        CHECK(g.Update(true, 2000 * ms) == E::kNone);
        CHECK(g.Update(false, 2050 * ms) == E::kNone);
        g.Update(true, 2100 * ms); g.IgnorePress(); g.Update(false, 2150 * ms);
        g.Update(true, 2250 * ms);
        CHECK(g.Update(false, 2300 * ms) == E::kTap);  // the first tap that counts
    }
    // One touch from x to x + dx, y + dy in ms_long, polled every 20 ms: what it does.
    auto drag = [&](TouchGesture& g, int64_t start, int ms_long, int dx, int dy) {
        std::string events;
        CHECK(g.Update(true, start * ms, 150, 120) == E::kPress);
        for (int t = 20; t <= ms_long; t += 20) {
            switch (g.Update(true, (start + t) * ms, 150 + dx * t / ms_long, 120 + dy * t / ms_long)) {
                case E::kSwipeLeft: events += 'L'; break;
                case E::kSwipeRight: events += 'R'; break;
                case E::kSwipeUp: events += 'U'; break;
                case E::kSwipeDown: events += 'V'; break;
                case E::kHoldStart: events += 'H'; break;
                case E::kNone: break;
                default: events += '?';
            }
        }
        switch (g.Update(false, (start + ms_long + 20) * ms)) {
            case E::kTap: events += 'T'; break;
            case E::kDoubleTap: events += 'D'; break;
            case E::kHoldEnd: events += 'h'; break;
            case E::kNone: break;
            default: events += '?';
        }
        return events;
    };
    {   // Swipes: once per touch, and two quick ones are no double tap
        TouchGesture g;
        CHECK(drag(g, 0, 100, -100, 10) == "L");
        CHECK(drag(g, 200, 100, -100, -10) == "L");
        CHECK(drag(g, 400, 100, 140, 40) == "R");
        // Nor are a swipe and a tap, but two taps after it are.
        CHECK(drag(g, 600, 60, 3, 0) == "T");
        CHECK(drag(g, 800, 60, 0, 3) == "D");
    }
    {   // A slow swipe does not open the microphone
        TouchGesture g;
        CHECK(drag(g, 0, 1000, -120, 0) == "L");
        // Slanted or too short: nothing, and never a tap or a hold.
        CHECK(drag(g, 2000, 100, 60, 70) == "");
        CHECK(drag(g, 2200, 100, -70, 60) == "");
        CHECK(drag(g, 2400, 100, 30, 0) == "");
        CHECK(drag(g, 2600, 700, 0, -30) == "");
    }
    {   // Up and down, fast and slow
        TouchGesture g;
        CHECK(drag(g, 0, 100, 10, -100) == "U");
        CHECK(drag(g, 200, 100, -40, 100) == "V");
        CHECK(drag(g, 400, 1000, 0, -90) == "U");
        CHECK(drag(g, 2000, 60, 0, 3) == "T");
    }
    {   // A hold that wanders is a hold, also when it moves far once it talks
        TouchGesture g;
        CHECK(drag(g, 0, 700, 12, -9) == "Hh");
        g.Update(true, 1000 * ms, 100, 100);
        CHECK(g.Update(true, 1500 * ms, 102, 100) == E::kHoldStart);
        CHECK(g.Update(true, 2000 * ms, 280, 100) == E::kNone);
        CHECK(g.Update(false, 2050 * ms) == E::kHoldEnd);
    }
    {   // The touch that woke the screen does not turn a page
        TouchGesture g;
        g.Update(true, 0, 200, 100); g.IgnorePress();
        CHECK(g.Update(true, 50 * ms, 50, 100) == E::kNone);
        CHECK(g.Update(false, 100 * ms) == E::kNone);
    }
}
'''

BACKGROUND_CHECK = r'''
int main() {
    const int64_t s = 1000000, hour = 3600 * s;
    const time_t midnight = 1798070400;  // 2026-12-24 00:00, a multiple of a day
    CHECK(midnight % 86400 == 0);
    BackgroundCheck idle;
    CHECK(!idle.Due(100 * hour, midnight));  // not before activation is done
    CHECK(!BackgroundCheck::IsQuietTime(2 * 3600));  // the clock is not set
    CHECK(BackgroundCheck::IsQuietTime(midnight + 2 * 3600));
    CHECK(!BackgroundCheck::IsQuietTime(midnight + 5 * 3600));

    // Booted at any minute of the day, with any jitter: every 6 h, and at
    // least once inside each night's quiet hours.
    for (int start = 0; start < 86400; start += 607) {
        for (uint32_t random : {0u, 1350u, 2699u, 4000000000u}) {
            BackgroundCheck check;
            check.Start(0, random);
            int64_t last = 0;
            int nights = 0, checks = 0;
            for (int64_t t = 0; t < 4 * 86400; t += 60) {
                if (!check.Due(t * s, midnight + start + t)) continue;
                CHECK(t - last >= 2 * 3600 && t - last <= 6 * 3600 + 60);
                nights += BackgroundCheck::IsQuietTime(midnight + start + t);
                checks++;
                last = t;
                check.Done(t * s, true);
            }
            CHECK(nights >= 3 && checks <= 4 * 6);
        }
    }
    // A failure is tried again after half an hour, at night too, not every tick.
    BackgroundCheck check;
    check.Start(0, 0);
    CHECK(check.Due(6 * hour, midnight + 3 * 3600));
    check.Done(6 * hour, false);
    CHECK(!check.Due(6 * hour + 60 * s, midnight + 3 * 3600 + 60));
    CHECK(check.Due(6 * hour + 1800 * s, midnight + 3 * 3600 + 1800));
}
'''

ALARM_BOOK = r'''
int main() {
    const int64_t s = 1000000;
    const int64_t thursday = 1798070400;  // 2026-12-24 00:00
    using Now = AlarmBook::Now;
    int h, m;
    uint8_t d;
    CHECK(AlarmBook::ParseTime("06:30", &h, &m) && h == 6 && m == 30);
    CHECK(AlarmBook::ParseTime("7:05", &h, &m) && h == 7 && m == 5);
    for (auto bad : {"", "24:00", "6:60", "6", "6:30am", "06:30:00", "-1:00"})
        CHECK(!AlarmBook::ParseTime(bad, &h, &m));
    CHECK(AlarmBook::ParseDays("", &d) && d == 0);
    CHECK(AlarmBook::ParseDays("Daily", &d) && d == 0x7F);
    CHECK(AlarmBook::ParseDays("mon, WED,fri", &d) && d == 0b0101010);
    CHECK(AlarmBook::FormatDays(d) == "mon,wed,fri");
    CHECK(AlarmBook::ParseDays("weekends", &d) && d == 0b1000001);
    for (auto bad : {"monday", "mon,", ",", "mon;tue"}) CHECK(!AlarmBook::ParseDays(bad, &d));

    // Today if still ahead, else tomorrow; a minute that has begun is over.
    CHECK(AlarmBook::NextOccurrence(thursday, 6, 30, 0) == thursday + 23400);
    CHECK(AlarmBook::NextOccurrence(thursday + 23400, 6, 30, 0) == thursday + 86400 + 23400);
    CHECK(AlarmBook::NextOccurrence(thursday, 6, 30, 0b1000001) == thursday + 2 * 86400 + 23400);
    CHECK(AlarmBook::NextOccurrence(thursday + 30000, 6, 30, 0b0010000) == thursday + 7 * 86400 + 23400);

    bool changed;
    {   // A timer before the clock is set, which then is
        AlarmBook book;
        book.AddTimer({0, 0, false}, 300, "trứng");
        CHECK(*AlarmBook::SecondsLeft(book.alarms()[0], {1, 0, false}) == 300);
        CHECK(book.TakeDue({100 * s, 100, false}, &changed).empty() && !changed);
        CHECK(book.TakeDue({200 * s, thursday, true}, &changed).empty() && changed);
        CHECK(book.alarms()[0].due_wall_s == thursday + 100);
        CHECK(book.TakeDue({299 * s, thursday + 99, true}, &changed).empty() && !changed);
        auto due = book.TakeDue({300 * s, thursday + 100, true}, &changed);
        CHECK(due.size() == 1 && due[0].label == "trứng" && changed && book.alarms().empty());
    }
    {   // A clock correction does not move a timer
        AlarmBook book;
        book.AddTimer({0, thursday, true}, 600, "");
        CHECK(book.TakeDue({10 * s, thursday + 5000, true}, &changed).empty() && changed);
        CHECK(book.TakeDue({599 * s, thursday + 5589, true}, &changed).empty());
        CHECK(book.TakeDue({600 * s, thursday + 5590, true}, &changed).size() == 1);
    }
    {   // Restart: saved and read back, times kept
        AlarmBook book;
        book.AddTimer({0, thursday, true}, 600, "a|b\nc");
        book.AddAlarm({0, thursday, true}, 6, 30, 0x7F, "Dậy");
        book.AddAlarm({0, thursday, true}, 0, 5, 0, "missed");
        const auto text = book.Serialize();
        AlarmBook back;
        back.Deserialize(text);
        CHECK(back.Serialize() == text && back.alarms().size() == 3);
        CHECK(back.alarms()[0].label == "a b c" && back.alarms()[1].days == 0x7F);
        // The clock is not set yet: nothing rings and nothing is lost.
        CHECK(back.TakeDue({5 * s, 20, false}, &changed).empty() && !changed);
        CHECK(back.Upcoming({5 * s, 20, false}).empty());
        // 16 minutes later: the 00:05 alarm is dropped, the timer still rings.
        auto due = back.TakeDue({10 * s, thursday + 960, true}, &changed);
        CHECK(due.size() == 1 && due[0].timer);
        CHECK(back.alarms().size() == 1 && back.Upcoming({10 * s, thursday + 960, true})[0]->hour == 6);
        // Off for two days: the daily alarm moves on without ringing.
        CHECK(back.TakeDue({10 * s, thursday + 2 * 86400 + 30000, true}, &changed).empty());
        CHECK(changed && back.alarms()[0].due_wall_s == thursday + 3 * 86400 + 23400);
        // And rings once a day.
        due = back.TakeDue({20 * s, thursday + 3 * 86400 + 23400, true}, &changed);
        CHECK(due.size() == 1);
        CHECK(back.TakeDue({21 * s, thursday + 3 * 86400 + 23401, true}, &changed).empty());
    }
    {   // Running after a restart, before it is due
        AlarmBook book;
        book.AddTimer({0, thursday, true}, 600, "");
        AlarmBook back;
        back.Deserialize(book.Serialize());
        CHECK(back.TakeDue({5 * s, thursday + 60, true}, &changed).empty());
        CHECK(*AlarmBook::SecondsLeft(back.alarms()[0], {5 * s, thursday + 60, true}) == 540);
    }
    {   // The next one to ring first
        AlarmBook book;
        const Now now{0, thursday, true};
        book.AddAlarm(now, 6, 30, 0x7F, "");
        book.AddTimer(now, 7 * 3600, "");
        book.AddTimer(now, 60, "");
        const auto order = book.Upcoming(now);
        CHECK(order.size() == 3 && order[0]->id == 3 && order[1]->id == 1 && order[2]->id == 2);
    }
    {   // Limits, ids, garbage
        AlarmBook book;
        const Now now{0, thursday, true};
        for (int i = 1; i <= 10; i++) CHECK(book.AddTimer(now, i, "")->id == i);
        CHECK(book.AddTimer(now, 1, "") == nullptr);
        CHECK(book.Cancel(4) && !book.Cancel(4) && book.AddAlarm(now, 1, 1, 0, "")->id == 4);
        book.Clear();
        const auto* longest = book.AddTimer(now, 1, std::string(59, 'x') + "ậậ");
        CHECK(longest->label == std::string(59, 'x'));  // no half character
        book.Deserialize("nonsense\n1|1|x\n\n2|0|1798093800|6|30|0|ok\n3|1|0|0|0|0|no clock\n");
        CHECK(book.alarms().size() == 1 && book.alarms()[0].id == 2 && book.alarms()[0].label == "ok");
    }
}
'''

LUNAR_CALENDAR = r'''
int64_t Day(int year, unsigned month, unsigned day) {
    using namespace std::chrono;
    return sys_days{std::chrono::year(year) / month / day}.time_since_epoch().count();
}
std::string Lunar(int year, unsigned month, unsigned day) {
    const auto l = ToLunarDate(Day(year, month, day));
    if (!l) return "none";
    return std::to_string(l->day) + "/" + std::to_string(l->month) + (l->leap ? "+" : "") + "/" +
           std::to_string(l->year);
}
int main() {
    CHECK(Lunar(2026, 12, 24) == "16/11/2026");
    CHECK(Lunar(2026, 2, 16) == "29/12/2025" && Lunar(2026, 2, 17) == "1/1/2026");
    CHECK(Lunar(2027, 2, 6) == "1/1/2027");
    CHECK(Lunar(2025, 10, 6) == "15/8/2025");  // Mid-Autumn
    // Leap months: 6 in 2025, 11 in 2033.
    CHECK(Lunar(2025, 7, 24) == "30/6/2025" && Lunar(2025, 7, 25) == "1/6+/2025");
    CHECK(Lunar(2025, 8, 22) == "29/6+/2025" && Lunar(2025, 8, 23) == "1/7/2025");
    CHECK(Lunar(2033, 12, 22) == "1/11+/2033" && Lunar(2034, 1, 20) == "1/12/2033");
    // A day before China.
    CHECK(Lunar(2030, 2, 2) == "1/1/2030" && Lunar(2053, 2, 18) == "1/1/2053");
    CHECK(Lunar(2024, 2, 9) == "none" && Lunar(2024, 2, 10) == "1/1/2024");
    CHECK(Lunar(1970, 1, 1) == "none" && Lunar(2150, 1, 1) == "none");
    // No day is skipped or counted twice.
    int previous = 0;
    for (int64_t day = Day(2024, 2, 10); day <= Day(2099, 12, 31); day++) {
        const auto l = ToLunarDate(day);
        CHECK(l && l->month >= 1 && l->month <= 12);
        CHECK(l->day == previous + 1 || (l->day == 1 && previous >= 29));
        previous = l->day;
    }
    CHECK(LunarYearName(2026) == "Bính Ngọ" && LunarYearName(1984) == "Giáp Tý");
    CHECK(LunarDayName(Day(2000, 1, 1)) == "Mậu Ngọ");
    // The nearest one, then the next day off.
    auto next = [](int year, unsigned month, unsigned day) {
        std::string text;
        for (const auto& o : NextOccasions(Day(year, month, day), true)) {
            text += o.name + std::string(o.day_off ? "*" : "") + " " + std::to_string(o.days_left) + "; ";
        }
        return text;
    };
    CHECK(next(2026, 12, 23) == "Đêm Giáng sinh 1; Tết Dương lịch* 9; ");
    CHECK(next(2027, 1, 30) == "Ông Công Ông Táo 0; Tết Nguyên Đán* 7; ");
    CHECK(next(2027, 2, 5) == "Giao thừa 0; Tết Nguyên Đán* 1; ");
    CHECK(next(2027, 2, 6) == "Tết Nguyên Đán* 0; Mùng 2 Tết* 1; ");
    CHECK(next(2027, 4, 30) == "Giải phóng 30/4* 0; Quốc tế Lao động* 1; ");
    CHECK(next(2027, 12, 30) == "Tết Dương lịch* 2; Tết Nguyên Đán* 27; ");
    // Days by the week, two on one day, and one by the sun.
    CHECK(next(2027, 5, 9) == "Ngày của Mẹ 0; Thương binh Liệt sĩ* 79; ");
    CHECK(next(2027, 6, 20) == "Ngày của Cha 0; Thương binh Liệt sĩ* 37; ");
    CHECK(next(2026, 6, 21) == "Ngày Báo chí 0; Ngày của Cha 0; ");
    CHECK(next(2027, 4, 5) == "Tết Thanh Minh 0; Giỗ Tổ Hùng Vương* 11; ");
    CHECK(next(2024, 4, 4) == "Tết Thanh Minh 0; Giỗ Tổ Hùng Vương* 14; ");
    CHECK(OccasionsOn(Day(2020, 4, 4), true).empty());
    // Breaks: the holidays with the days off around them.
    auto date = [](int64_t day) {
        const std::chrono::year_month_day d{std::chrono::sys_days{std::chrono::days{(int)day}}};
        return std::to_string((unsigned)d.day()) + "/" + std::to_string((unsigned)d.month());
    };
    auto breaks = [&](int year, unsigned month, unsigned day) {
        std::string text;
        for (const auto& b : NextBreaks(Day(year, month, day), true)) {
            text += b.name + (" " + date(b.first)) + (b.last > b.first ? "-" + date(b.last) : "") + "; ";
        }
        return text;
    };
    const std::string rest = "Giỗ Tổ Hùng Vương 16/4; Lễ 30/4 và 1/5 30/4-3/5; Thương binh Liệt sĩ 27/7; "
                             "Quốc khánh 2/9-5/9; Văn hóa Việt Nam 24/11; ";
    CHECK(breaks(2026, 12, 24) == "Tết Dương lịch 1/1; Tết Nguyên Đán 4/2-10/2; " + rest);
    // On its last day a break is still listed, whole; a day later it is gone.
    CHECK(breaks(2027, 2, 10).starts_with("Tết Nguyên Đán 4/2-10/2; Giỗ Tổ"));
    CHECK(breaks(2027, 2, 11) == rest + "Tết Dương lịch 1/1; Tết Nguyên Đán 26/1; ");
    // Without a schedule Tet is only its first day, until it comes.
    CHECK(breaks(2028, 1, 27).starts_with("Tết Nguyên Đán 26/1-28/1; "));
    CHECK(!IsDayOff(Day(2027, 2, 3)) && IsDayOff(Day(2027, 2, 4)) && IsDayOff(Day(2027, 2, 6)));
    CHECK(IsDayOff(Day(2027, 2, 10)) && !IsDayOff(Day(2027, 2, 11)) && !IsDayOff(Day(2027, 1, 30)));
    for (int64_t day = Day(2025, 1, 1); day <= Day(2097, 12, 31); day += 29) {
        const auto list = NextBreaks(day, true);
        CHECK(list.size() >= 6);
        for (size_t i = 0; i < list.size(); i++) {
            CHECK(list[i].last >= day && list[i].last - list[i].first <= 7);
            CHECK(i == 0 || list[i].first > list[i - 1].last);
        }
    }
    // Every year has each of them once, and a holiday of a leap month is not kept twice.
    for (int year = 2025; year <= 2099; year++) {
        std::map<std::string, int> count;
        for (int64_t day = Day(year, 1, 1); day <= Day(year, 12, 31); day++) {
            for (const auto& o : OccasionsOn(day, true)) count[o.name]++;
        }
        CHECK(count["Tết Nguyên Đán"] == 1 && count["Tết Thanh Minh"] == 1);
        CHECK(count["Tết Đoan Ngọ"] == 1 && count["Tết Trung Thu"] == 1);
        CHECK(count["Ngày của Mẹ"] == 1 && count["Ngày của Cha"] == 1);
        CHECK(count["Giỗ Tổ Hùng Vương"] == 1 && count["Giao thừa"] == 1);
    }
}
'''


QR_LINK = r'''
int main() {
    CHECK(LinkHost("https://assistantcore.com/a?b=1#c") == "assistantcore.com");
    CHECK(LinkHost("HTTPS://Maps.Google.com?q=1") == "maps.google.com");
    CHECK(LinkHost("http://192.168.1.5:8080/x") == "192.168.1.5");
    CHECK(LinkHost("https://a.vn") == "a.vn");
    CHECK(LinkHost("https://a.vn/T%E1%BA%BFt?at=x@y.vn&t=1:2") == "a.vn");
    // Other schemes, and no scheme.
    for (const char* url : {"", "https://", "http:///x", "a.vn", "ftp://a.vn", "tel:113",
                            "javascript:alert(1)", "WIFI:T:nopass;S:x;;", "https:/a.vn"}) {
        CHECK(LinkHost(url).empty());
    }
    // The site a person reads would not be the one the phone opens.
    for (const char* url : {"https://bank.vn@evil.com/", "https://bank.vn:x@evil.com", "https://evil.com\\@bank.vn/",
                            "https://b\u1EA1nk.vn/", "https://a.vn/\u00E1", "https://a.vn/ b", "https://a.vn/\n",
                            "https://a.vn:/", "https://a.vn%2Fb.com/", "https://[::1]/"}) {
        CHECK(LinkHost(url).empty());
    }
}
'''


def source(*paths):
    return "\n".join(line for path in paths for line in path.read_text().splitlines()
                     if not line.startswith('#include "'))


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class AssistantCoreLogicTest(unittest.TestCase):
    def run_cpp(self, *parts):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "test.cc"
            path.write_text("\n".join((CHECK, *parts)))
            binary = str(path.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++23", "-fsanitize=address,undefined", str(path),
                                    "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_external_power(self):
        self.run_cpp(source(SHARED / "external_power.h"), EXTERNAL_POWER)

    def test_touch_filter(self):
        self.run_cpp(source(TOUCH / "touch_filter.h"), TOUCH_FILTER)

    def test_touch_gesture(self):
        self.run_cpp(source(TOUCH / "touch_gesture.h"), TOUCH_GESTURE)

    def test_qr_link(self):
        self.run_cpp(source(TOUCH / "qr_link.h"), QR_LINK)

    def test_background_check(self):
        self.run_cpp(source(ROOT / "main/background_check.h"), BACKGROUND_CHECK)

    def test_alarm_book(self):
        self.run_cpp(source(SHARED / "alarm_book.h", SHARED / "alarm_book.cc"), ALARM_BOOK)

    def test_lunar_calendar(self):
        table = (SHARED / "lunar_table.inc").read_text()
        code = (SHARED / "lunar_calendar.cc").read_text().replace('#include "lunar_table.inc"', table)
        self.run_cpp(source(SHARED / "lunar_calendar.h"), code.replace('#include "lunar_calendar.h"', ""),
                     LUNAR_CALENDAR)


if __name__ == "__main__":
    unittest.main()
