#include "alarm_service.h"

#include "application.h"
#include "assets/lang_config.h"
#include "audio_codec.h"
#include "board.h"
#include "display.h"
#include "mcp_server.h"
#include "settings.h"

#include <esp_log.h>

#include <cstdio>
#include <ctime>
#include <string_view>

#define TAG "AlarmService"

namespace {

constexpr bool kVietnamese = std::string_view(Lang::CODE).starts_with("vi");
constexpr const char* kTimerDone = kVietnamese ? "Hết giờ" : "Time's up";
constexpr const char* kTimerMessage =
    kVietnamese ? "Hẹn giờ đã xong" : "The timer has finished";
constexpr const char* kAlarm = kVietnamese ? "Báo thức" : "Alarm";

constexpr int64_t kSecondUs = 1000000;
constexpr int64_t kRingUs = 60 * kSecondUs;
constexpr int64_t kHeardUs = 5 * kSecondUs;
// A conversation that is only listening is closed for a ring, but someone
// who is talking gets this long to finish.
constexpr int64_t kLetTalkUs = 10 * kSecondUs;
// Setup, an update or a very long notification: too late to ring after this.
constexpr int64_t kGiveUpUs = 10 * 60 * kSecondUs;
constexpr int64_t kFirstValidTime = 1735689600;  // 2025-01-01; the unset clock reads 1970

}  // namespace

AlarmService& AlarmService::GetInstance() {
    static AlarmService instance;
    return instance;
}

AlarmBook::Now AlarmService::Now() {
    const int64_t wall = time(nullptr);
    return {.mono_us = esp_timer_get_time(), .wall_s = wall, .wall_valid = wall >= kFirstValidTime};
}

void AlarmService::Initialize(Config config) {
    config_ = std::move(config);
    {
        Settings settings("alarms", false);
        book_.Deserialize(settings.GetString("book"));
    }
    Publish();

    esp_timer_create_args_t args = {
        .callback = [](void* arg) {
            auto self = static_cast<AlarmService*>(arg);
            if (self->HasPending()) {
                Application::GetInstance().Schedule([self]() { self->Tick(); });
            }
        },
        .arg = this,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "alarms",
        .skip_unhandled_events = true,
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer_));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer_, kSecondUs));
}

void AlarmService::Save() {
    Settings settings("alarms", true);
    settings.SetString("book", book_.Serialize());
}

void AlarmService::Publish() {
    const auto now = Now();
    std::vector<Upcoming> upcoming;
    for (const auto* alarm : book_.Upcoming(now)) {
        upcoming.push_back({
            .timer = alarm->timer,
            .due_us = alarm->timer ? alarm->due_us
                                   : now.mono_us + (alarm->due_wall_s - now.wall_s) * kSecondUs,
            .hour = alarm->hour,
            .minute = alarm->minute,
            .days = alarm->days,
            .label = alarm->label,
        });
    }
    {
        std::lock_guard<std::mutex> lock(upcoming_mutex_);
        upcoming_ = std::move(upcoming);
    }
    pending_.store(!book_.alarms().empty() || !due_.empty() || ringing_.load());
}

std::vector<AlarmService::Upcoming> AlarmService::GetUpcoming() const {
    std::lock_guard<std::mutex> lock(upcoming_mutex_);
    return upcoming_;
}

std::optional<AlarmService::Upcoming> AlarmService::GetNext() const {
    std::lock_guard<std::mutex> lock(upcoming_mutex_);
    return upcoming_.empty() ? std::nullopt : std::optional(upcoming_.front());
}

bool AlarmService::DueWithin(int seconds) const {
    const auto next = GetNext();
    return IsRinging() ||
           (next && next->due_us - esp_timer_get_time() <= int64_t(seconds) * kSecondUs);
}

void AlarmService::Tick() {
    bool changed = false;
    auto due = book_.TakeDue(Now(), &changed);
    if (changed) {
        Save();
    }
    if (!due.empty()) {
        if (due_.empty()) {
            due_since_us_ = esp_timer_get_time();
        }
        for (auto& alarm : due) {
            ESP_LOGI(TAG, "Due: %s", Title(alarm).c_str());
            due_.push_back(std::move(alarm));
        }
        if (ringing_.load()) {
            StartRinging();  // show the new one and ring a full minute again
        } else if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            Board::GetInstance().GetDisplay()->ShowNotification(Title(due_.back()).c_str(), 10000);
        }
    }
    Publish();
    if (ringing_.load()) {
        KeepRinging();
    } else if (!due_.empty()) {
        TryToRing();
    }
}

void AlarmService::TryToRing() {
    auto& app = Application::GetInstance();
    const int64_t waited = esp_timer_get_time() - due_since_us_;
    const auto state = app.GetDeviceState();
    if (state == kDeviceStateIdle) {
        StartRinging();
    } else if (waited > kGiveUpUs) {
        ESP_LOGW(TAG, "Not rung: the device stayed busy");
        due_.clear();
        Publish();
    } else if (state == kDeviceStateListening && (!app.IsVoiceDetected() || waited > kLetTalkUs)) {
        ESP_LOGI(TAG, "Ending the conversation to ring");
        app.ToggleChatState();
    }
}

void AlarmService::StartRinging() {
    // Out of due_ now: a tick between a key press and EndRinging() must not
    // find it and ring again.
    current_ = std::move(due_.back());
    due_.clear();
    ring_started_us_ = esp_timer_get_time();
    ringing_.store(true);
    if (config_.wake) {
        config_.wake();
    }
    // Behind the wake, which is queued on this task too.
    Application::GetInstance().Schedule([this]() {
        auto& app = Application::GetInstance();
        if (!ringing_.load() || app.GetDeviceState() != kDeviceStateIdle) {
            return;
        }
        const auto title = Title(current_);
        app.Alert(current_.timer ? kTimerDone : kAlarm, title.c_str(), "surprised");
        PlayRing();
        if (config_.on_change) {
            config_.on_change();
        }
    });
}

void AlarmService::KeepRinging() {
    const auto state = Application::GetInstance().GetDeviceState();
    const int64_t rung = esp_timer_get_time() - ring_started_us_;
    if (state != kDeviceStateIdle) {
        // The wake word, or something from the server: they take over.
        if (ringing_.exchange(false)) {
            if (rung < kHeardUs &&
                (state == kDeviceStateSpeaking || state == kDeviceStateNotifying)) {
                // A reply cut it off before anyone could notice: ring after it.
                due_.push_back(std::move(current_));
                due_since_us_ = esp_timer_get_time();
            }
            EndRinging();
        }
    } else if (rung > kRingUs) {
        StopRinging();
    } else {
        PlayRing();
    }
}

// Only into an empty queue: a full one would block the main task.
void AlarmService::PlayRing() {
    auto& audio = Application::GetInstance().GetAudioService();
    if (audio.IsPlaybackIdle()) {
        audio.PlaySound(Lang::Sounds::OGG_ALARM);
    }
}

bool AlarmService::StopRinging() {
    if (!ringing_.exchange(false)) {
        return false;
    }
    Application::GetInstance().Schedule([this]() { EndRinging(); });
    return true;
}

void AlarmService::EndRinging() {
    if (ringing_.load()) {
        return;  // another one came due meanwhile
    }
    ESP_LOGI(TAG, "Ring ended");
    Publish();
    auto& app = Application::GetInstance();
    if (app.GetDeviceState() == kDeviceStateIdle) {
        app.GetAudioService().ResetDecoder();
        app.DismissAlert();
    }
    if (config_.on_change) {
        config_.on_change();
    }
}

std::string AlarmService::Title(const AlarmBook::Alarm& alarm) {
    std::string title = alarm.label;
    if (alarm.timer) {
        return title.empty() ? kTimerMessage : title;
    }
    char time[8];
    snprintf(time, sizeof(time), "%02d:%02d", alarm.hour, alarm.minute);
    return title.empty() ? std::string(kAlarm) + " " + time : std::string(time) + " " + title;
}

std::string AlarmService::Describe(const AlarmBook::Alarm& alarm) const {
    const auto now = Now();
    char text[120];
    const auto left = AlarmBook::SecondsLeft(alarm, now);
    std::string out = alarm.timer ? "Timer" : "Alarm";
    out += " " + std::to_string(alarm.id);
    if (!alarm.label.empty()) {
        out += " \"" + alarm.label + "\"";
    }
    if (left) {
        snprintf(text, sizeof(text), " rings in %lld h %lld min %lld s",
                 static_cast<long long>(*left / 3600), static_cast<long long>(*left / 60 % 60),
                 static_cast<long long>(*left % 60));
        out += text;
    }
    if (now.wall_valid && alarm.due_wall_s > 0) {
        const time_t due = alarm.due_wall_s;
        struct tm tm;
        gmtime_r(&due, &tm);  // the clock holds local time already
        strftime(text, sizeof(text), ", at %H:%M on %a %Y-%m-%d", &tm);
        out += text;
    }
    if (!alarm.timer) {
        out += ", repeats: " + AlarmBook::FormatDays(alarm.days);
    }
    return out + ".";
}

void AlarmService::RegisterTools() {
    AddSetTool();
    AddListTool();
    AddCancelTool();
}

void AlarmService::AddSetTool() {
    // Added one by one: a braced list keeps every one on the stack at once.
    PropertyList parameters;
    parameters.AddProperty(
        Property("after_seconds", kPropertyTypeInteger, 0, 0, AlarmBook::kMaxTimerSeconds)
            .SetDescription("For a timer: the seconds until it rings, such as 600 for 10 "
                            "minutes. Default: 0, no timer."));
    parameters.AddProperty(
        Property("time", kPropertyTypeString, std::string(""))
            .SetDescription("For an alarm: the local time as 24-hour HH:MM, such as 06:30. "
                            "Default: empty, no alarm."));
    parameters.AddProperty(
        Property("days", kPropertyTypeString, std::string("once"))
            .SetDescription("For an alarm: once, daily, weekdays, weekends, or a list of days "
                            "such as mon,wed,fri. Default: once."));
    parameters.AddProperty(
        Property("label", kPropertyTypeString, std::string(""))
            .SetDescription("What it is for, in a few words: the screen shows it when it "
                            "rings. Default: empty."));

    McpServer::GetInstance().AddTool(
        "self.alarm.set",
        "Set a countdown timer or an alarm clock on this device, for example \"set a 10 minute "
        "timer\" or \"wake me at 6:30\". It rings on the device for a minute, even without "
        "internet. It only rings: a task the assistant must do later does not belong here. Give "
        "exactly one of after_seconds (a timer) or time (an alarm).",
        parameters,
        [this](const PropertyList& properties) -> ToolResult {
            const int seconds = properties["after_seconds"].value<int>();
            const auto time = properties["time"].value<std::string>();
            const auto label = properties["label"].value<std::string>();
            if ((seconds > 0) == !time.empty()) {
                return std::unexpected("Give exactly one of after_seconds or time.");
            }
            const auto now = Now();
            const AlarmBook::Alarm* alarm = nullptr;
            if (seconds > 0) {
                alarm = book_.AddTimer(now, seconds, label);
            } else {
                int hour = 0;
                int minute = 0;
                uint8_t days = 0;
                if (!AlarmBook::ParseTime(time, &hour, &minute)) {
                    return std::unexpected("time must be 24-hour HH:MM, for example 06:30.");
                }
                if (!AlarmBook::ParseDays(properties["days"].value<std::string>(), &days)) {
                    return std::unexpected(
                        "days must be once, daily, weekdays, weekends, or a list like mon,wed,fri.");
                }
                if (!now.wall_valid) {
                    return std::unexpected(
                        "The device does not know the time yet. A timer still works.");
                }
                alarm = book_.AddAlarm(now, hour, minute, days, label);
            }
            if (alarm == nullptr) {
                return std::unexpected("Too many alarms are set (10). Cancel one first.");
            }
            std::string result = "Set. " + Describe(*alarm);
            auto codec = Board::GetInstance().GetAudioCodec();
            if (codec != nullptr && codec->output_volume() == 0) {
                result += " The speaker is muted, so it would ring without a sound: offer to turn "
                          "the volume up.";
            }
            Save();
            Publish();
            return result;
        });
}

void AlarmService::AddListTool() {
    McpServer::GetInstance().AddTool(
        "self.alarm.list", "List the timers and alarms set on this device, with their ids.",
        PropertyList(), [this](const PropertyList&) -> ToolResult {
            if (book_.alarms().empty()) {
                return std::string("None set.");
            }
            std::string list;
            for (const auto& alarm : book_.alarms()) {
                list += Describe(alarm) + "\n";
            }
            return list;
        });
}

void AlarmService::AddCancelTool() {
    McpServer::GetInstance().AddTool(
        "self.alarm.cancel", "Cancel one timer or alarm on this device, or all of them.",
        PropertyList({Property("id", kPropertyTypeInteger, 0, 1000)
                          .SetDescription("The id from self.alarm.list, or 0 for all.")}),
        [this](const PropertyList& properties) -> ToolResult {
            const int id = properties["id"].value<int>();
            if (id == 0) {
                book_.Clear();
            } else if (!book_.Cancel(id)) {
                return std::unexpected(
                    "No timer or alarm has this id: read them with self.alarm.list.");
            }
            Save();
            Publish();
            return std::string("Cancelled.");
        });
}
