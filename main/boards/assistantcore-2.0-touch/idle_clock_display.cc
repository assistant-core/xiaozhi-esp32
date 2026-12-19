#include "idle_clock_display.h"

#include "application.h"
#include "assets/lang_config.h"
#include "board.h"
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
        snprintf(buffer, size, "%s, %02d/%02d/%04d", kWeekdays[tm.tm_wday], tm.tm_mday,
                 tm.tm_mon + 1, tm.tm_year + 1900);
    } else {
        strftime(buffer, size, "%a, %b %d, %Y", &tm);
    }
}

constexpr int kFlipHalfMs = 150;

using ClockDigit = IdleClockDisplay::ClockDigit;

// A plain box: no theme padding, border, background or scrolling.
lv_obj_t* CreateBox(lv_obj_t* parent) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    return box;
}

lv_obj_t* CreateRow(lv_obj_t* parent, int gap) {
    lv_obj_t* row = CreateBox(parent);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, gap, 0);
    return row;
}

void SetDigitText(ClockDigit* digit, int value) {
    char text[2] = {static_cast<char>('0' + value), '\0'};
    lv_label_set_text(digit->label, text);
    digit->shown = value;
}

void FlipScaleY(void* card, int32_t value) {
    lv_obj_set_style_transform_scale_y(static_cast<lv_obj_t*>(card), value, 0);
}

// The card has closed: swap the digit and open it again.
void FlipClosed(lv_anim_t* anim) {
    auto digit = static_cast<ClockDigit*>(lv_anim_get_user_data(anim));
    SetDigitText(digit, digit->pending);

    lv_anim_t open;
    lv_anim_init(&open);
    lv_anim_set_var(&open, digit->card);
    lv_anim_set_values(&open, 0, LV_SCALE_NONE);
    lv_anim_set_duration(&open, kFlipHalfMs);
    lv_anim_set_exec_cb(&open, FlipScaleY);
    lv_anim_set_path_cb(&open, lv_anim_path_ease_out);
    lv_anim_start(&open);
}

void FlipDigit(ClockDigit* digit, int value) {
    digit->pending = value;

    lv_anim_t close;
    lv_anim_init(&close);
    lv_anim_set_var(&close, digit->card);
    lv_anim_set_values(&close, LV_SCALE_NONE, 0);
    lv_anim_set_duration(&close, kFlipHalfMs);
    lv_anim_set_exec_cb(&close, FlipScaleY);
    lv_anim_set_path_cb(&close, lv_anim_path_ease_in);
    lv_anim_set_user_data(&close, digit);
    lv_anim_set_completed_cb(&close, FlipClosed);
    lv_anim_start(&close);
}

}  // namespace

void IdleClockDisplay::SetupUI() {
    AssistantCoreLcdDisplay::SetupUI();

    DisplayLockGuard lock(this);
    if (top_bar_ == nullptr || clock_box_ != nullptr) {
        return;
    }
    auto theme = static_cast<LvglTheme*>(current_theme_);
    auto icon_font = theme->icon_font()->font();

    const int card_w = width_ * 18 / 100;
    const int card_h = height_ * 36 / 100;
    const int gap = width_ * 2 / 100;
    const int dot = card_h / 9;
    // The largest built-in font is 48 px: scale the digits up to fill the card.
    const int digit_scale = card_h * 85 * LV_SCALE_NONE / (100 * lv_font_montserrat_48.line_height);

    // Covers the whole screen, so the emoji and the status bar are not seen
    // while the clock shows. Labels inherit the screen's text font and color,
    // which SetTheme updates.
    clock_box_ = CreateBox(lv_screen_active());
    lv_obj_set_size(clock_box_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(clock_box_, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(clock_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(clock_box_, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(clock_box_, LV_OBJ_FLAG_HIDDEN);

    // Battery on the left, network on the right. 80% wide to stay clear of
    // rounded screen corners.
    lv_obj_t* header = CreateBox(clock_box_);
    lv_obj_set_size(header, LV_PCT(80), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_t* battery = CreateRow(header, theme->spacing(2));
    clock_battery_icon_ = lv_label_create(battery);
    lv_obj_set_style_text_font(clock_battery_icon_, icon_font, 0);
    lv_label_set_text(clock_battery_icon_, "");
    clock_battery_label_ = lv_label_create(battery);
    lv_label_set_text(clock_battery_label_, "");
    clock_network_label_ = lv_label_create(header);
    lv_obj_set_style_text_font(clock_network_label_, icon_font, 0);
    lv_label_set_text(clock_network_label_, "");

    // HH:MM as four cards that flip when their digit changes.
    lv_obj_t* cards = CreateRow(clock_box_, gap);
    for (int i = 0; i < 4; i++) {
        if (i == 2) {
            lv_obj_t* colon = CreateBox(cards);
            lv_obj_set_size(colon, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(colon, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(colon, card_h / 5, 0);
            for (auto& colon_dot : clock_colon_dots_) {
                colon_dot = CreateBox(colon);
                lv_obj_set_size(colon_dot, dot, dot);
                lv_obj_set_style_radius(colon_dot, LV_RADIUS_CIRCLE, 0);
                lv_obj_set_style_bg_opa(colon_dot, LV_OPA_70, 0);
            }
        }
        auto& digit = clock_digits_[i];
        digit.card = CreateBox(cards);
        lv_obj_set_size(digit.card, card_w, card_h);
        lv_obj_set_style_bg_opa(digit.card, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(digit.card, width_ * 3 / 100, 0);
        lv_obj_set_style_clip_corner(digit.card, true, 0);
        lv_obj_set_style_transform_pivot_x(digit.card, card_w / 2, 0);
        lv_obj_set_style_transform_pivot_y(digit.card, card_h / 2, 0);
        digit.shade = CreateBox(digit.card);
        lv_obj_set_size(digit.shade, card_w, card_h / 2);
        lv_obj_set_style_bg_color(digit.shade, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(digit.shade, LV_OPA_20, 0);
        lv_obj_align(digit.shade, LV_ALIGN_BOTTOM_MID, 0, 0);
        digit.label = lv_label_create(digit.card);
        lv_obj_set_style_text_font(digit.label, &lv_font_montserrat_48, 0);
        lv_obj_set_style_transform_pivot_x(digit.label, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(digit.label, LV_PCT(50), 0);
        lv_obj_set_style_transform_scale(digit.label, digit_scale, 0);
        lv_label_set_text(digit.label, "0");
        lv_obj_center(digit.label);
        digit.fold = CreateBox(digit.card);
        lv_obj_set_size(digit.fold, card_w, 2);
        lv_obj_set_style_bg_opa(digit.fold, LV_OPA_COVER, 0);
        lv_obj_center(digit.fold);
    }

    clock_date_label_ = lv_label_create(clock_box_);
    ApplyClockTheme(current_theme_);

    // The low battery warning stays on top.
    lv_obj_move_foreground(low_battery_popup_);
}

void IdleClockDisplay::SetTheme(Theme* theme) {
    AssistantCoreLcdDisplay::SetTheme(theme);
    DisplayLockGuard lock(this);
    ApplyClockTheme(theme);
}

void IdleClockDisplay::ApplyClockTheme(Theme* theme) {
    if (clock_box_ == nullptr) {
        return;
    }
    auto lvgl_theme = static_cast<LvglTheme*>(theme);
    lv_obj_set_style_bg_color(clock_box_, lvgl_theme->background_color(), 0);
    for (auto& digit : clock_digits_) {
        lv_obj_set_style_bg_color(digit.card, lvgl_theme->chat_background_color(), 0);
        lv_obj_set_style_bg_color(digit.fold, lvgl_theme->background_color(), 0);
    }
    for (auto colon_dot : clock_colon_dots_) {
        lv_obj_set_style_bg_color(colon_dot, lvgl_theme->text_color(), 0);
    }
}

// Every device state change sets the status, so the clock hides as listening starts.
void IdleClockDisplay::SetStatus(const char* status) {
    AssistantCoreLcdDisplay::SetStatus(status);
    RefreshIdleClock();
}

// The clock would cover the notification, so it steps aside until the next
// tick after the notification has gone.
void IdleClockDisplay::ShowNotification(const char* notification, int duration_ms) {
    AssistantCoreLcdDisplay::ShowNotification(notification, duration_ms);
    RefreshIdleClock();
}

void IdleClockDisplay::UpdateStatusBar(bool update_all) {
    AssistantCoreLcdDisplay::UpdateStatusBar(update_all);
    RefreshClockHeader();
    RefreshIdleClock(update_all);
}

void IdleClockDisplay::SetChatMessage(const char* role, const char* content) {
    AssistantCoreLcdDisplay::SetChatMessage(role, content);
    RefreshIdleClock();
}

void IdleClockDisplay::RemoveChatMessage(const char* role, const char* content) {
    AssistantCoreLcdDisplay::RemoveChatMessage(role, content);
    RefreshIdleClock();
}

void IdleClockDisplay::ClearChatMessages() {
    AssistantCoreLcdDisplay::ClearChatMessages();
    RefreshIdleClock();
}

bool IdleClockDisplay::ChatAreaEmpty() {
#if CONFIG_USE_WECHAT_MESSAGE_STYLE
    return lv_obj_get_child_count(content_) == 0;
#else
    // The subtitle bar is hidden whenever it has no text.
    return bottom_bar_ == nullptr || lv_obj_has_flag(bottom_bar_, LV_OBJ_FLAG_HIDDEN);
#endif
}

// Mirrors the status bar's battery and network icons and adds the battery level.
void IdleClockDisplay::RefreshClockHeader() {
    int level = -1;
    bool charging = false;
    bool discharging = false;
    if (!Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
        level = -1;
    }

    DisplayLockGuard lock(this);
    if (clock_box_ == nullptr) {
        return;
    }
    if (battery_icon_ != clock_battery_shown_) {
        clock_battery_shown_ = battery_icon_;
        lv_label_set_text(clock_battery_icon_, battery_icon_ ? battery_icon_ : "");
    }
    if (network_icon_ != clock_network_shown_) {
        clock_network_shown_ = network_icon_;
        lv_label_set_text(clock_network_label_, network_icon_ ? network_icon_ : "");
    }
    if (level != clock_battery_level_) {
        clock_battery_level_ = level;
        if (level < 0) {
            lv_label_set_text(clock_battery_label_, "");
        } else {
            lv_label_set_text_fmt(clock_battery_label_, "%d%%", level);
        }
    }
}

// The clock shows while the device idles with an empty chat area, a set time
// and no notification on the status bar.
void IdleClockDisplay::RefreshIdleClock(bool force) {
    const bool idle = Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    DisplayLockGuard lock(this);
    if (clock_box_ == nullptr) {
        return;
    }
    const bool visible = idle && tm_now.tm_year >= kFirstValidYear - 1900 &&
                         ChatAreaEmpty() &&
                         lv_obj_has_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
    const bool was_visible = clock_visible_;
    if (visible != clock_visible_) {
        clock_visible_ = visible;
        force = true;
        if (visible) {
            lv_obj_remove_flag(clock_box_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(clock_box_, LV_OBJ_FLAG_HIDDEN);
            if (clock_paused_gif_ && gif_controller_ && !gif_controller_->IsPlaying()) {
                gif_controller_->Resume();
            }
            clock_paused_gif_ = false;
        }
    }
    if (!visible) {
        return;
    }
    // An animated emoji under the clock would redraw the screen for nothing.
    if (gif_controller_ && gif_controller_->IsPlaying()) {
        gif_controller_->Pause();
        clock_paused_gif_ = true;
    }

    const int minute = tm_now.tm_hour * 60 + tm_now.tm_min;
    if (!force && minute == clock_minute_) {
        return;
    }
    clock_minute_ = minute;
    const int values[4] = {tm_now.tm_hour / 10, tm_now.tm_hour % 10, tm_now.tm_min / 10,
                           tm_now.tm_min % 10};
    for (int i = 0; i < 4; i++) {
        auto& digit = clock_digits_[i];
        if (values[i] == digit.shown || values[i] == digit.pending) {
            continue;
        }
        if (was_visible && digit.shown >= 0) {
            FlipDigit(&digit, values[i]);
        } else {
            digit.pending = values[i];
            SetDigitText(&digit, values[i]);
        }
    }
    char text[48];
    FormatDate(tm_now, text, sizeof(text));
    lv_label_set_text(clock_date_label_, text);
}
