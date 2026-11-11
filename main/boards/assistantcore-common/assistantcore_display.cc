#include "assistantcore_display.h"

#include "application.h"
#include "assets/lang_config.h"
#include "lvgl_theme.h"

#include <cstdio>
#include <ctime>
#include <string_view>

namespace {

// Until the OTA check returns the server time, the clock reads 1970.
constexpr int kFirstValidYear = 2025;

void FormatDate(const struct tm& tm, char* buffer, size_t size) {
    if constexpr (std::string_view(Lang::CODE).starts_with("vi")) {
        static constexpr const char* kWeekdays[] = {"Chủ Nhật", "Thứ Hai", "Thứ Ba", "Thứ Tư",
                                                    "Thứ Năm",  "Thứ Sáu", "Thứ Bảy"};
        snprintf(buffer, size, "%s, %02d/%02d", kWeekdays[tm.tm_wday], tm.tm_mday, tm.tm_mon + 1);
    } else {
        strftime(buffer, size, "%a, %b %d", &tm);
    }
}

}  // namespace

void AssistantCoreDisplay::SetupUI() {
    SpiLcdDisplay::SetupUI();

    DisplayLockGuard lock(this);
    if (content_ == nullptr || clock_box_ != nullptr) {
        return;
    }
    auto theme = static_cast<LvglTheme*>(current_theme_);

    // A plain box with no theme padding, border or background. Labels inherit the
    // screen's text font and color, which SetTheme updates.
    clock_box_ = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(clock_box_);
    lv_obj_remove_flag(clock_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(clock_box_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(clock_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(clock_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_align(clock_box_, LV_ALIGN_BOTTOM_MID, 0, -theme->spacing(8));
    lv_obj_add_flag(clock_box_, LV_OBJ_FLAG_HIDDEN);

    clock_time_label_ = lv_label_create(clock_box_);
    lv_obj_set_style_text_font(clock_time_label_, &lv_font_montserrat_48, 0);
    clock_date_label_ = lv_label_create(clock_box_);

    // The low battery warning stays on top.
    lv_obj_move_foreground(low_battery_popup_);
}

// Every device state change sets the status, so the clock hides as listening starts.
void AssistantCoreDisplay::SetStatus(const char* status) {
    SpiLcdDisplay::SetStatus(status);
    RefreshIdleClock();
}

void AssistantCoreDisplay::UpdateStatusBar(bool update_all) {
    SpiLcdDisplay::UpdateStatusBar(update_all);
    RefreshIdleClock(update_all);
}

void AssistantCoreDisplay::SetChatMessage(const char* role, const char* content) {
    SpiLcdDisplay::SetChatMessage(role, content);
    RefreshIdleClock();
}

void AssistantCoreDisplay::RemoveChatMessage(const char* role, const char* content) {
    SpiLcdDisplay::RemoveChatMessage(role, content);
    RefreshIdleClock();
}

void AssistantCoreDisplay::ClearChatMessages() {
    SpiLcdDisplay::ClearChatMessages();
    RefreshIdleClock();
}

// The clock shows while the device idles with an empty chat area and a set time.
void AssistantCoreDisplay::RefreshIdleClock(bool force) {
    const bool idle = Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    DisplayLockGuard lock(this);
    if (clock_box_ == nullptr) {
        return;
    }
    const bool visible =
        idle && tm_now.tm_year >= kFirstValidYear - 1900 && lv_obj_get_child_count(content_) == 0;
    if (visible != clock_visible_) {
        clock_visible_ = visible;
        force = true;
        if (visible) {
            lv_obj_remove_flag(clock_box_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(clock_box_, LV_OBJ_FLAG_HIDDEN);
        }
        // The big clock replaces the HH:MM the status bar shows while idle.
        lv_obj_set_style_opa(status_label_, visible ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    }
    if (!visible) {
        return;
    }

    const int minute = tm_now.tm_hour * 60 + tm_now.tm_min;
    if (!force && minute == clock_minute_) {
        return;
    }
    clock_minute_ = minute;
    char text[48];
    strftime(text, sizeof(text), "%H:%M", &tm_now);
    lv_label_set_text(clock_time_label_, text);
    FormatDate(tm_now, text, sizeof(text));
    lv_label_set_text(clock_date_label_, text);
}
