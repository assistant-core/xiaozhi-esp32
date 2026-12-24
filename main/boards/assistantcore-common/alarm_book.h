#ifndef ALARM_BOOK_H
#define ALARM_BOOK_H

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The timers and alarms of the device, without clock, storage or sound, so it
// runs on the host too. AlarmService drives it.
//
// The device's clock already runs in local time (the server's answer includes
// the offset, and no time zone is set), so a day is 86400 s here.
class AlarmBook {
public:
    static constexpr size_t kMaxAlarms = 10;
    static constexpr int kMaxTimerSeconds = 24 * 3600;
    static constexpr size_t kMaxLabelBytes = 60;
    // Found this late (the device was off), an alarm is dropped, not rung.
    static constexpr int64_t kMaxLateSeconds = 10 * 60;

    struct Now {
        int64_t mono_us;  // since boot
        int64_t wall_s;   // local time, only if wall_valid
        bool wall_valid;
    };

    struct Alarm {
        int id = 0;
        bool timer = false;
        // A timer runs on the time since boot, so a clock correction does not
        // move it. -1 after a restart, until the clock is set.
        int64_t due_us = -1;
        // An alarm's next ring in local time. A timer's too, to survive a
        // restart; 0 while the clock is not set.
        int64_t due_wall_s = 0;
        int hour = 0;
        int minute = 0;
        uint8_t days = 0;  // bit 0 is Sunday; 0 rings once
        std::string label;
    };

    // Null when the book is full.
    const Alarm* AddTimer(const Now& now, int seconds, std::string_view label);
    const Alarm* AddAlarm(const Now& now, int hour, int minute, uint8_t days,
                          std::string_view label);
    bool Cancel(int id);
    void Clear() { alarms_.clear(); }
    const std::vector<Alarm>& alarms() const { return alarms_; }

    // Takes out what is due now. An alarm that repeats moves to its next day;
    // what came due while the device was off is dropped. *changed: the book
    // must be saved.
    std::vector<Alarm> TakeDue(const Now& now, bool* changed);

    // Seconds until alarm rings; nullopt while the clock is not set.
    static std::optional<int64_t> SecondsLeft(const Alarm& alarm, const Now& now);
    // Those whose time is known, the one that rings first in front.
    std::vector<const Alarm*> Upcoming(const Now& now) const;

    std::string Serialize() const;
    void Deserialize(std::string_view text);

    // The first hour:minute after wall_s on one of days (0: any day).
    static int64_t NextOccurrence(int64_t wall_s, int hour, int minute, uint8_t days);
    // "7:05" or "07:05".
    static bool ParseTime(std::string_view text, int* hour, int* minute);
    // "", "once", "daily", "weekdays", "weekends" or "mon,wed,fri".
    static bool ParseDays(std::string_view text, uint8_t* days);
    static std::string FormatDays(uint8_t days);

private:
    std::vector<Alarm> alarms_;

    const Alarm* Add(Alarm alarm, std::string_view label);
    static std::string CleanLabel(std::string_view label);
};

#endif  // ALARM_BOOK_H
