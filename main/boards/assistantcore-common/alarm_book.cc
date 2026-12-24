#include "alarm_book.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace {

constexpr int64_t kDay = 86400;
constexpr const char* kDayNames[] = {"sun", "mon", "tue", "wed", "thu", "fri", "sat"};
constexpr uint8_t kEveryDay = 0x7F;
constexpr uint8_t kWeekdays = 0x3E;
constexpr uint8_t kWeekend = 0x41;

int64_t FloorSeconds(int64_t us) { return us >= 0 ? us / 1000000 : -((-us + 999999) / 1000000); }

}  // namespace

std::string AlarmBook::CleanLabel(std::string_view label) {
    std::string clean;
    for (char c : label) {
        // Serialize() separates with these.
        clean += static_cast<unsigned char>(c) < ' ' || c == '|' ? ' ' : c;
    }
    if (clean.size() > kMaxLabelBytes) {
        size_t end = kMaxLabelBytes;
        while (end > 0 && (static_cast<unsigned char>(clean[end]) & 0xC0) == 0x80) {
            --end;  // not inside a UTF-8 character
        }
        clean.resize(end);
    }
    return clean;
}

const AlarmBook::Alarm* AlarmBook::Add(Alarm alarm, std::string_view label) {
    if (alarms_.size() >= kMaxAlarms) {
        return nullptr;
    }
    alarm.id = 1;
    while (std::any_of(alarms_.begin(), alarms_.end(),
                       [&](const Alarm& other) { return other.id == alarm.id; })) {
        ++alarm.id;
    }
    alarm.label = CleanLabel(label);
    alarms_.push_back(std::move(alarm));
    return &alarms_.back();
}

const AlarmBook::Alarm* AlarmBook::AddTimer(const Now& now, int seconds, std::string_view label) {
    Alarm alarm;
    alarm.timer = true;
    alarm.due_us = now.mono_us + int64_t(seconds) * 1000000;
    alarm.due_wall_s = now.wall_valid ? now.wall_s + seconds : 0;
    return Add(std::move(alarm), label);
}

const AlarmBook::Alarm* AlarmBook::AddAlarm(const Now& now, int hour, int minute, uint8_t days,
                                            std::string_view label) {
    Alarm alarm;
    alarm.hour = hour;
    alarm.minute = minute;
    alarm.days = days;
    alarm.due_wall_s = NextOccurrence(now.wall_s, hour, minute, days);
    return Add(std::move(alarm), label);
}

bool AlarmBook::Cancel(int id) {
    return std::erase_if(alarms_, [id](const Alarm& alarm) { return alarm.id == id; }) > 0;
}

std::vector<AlarmBook::Alarm> AlarmBook::TakeDue(const Now& now, bool* changed) {
    *changed = false;
    std::vector<Alarm> due;
    for (auto it = alarms_.begin(); it != alarms_.end();) {
        auto& alarm = *it;
        if (alarm.timer && now.wall_valid) {
            if (alarm.due_us < 0) {  // read back after a restart
                alarm.due_us = now.mono_us + (alarm.due_wall_s - now.wall_s) * 1000000;
                if (alarm.due_us < 0) {
                    alarm.due_us = 0;
                }
            } else {
                // Set before the clock was, or the clock was corrected.
                const int64_t wall = now.wall_s + FloorSeconds(alarm.due_us - now.mono_us);
                if (std::llabs(wall - alarm.due_wall_s) > 60) {
                    alarm.due_wall_s = wall;
                    *changed = true;
                }
            }
        }
        const auto left = SecondsLeft(alarm, now);
        if (!left || *left > 0) {
            ++it;
            continue;
        }
        *changed = true;
        // By the clock: a timer that ran out before the restart was cut to 0 above.
        const int64_t late = now.wall_valid && alarm.due_wall_s != 0
                                 ? now.wall_s - alarm.due_wall_s
                                 : -*left;
        if (late <= kMaxLateSeconds) {
            due.push_back(alarm);
        }
        if (alarm.days != 0) {
            alarm.due_wall_s = NextOccurrence(now.wall_s, alarm.hour, alarm.minute, alarm.days);
            ++it;
        } else {
            it = alarms_.erase(it);
        }
    }
    return due;
}

std::optional<int64_t> AlarmBook::SecondsLeft(const Alarm& alarm, const Now& now) {
    if (alarm.timer) {
        if (alarm.due_us < 0) {
            return std::nullopt;
        }
        // Rounded up: a 5 min timer starts at 5:00, and 0 is due.
        return -FloorSeconds(now.mono_us - alarm.due_us);
    }
    if (!now.wall_valid) {
        return std::nullopt;
    }
    return alarm.due_wall_s - now.wall_s;
}

std::vector<const AlarmBook::Alarm*> AlarmBook::Upcoming(const Now& now) const {
    std::vector<const Alarm*> upcoming;
    for (const auto& alarm : alarms_) {
        if (SecondsLeft(alarm, now)) {
            upcoming.push_back(&alarm);
        }
    }
    std::stable_sort(upcoming.begin(), upcoming.end(), [&](const Alarm* a, const Alarm* b) {
        return *SecondsLeft(*a, now) < *SecondsLeft(*b, now);
    });
    return upcoming;
}

// One line each: id|timer|due|hour|minute|days|label
std::string AlarmBook::Serialize() const {
    std::string text;
    for (const auto& alarm : alarms_) {
        char line[80];
        snprintf(line, sizeof(line), "%d|%d|%lld|%d|%d|%d|", alarm.id, alarm.timer ? 1 : 0,
                 static_cast<long long>(alarm.due_wall_s), alarm.hour, alarm.minute, alarm.days);
        text += line;
        text += alarm.label;
        text += '\n';
    }
    return text;
}

void AlarmBook::Deserialize(std::string_view text) {
    alarms_.clear();
    while (!text.empty() && alarms_.size() < kMaxAlarms) {
        const auto end = text.find('\n');
        const std::string line(text.substr(0, end));
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        Alarm alarm;
        int timer = 0;
        int days = 0;
        int label = 0;
        long long due = 0;
        if (sscanf(line.c_str(), "%d|%d|%lld|%d|%d|%d|%n", &alarm.id, &timer, &due, &alarm.hour,
                   &alarm.minute, &days, &label) != 6 ||
            label == 0 || due <= 0) {
            continue;  // a timer set before the clock was cannot be placed again
        }
        alarm.timer = timer != 0;
        alarm.due_wall_s = due;
        alarm.days = static_cast<uint8_t>(days & kEveryDay);
        alarm.label = line.substr(label);
        alarms_.push_back(std::move(alarm));
    }
}

int64_t AlarmBook::NextOccurrence(int64_t wall_s, int hour, int minute, uint8_t days) {
    const int64_t today = wall_s / kDay;
    for (int64_t day = today;; ++day) {
        const int weekday = static_cast<int>((day + 4) % 7);  // 1970-01-01 was a Thursday
        const int64_t time = day * kDay + hour * 3600 + minute * 60;
        if (time > wall_s && (days == 0 || (days >> weekday & 1))) {
            return time;
        }
    }
}

bool AlarmBook::ParseTime(std::string_view text, int* hour, int* minute) {
    const std::string copy(text);
    int end = 0;
    return sscanf(copy.c_str(), "%2d:%2d%n", hour, minute, &end) == 2 &&
           end == static_cast<int>(copy.size()) && *hour >= 0 && *hour <= 23 && *minute >= 0 &&
           *minute <= 59;
}

bool AlarmBook::ParseDays(std::string_view text, uint8_t* days) {
    std::string lower;
    for (char c : text) {
        if (c != ' ') {
            lower += static_cast<char>(tolower(static_cast<unsigned char>(c)));
        }
    }
    *days = 0;
    if (lower.empty() || lower == "once") {
        return true;
    }
    if (lower == "daily") {
        *days = kEveryDay;
        return true;
    }
    if (lower == "weekdays") {
        *days = kWeekdays;
        return true;
    }
    if (lower == "weekends") {
        *days = kWeekend;
        return true;
    }
    std::string_view rest(lower);
    while (true) {
        const auto comma = rest.find(',');
        const auto name = rest.substr(0, comma);
        const auto it = std::find(std::begin(kDayNames), std::end(kDayNames), name);
        if (it == std::end(kDayNames)) {
            return false;
        }
        *days |= 1 << (it - std::begin(kDayNames));
        if (comma == std::string_view::npos) {
            return true;
        }
        rest.remove_prefix(comma + 1);
    }
}

std::string AlarmBook::FormatDays(uint8_t days) {
    if (days == 0) {
        return "once";
    }
    if (days == kEveryDay) {
        return "daily";
    }
    std::string text;
    for (int i = 0; i < 7; i++) {
        if (days >> i & 1) {
            text += text.empty() ? "" : ",";
            text += kDayNames[i];
        }
    }
    return text;
}
