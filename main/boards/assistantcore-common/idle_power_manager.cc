#include "idle_power_manager.h"

#include "application.h"
#include "backlight.h"
#include "board.h"
#include "display.h"

#include <esp_log.h>
#include <esp_pm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "IdlePower"

namespace {

constexpr int kStandbyCpuMinFreqMhz = 40;
// The backlight fades in 5 ms steps from at most 100%: wait it out before the
// panel goes dark, so the screen does not flash black under a lit backlight.
constexpr int kBacklightFadeMs = 550;
// A declined standby (a sound still playing) is tried again this often.
constexpr int kStandbyRetrySeconds = 1;
// A board still running after power_off is on USB. Try again this often, so
// it powers off soon after the cable comes out.
constexpr int kPowerOffRetrySeconds = 60;

}  // namespace

IdlePowerManager::IdlePowerManager(Config config)
    : config_(std::move(config)),
      timer_(-1, config_.screen_off_seconds, config_.standby_seconds) {
    // PowerSaveTimer calls back from the esp_timer task. Every display, audio
    // and PM change runs on the main task, after the current work there.
    timer_.OnEnterSleepMode([this]() {
        low_power_.store(true);
        const uint32_t generation = generation_.load();
        Application::GetInstance().Schedule([this, generation]() { EnterScreenOff(generation); });
    });
    timer_.OnExitSleepMode([this]() { RequestExit(); });
    timer_.OnShutdownRequest([this]() { ScheduleStandby(generation_.load()); });

    esp_timer_create_args_t retry_args = {
        .callback = [](void* arg) {
            auto self = static_cast<IdlePowerManager*>(arg);
            self->ScheduleStandby(self->generation_.load());
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "idle_power_retry",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&retry_args, &retry_timer_));

    timer_.SetEnabled(true);
}

IdlePowerManager::~IdlePowerManager() {
    esp_timer_stop(retry_timer_);
    esp_timer_delete(retry_timer_);
}

bool IdlePowerManager::WakeUp() {
    generation_.fetch_add(1);
    esp_timer_stop(retry_timer_);  // ESP_ERR_INVALID_STATE when not armed
    // Before timer_.WakeUp(): its exit callback then finds nothing left to
    // do. Standby can start while the timer is outside its sleep mode
    // (dimming turned off in the portal), so the exit cannot rely on that
    // callback alone.
    const bool was_low_power = RequestExit();
    timer_.WakeUp();
    return was_low_power;
}

bool IdlePowerManager::RequestExit() {
    if (!low_power_.exchange(false)) {
        return false;
    }
    Application::GetInstance().Schedule([this]() { ExitLowPower(); });
    return true;
}

void IdlePowerManager::SetOnBattery(bool on_battery) {
    ESP_LOGI(TAG, "%s", on_battery ? "On battery: idle stages on" : "Charging: idle stages off");
    if (!on_battery) {
        WakeUp();
    }
    timer_.SetEnabled(on_battery);
}

void IdlePowerManager::ScheduleStandby(uint32_t generation) {
    Application::GetInstance().Schedule([this, generation]() { EnterStandby(generation); });
}

void IdlePowerManager::EnterScreenOff(uint32_t generation) {
    if (generation != generation_.load()) {
        return;
    }
    ESP_LOGI(TAG, "Idle: screen off");
    TurnScreenOff();
}

void IdlePowerManager::TurnScreenOff() {
    auto& board = Board::GetInstance();
    auto backlight = board.GetBacklight();
    if (backlight->brightness() > 0) {
        backlight->SetBrightness(0);
        vTaskDelay(pdMS_TO_TICKS(kBacklightFadeMs));
    }
    board.GetDisplay()->SetPowerSaveMode(true);
}

void IdlePowerManager::EnterStandby(uint32_t generation) {
    if (generation != generation_.load()) {
        return;
    }
    if (standby_) {
        TryPowerOff(generation);
        return;
    }
    auto& app = Application::GetInstance();
    if (config_.keep_awake && config_.keep_awake()) {
        KeepAwakeEnded();  // not before now
        ArmRetry(kStandbyRetrySeconds, generation);
        return;
    }
    if (!app.CanEnterSleepMode()) {
        ArmRetry(kStandbyRetrySeconds, generation);
        return;
    }
    const int standby_seconds = timer_.SecondsToShutdown();
    if (standby_seconds < 0) {
        return;  // turned off in the portal while this was waiting
    }
    const int64_t quiet_since = quiet_since_us_.load();
    const int64_t quiet_seconds = (esp_timer_get_time() - quiet_since) / 1000000;
    if (quiet_since != 0 && quiet_seconds < standby_seconds) {
        ArmRetry(standby_seconds - static_cast<int>(quiet_seconds), generation);
        return;
    }
    low_power_.store(true);
    if (generation != generation_.load()) {
        // An input landed since the check above and found nothing to wake.
        RequestExit();
        return;
    }
    ESP_LOGI(TAG, "Idle: standby, wake word off, CPU down-clocked");
    standby_ = true;
    TurnScreenOff();  // already off unless dimming is turned off
    // Switch the wake word off and leave the codec to AudioService: the input
    // task reopens the codec on every read it starts, and AudioService closes
    // the input, then the output and the amplifier, once both have been idle
    // for AUDIO_POWER_TIMEOUT_MS.
    auto& audio = app.GetAudioService();
    wake_word_was_running_ = audio.IsWakeWordRunning();
    if (wake_word_was_running_) {
        audio.EnableWakeWordDetection(false);
    }
    SetCpuStandby(true);
    TryPowerOff(generation);
}

void IdlePowerManager::TryPowerOff(uint32_t generation) {
    if (!config_.power_off) {
        return;
    }
    if (config_.hold_power && config_.hold_power()) {
        ArmRetry(kPowerOffRetrySeconds, generation);
        return;
    }
    ESP_LOGI(TAG, "Idle: power off");
    config_.power_off();
    // Still running: USB powers the board.
    if (generation == generation_.load()) {
        ESP_LOGI(TAG, "Still powered (USB), staying in standby");
        ArmRetry(kPowerOffRetrySeconds, generation);
    }
}

void IdlePowerManager::ExitLowPower() {
    auto& app = Application::GetInstance();
    if (standby_) {
        standby_ = false;
        SetCpuStandby(false);
        // The idle branch of the state machine turns the wake word on when the
        // device next reaches idle; when it is idle already, nothing else will.
        if (wake_word_was_running_ && app.GetDeviceState() == kDeviceStateIdle) {
            app.GetAudioService().EnableWakeWordDetection(true);
        }
        wake_word_was_running_ = false;
        ESP_LOGI(TAG, "Wake: standby off");
    }
    auto& board = Board::GetInstance();
    board.GetDisplay()->SetPowerSaveMode(false);
    board.GetBacklight()->RestoreBrightness();
    if (config_.on_wake) {
        config_.on_wake();
    }
}

void IdlePowerManager::ArmRetry(int seconds, uint32_t generation) {
    esp_timer_stop(retry_timer_);
    esp_err_t err = esp_timer_start_once(retry_timer_, static_cast<uint64_t>(seconds) * 1000000);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Retry timer start failed: %s", esp_err_to_name(err));
    }
    if (generation != generation_.load()) {
        esp_timer_stop(retry_timer_);  // WakeUp() stopped it just before it was armed
    }
}

void IdlePowerManager::SetCpuStandby(bool standby) {
    esp_pm_config_t pm_config = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = standby ? kStandbyCpuMinFreqMhz : CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .light_sleep_enable = false,
    };
    esp_err_t err = esp_pm_configure(&pm_config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CPU frequency change failed: %s", esp_err_to_name(err));
    }
}
