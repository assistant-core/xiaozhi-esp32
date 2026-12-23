#ifndef BACKGROUND_CHECK_H
#define BACKGROUND_CHECK_H

#include <cstdint>
#include <ctime>

// When a device that stays on asks the server for the time and new firmware
// again: every 6 hours, and once in the quiet hours of each night, the only
// time an update found this way is installed. No clock, no installs.
class BackgroundCheck {
public:
    // random spreads the units out, so they do not all ask at 02:00.
    void Start(int64_t now_us, uint32_t random) {
        jitter_s_ = random % kMaxJitterSeconds;
        next_us_ = now_us + kIntervalSeconds * kSecond;
        last_us_ = now_us;
        started_ = true;
    }

    // local_time: the device's clock, which already runs in local time.
    bool Due(int64_t now_us, time_t local_time) const {
        if (!started_) {
            return false;
        }
        if (now_us >= next_us_) {
            return true;
        }
        const int64_t since_quiet_start = SecondOfDay(local_time) - kQuietStartSeconds;
        return !failed_ && IsQuietTime(local_time) && since_quiet_start >= jitter_s_ &&
               now_us - last_us_ >= kNightGapSeconds * kSecond;
    }

    void Done(int64_t now_us, bool ok) {
        failed_ = !ok;
        last_us_ = now_us;
        next_us_ = now_us + (ok ? kIntervalSeconds : kRetrySeconds) * kSecond;
    }

    static bool IsQuietTime(time_t local_time) {
        if (local_time < kFirstValidTime) {
            return false;
        }
        const int64_t second = SecondOfDay(local_time);
        return second >= kQuietStartSeconds && second < kQuietEndSeconds;
    }

private:
    static constexpr int64_t kSecond = 1000000;
    static constexpr int64_t kIntervalSeconds = 6 * 3600;
    static constexpr int64_t kRetrySeconds = 30 * 60;
    // With the jitter, shorter than the quiet hours: whenever the last check
    // was, one falls inside them.
    static constexpr int64_t kNightGapSeconds = 2 * 3600;
    static constexpr int64_t kMaxJitterSeconds = 45 * 60;
    static constexpr int64_t kQuietStartSeconds = 2 * 3600;
    static constexpr int64_t kQuietEndSeconds = 5 * 3600;
    static constexpr time_t kFirstValidTime = 1735689600;  // 2025-01-01; unset reads 1970

    static int64_t SecondOfDay(time_t local_time) { return local_time % 86400; }

    bool started_ = false;
    bool failed_ = false;
    int64_t jitter_s_ = 0;
    int64_t next_us_ = 0;
    int64_t last_us_ = 0;
};

#endif  // BACKGROUND_CHECK_H
