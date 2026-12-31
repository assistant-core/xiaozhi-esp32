#ifndef IDLE_POWER_MANAGER_H
#define IDLE_POWER_MANAGER_H

#include "power_save_timer.h"

#include <esp_timer.h>

#include <atomic>
#include <cstdint>
#include <functional>

// Idle power policy of the Assistant Core battery boards. Both stages count
// from the last activity (a key, a touch or a conversation) and run only on
// battery:
//
//   screen_off_seconds   backlight off, panel asleep, face frozen
//   standby_seconds      wake word off (the codec then closes on its own),
//                        CPU down-clocked to 40 MHz; Wi-Fi and the MQTT
//                        session stay up, so waking takes no reconnect.
//                        In between the chip is in light sleep
//
// Light sleep is on in standby only. PowerSaveTimer counts on an esp_timer with
// skip_unhandled_events, which does not wake the chip, so light sleep any
// earlier would stretch both deadlines. In standby both have passed, and the
// 1 s timers left (clock, alarms) run at the next poll. The board must poll its
// inputs often enough to wake, and keep the pins it needs (gpio_sleep_sel_dis).
// It needs CONFIG_PM_ENABLE and CONFIG_FREERTOS_USE_TICKLESS_IDLE.
//
// The portal's sleep settings (sleep_mode, sleep_dim_min, sleep_off_min)
// override the two deadlines through PowerSaveTimer.
class IdlePowerManager {
public:
    struct Config {
        int screen_off_seconds = 60;
        int standby_seconds = 300;
        // Runs on the main task once a wake has turned the screen back on.
        std::function<void()> on_wake;
        // While true, standby waits: music needs the full CPU and the codec, or
        // the board is on the cable. The screen still turns off. Standby then
        // counts from the last time this was true; KeepAwakeEnded() marks an
        // end that the check, once a second, could miss.
        std::function<bool()> keep_awake;
    };

    explicit IdlePowerManager(Config config);
    ~IdlePowerManager();

    IdlePowerManager(const IdlePowerManager&) = delete;
    IdlePowerManager& operator=(const IdlePowerManager&) = delete;

    // Call on every key press, touch or conversation start. Returns true when
    // the screen was off: the input only woke the device and should not act.
    bool WakeUp();

    // Standby counts from here, so the wake word outlives the music. The
    // screen stays as it is. Any task.
    void KeepAwakeEnded() { quiet_since_us_.store(esp_timer_get_time()); }

    // The stages run only on battery; charging wakes the device and keeps it on.
    void SetOnBattery(bool on_battery);

    // Screen off or standby: nobody is looking at the screen.
    bool IsLowPower() const { return low_power_.load(); }

    // The last stage. Any task.
    bool IsStandby() const { return standby_.load(); }

private:
    Config config_;
    PowerSaveTimer timer_;
    esp_timer_handle_t retry_timer_ = nullptr;

    // Screen off or standby. Set from the timer and main tasks, cleared by
    // the first input that wakes the device.
    std::atomic<bool> low_power_{false};
    // Bumped on every wake; a queued stage from an older idle cycle is dropped.
    std::atomic<uint32_t> generation_{0};

    std::atomic<int64_t> quiet_since_us_{0};  // set by KeepAwakeEnded

    std::atomic<bool> standby_{false};  // changed on the main task only

    // Main task only.
    bool wake_word_was_running_ = false;

    bool RequestExit();
    void ScheduleStandby(uint32_t generation);
    void EnterScreenOff(uint32_t generation);
    void TurnScreenOff();
    void EnterStandby(uint32_t generation);
    void ExitLowPower();
    void ArmRetry(int seconds, uint32_t generation);
    static void SetCpuStandby(bool standby);
};

#endif  // IDLE_POWER_MANAGER_H
