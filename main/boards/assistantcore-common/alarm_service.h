#ifndef ALARM_SERVICE_H
#define ALARM_SERVICE_H

#include "alarm_book.h"

#include <esp_timer.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Timers and alarms that ring on the device itself: no server, no LLM and no
// network once they are set. They are kept in NVS, so they survive a restart.
//
// The assistant sets them with the self.alarm.* tools. A ring wakes the
// screen, shows the label and repeats a sound for a minute, or until a key, a
// touch or the wake word. During a conversation it waits for the reply to end
// and then closes the conversation.
class AlarmService {
public:
    struct Config {
        std::function<void()> wake;       // turn the screen on
        std::function<void()> on_change;  // ringing started or stopped. Main task
    };

    // What the screens show.
    struct Upcoming {
        bool timer = false;
        int64_t due_us = 0;  // in esp_timer time
        int hour = 0;
        int minute = 0;
        uint8_t days = 0;  // as in AlarmBook::Alarm
        std::string label;
    };

    static AlarmService& GetInstance();
    AlarmService(const AlarmService&) = delete;
    AlarmService& operator=(const AlarmService&) = delete;

    // Reads the saved alarms. Call once.
    void Initialize(Config config);
    // Adds the self.alarm.* tools.
    void RegisterTools();

    // Every key and touch asks this first: true means it only silenced the
    // ring and should do nothing else. Any task.
    bool StopRinging();
    bool IsRinging() const { return ringing_.load(); }

    // Something is set or ringing: the board must not power off. Any task.
    bool HasPending() const { return pending_.load(); }
    // The one that rings first in front. Any task.
    std::vector<Upcoming> GetUpcoming() const;
    std::optional<Upcoming> GetNext() const;
    bool DueWithin(int seconds) const;

private:
    AlarmService() = default;

    Config config_;
    esp_timer_handle_t timer_ = nullptr;
    std::atomic<bool> ringing_{false};
    std::atomic<bool> pending_{false};
    mutable std::mutex upcoming_mutex_;
    std::vector<Upcoming> upcoming_;  // under upcoming_mutex_

    // Main task only.
    AlarmBook book_;
    std::vector<AlarmBook::Alarm> due_;  // waiting to ring
    AlarmBook::Alarm current_;           // ringing
    int64_t due_since_us_ = 0;
    int64_t ring_started_us_ = 0;

    static AlarmBook::Now Now();
    static std::string Title(const AlarmBook::Alarm& alarm);
    std::string Describe(const AlarmBook::Alarm& alarm) const;
    void Tick();
    void TryToRing();
    void StartRinging();
    void KeepRinging();
    void EndRinging();
    void PlayRing();
    void Save();
    void Publish();
    // One each, as all their parameters in one function outgrow its stack frame limit.
    void AddSetTool();
    void AddListTool();
    void AddCancelTool();
};

#endif  // ALARM_SERVICE_H
