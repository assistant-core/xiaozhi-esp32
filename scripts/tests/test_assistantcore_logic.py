"""Run the Assistant Core power, touch, background check and alarm logic on the host."""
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

TOUCH_GESTURE = r'''
using E = TouchGesture::Event;
int main() {
    const int64_t ms = 1000;
    {   // Double tap
        TouchGesture g;
        CHECK(g.Update(false, 0) == E::kNone);
        CHECK(g.Update(true, 100 * ms) == E::kPress);
        CHECK(g.Update(false, 200 * ms) == E::kNone);
        CHECK(g.Update(true, 400 * ms) == E::kPress);
        CHECK(g.Update(false, 500 * ms) == E::kDoubleTap);
        // A third tap starts over.
        CHECK(g.Update(true, 600 * ms) == E::kPress);
        CHECK(g.Update(false, 700 * ms) == E::kNone);
    }
    {   // Two slow taps, and a press too long for a tap but too short for a hold
        TouchGesture g;
        g.Update(true, 0); g.Update(false, 100 * ms);
        g.Update(true, 600 * ms);
        CHECK(g.Update(false, 700 * ms) == E::kNone);
        g.Update(true, 800 * ms);
        CHECK(g.Update(false, 1200 * ms) == E::kNone);
        g.Update(true, 1300 * ms);
        CHECK(g.Update(false, 1400 * ms) == E::kNone);
    }
    {   // Hold, once per touch, and a tap after it is a first tap
        TouchGesture g;
        g.Update(true, 0);
        CHECK(g.Update(true, 450 * ms) == E::kNone);
        CHECK(g.Update(true, 500 * ms) == E::kHoldStart);
        CHECK(g.Update(true, 5000 * ms) == E::kNone);
        CHECK(g.Update(false, 5050 * ms) == E::kHoldEnd);
        g.Update(true, 5100 * ms);
        CHECK(g.Update(false, 5200 * ms) == E::kNone);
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
        CHECK(g.Update(false, 2300 * ms) == E::kNone);  // the first tap that counts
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
        CHECK(back.Next({5 * s, 20, false}) == nullptr);
        // 16 minutes later: the 00:05 alarm is dropped, the timer still rings.
        auto due = back.TakeDue({10 * s, thursday + 960, true}, &changed);
        CHECK(due.size() == 1 && due[0].timer);
        CHECK(back.alarms().size() == 1 && back.Next({10 * s, thursday + 960, true})->hour == 6);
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

    def test_touch_gesture(self):
        self.run_cpp(source(TOUCH / "touch_gesture.h"), TOUCH_GESTURE)

    def test_background_check(self):
        self.run_cpp(source(ROOT / "main/background_check.h"), BACKGROUND_CHECK)

    def test_alarm_book(self):
        self.run_cpp(source(SHARED / "alarm_book.h", SHARED / "alarm_book.cc"), ALARM_BOOK)


if __name__ == "__main__":
    unittest.main()
