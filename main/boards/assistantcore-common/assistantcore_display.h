#ifndef ASSISTANTCORE_DISPLAY_H
#define ASSISTANTCORE_DISPLAY_H

#include "lcd_display.h"

// SPI LCD UI shared by the AssistantCore boards. It keeps the stock WeChat-style
// chat and covers it with an idle clock (battery, network, flip-card time and
// date) while the device idles with an empty chat area.
class AssistantCoreDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;
    using SpiLcdDisplay::ShowNotification;

    void SetupUI() override;
    void SetTheme(Theme* theme) override;
    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void UpdateStatusBar(bool update_all = false) override;
    void SetChatMessage(const char* role, const char* content) override;
    void RemoveChatMessage(const char* role, const char* content) override;
    void ClearChatMessages() override;

    // One card of the flip clock. Public so the animation callbacks can use it.
    struct ClockDigit {
        lv_obj_t* card = nullptr;
        lv_obj_t* label = nullptr;
        lv_obj_t* fold = nullptr;  // the line across the middle of the card
        lv_obj_t* shade = nullptr; // darkens the lower flap
        int shown = -1;
        int pending = -1;
    };

private:
    lv_obj_t* clock_box_ = nullptr;
    lv_obj_t* clock_battery_icon_ = nullptr;
    lv_obj_t* clock_battery_label_ = nullptr;
    lv_obj_t* clock_network_label_ = nullptr;
    lv_obj_t* clock_date_label_ = nullptr;
    ClockDigit clock_digits_[4];
    lv_obj_t* clock_colon_dots_[2] = {};
    const char* clock_battery_shown_ = nullptr;
    const char* clock_network_shown_ = nullptr;
    int clock_battery_level_ = -1;
    bool clock_visible_ = false;
    bool clock_paused_gif_ = false;
    int clock_minute_ = -1;

    void ApplyClockTheme(Theme* theme);
    void RefreshIdleClock(bool force = false);
    void RefreshClockHeader();
};

#endif  // ASSISTANTCORE_DISPLAY_H
