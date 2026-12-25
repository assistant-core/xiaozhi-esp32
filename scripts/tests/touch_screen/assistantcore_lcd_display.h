#pragma once
#include "esp_timer.h"
#include "lvgl_theme.h"

#include <string>
#include <vector>

struct Gif {
    bool IsPlaying() { return false; }
    void Pause() {}
    void Resume() {}
};

struct AssistantCoreLcdDisplay {
    virtual ~AssistantCoreLcdDisplay() = default;

    Theme* current_theme_ = nullptr;
    int width_ = 296;
    int height_ = 240;
    Gif* gif_controller_ = nullptr;
    lv_obj_t* top_bar_ = nullptr;
    lv_obj_t* bottom_bar_ = nullptr;
    lv_obj_t* notification_label_ = nullptr;
    lv_obj_t* low_battery_popup_ = nullptr;
    lv_obj_t* content_ = nullptr;
    const char* battery_icon_ = "";
    const char* network_icon_ = "";

    virtual void SetupUI() {
        for (auto part : {&top_bar_, &bottom_bar_, &notification_label_, &low_battery_popup_}) {
            *part = lv_label_create(lv_screen_active());
            lv_obj_add_flag(*part, LV_OBJ_FLAG_HIDDEN);
        }
        SetTheme(current_theme_);
    }
    virtual void SetTheme(Theme* theme) {
        current_theme_ = theme;
        lv_obj_set_style_text_font(lv_screen_active(),
                                   static_cast<LvglTheme*>(theme)->text_font()->font(), 0);
    }
    virtual void SetStatus(const char*) {}
    std::string notified_;
    virtual void ShowNotification(const char* text, int = 3000) { notified_ = text; }
    virtual void UpdateStatusBar(bool = false) {}
    virtual void SetChatMessage(const char*, const char*) {}
    virtual void RemoveChatMessage(const char*, const char*) {}
    virtual void ClearChatMessages() {}
    virtual void SetPowerSaveMode(bool) {}
};

struct DisplayLockGuard {
    explicit DisplayLockGuard(void*) {}
    ~DisplayLockGuard() {}
};
