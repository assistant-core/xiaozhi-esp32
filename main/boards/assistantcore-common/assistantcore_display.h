#ifndef ASSISTANTCORE_DISPLAY_H
#define ASSISTANTCORE_DISPLAY_H

#include "lcd_display.h"

// SPI LCD UI shared by the AssistantCore boards. It keeps the stock WeChat-style
// chat and adds an idle clock (time and date) while the chat area is empty.
class AssistantCoreDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetupUI() override;
    void SetStatus(const char* status) override;
    void UpdateStatusBar(bool update_all = false) override;
    void SetChatMessage(const char* role, const char* content) override;
    void RemoveChatMessage(const char* role, const char* content) override;
    void ClearChatMessages() override;

private:
    lv_obj_t* clock_box_ = nullptr;
    lv_obj_t* clock_time_label_ = nullptr;
    lv_obj_t* clock_date_label_ = nullptr;
    bool clock_visible_ = false;
    int clock_minute_ = -1;

    void RefreshIdleClock(bool force = false);
};

#endif  // ASSISTANTCORE_DISPLAY_H
