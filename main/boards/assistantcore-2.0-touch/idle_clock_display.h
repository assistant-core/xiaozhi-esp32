#ifndef IDLE_CLOCK_DISPLAY_H
#define IDLE_CLOCK_DISPLAY_H

#include "assistantcore_lcd_display.h"

#include <atomic>

// SPI LCD UI of the 2.0" Touch board. It keeps the stock screen (the face in
// the middle with subtitles, or the WeChat-style chat) and covers it with an
// idle clock (battery, network, flip-card time, date and the weather from
// WeatherService) while the device idles with no chat text showing.
class IdleClockDisplay : public AssistantCoreLcdDisplay {
public:
    using AssistantCoreLcdDisplay::AssistantCoreLcdDisplay;
    using AssistantCoreLcdDisplay::ShowNotification;

    void SetupUI() override;
    void SetTheme(Theme* theme) override;
    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void UpdateStatusBar(bool update_all = false) override;
    void SetChatMessage(const char* role, const char* content) override;
    void RemoveChatMessage(const char* role, const char* content) override;
    void ClearChatMessages() override;

    // Shows the latest WeatherService reading, or hides the weather when there
    // is none. Any task.
    void RefreshWeather();

    bool ClockVisible() const { return clock_visible_; }

    // One card of the flip clock. Public so the animation callbacks can use it.
    struct ClockDigit {
        lv_obj_t* card = nullptr;
        lv_obj_t* label = nullptr;
        int shown = -1;
        int pending = -1;
    };

private:
    lv_obj_t* clock_box_ = nullptr;
    lv_obj_t* clock_battery_icon_ = nullptr;
    lv_obj_t* clock_battery_label_ = nullptr;
    lv_obj_t* clock_network_label_ = nullptr;
    lv_obj_t* clock_date_label_ = nullptr;
    lv_obj_t* clock_place_label_ = nullptr;
    lv_obj_t* clock_weather_row_ = nullptr;
    lv_obj_t* clock_weather_icon_ = nullptr;
    lv_obj_t* clock_temp_label_ = nullptr;
    lv_obj_t* clock_range_label_ = nullptr;
    ClockDigit clock_digits_[4];
    lv_obj_t* clock_colon_dots_[2] = {};
    const char* clock_battery_shown_ = nullptr;
    const char* clock_network_shown_ = nullptr;
    int clock_battery_level_ = -1;
    bool clock_battery_charging_ = false;
    bool clock_night_ = false;  // 22:00 to 06:00: the warm night colors
    std::atomic<bool> clock_visible_{false};
    bool clock_paused_gif_ = false;
    int clock_minute_ = -1;

    void ApplyClockTheme(Theme* theme);
    bool ChatAreaEmpty();
    void RefreshIdleClock(bool force = false);
    void RefreshClockHeader();
};

#endif  // IDLE_CLOCK_DISPLAY_H
