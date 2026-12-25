#include "idle_clock_display.h"

#include "alarm_service.h"
#include "application.h"
#include "assets/lang_config.h"
#include "board.h"
#include "clock_style.h"
#include "lvgl_theme.h"
#include "media_player.h"
#include "weather_service.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>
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

constexpr const char* kScanForWifi =
    std::string_view(Lang::CODE).starts_with("vi") ? "Quét để cài Wi-Fi" : "Scan to set up Wi-Fi";
constexpr const char* kScanForSetupPage =
    std::string_view(Lang::CODE).starts_with("vi") ? "Quét tiếp mã này\nhay mở Cài đặt Wi-Fi"
                                                   : "Now scan this code\nor open Wi-Fi settings";

constexpr int kFlipHalfMs = 150;

using ClockDigit = IdleClockDisplay::ClockDigit;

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

    // Smaller than the clock alone needs, to leave room for the weather
    // under the date.
    const int card_w = width_ * 18 / 100;
    const int card_h = height_ * 35 / 100;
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

    // Battery on the left, the next timer or alarm, network on the right. 80% wide to stay clear of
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
    clock_alarm_label_ = lv_label_create(header);
    lv_obj_set_style_text_font(clock_alarm_label_, &lv_font_montserrat_14, 0);
    lv_label_set_text(clock_alarm_label_, "");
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
                lv_obj_set_style_bg_opa(colon_dot, LV_OPA_COVER, 0);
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
        digit.label = lv_label_create(digit.card);
        lv_obj_set_style_text_font(digit.label, &lv_font_montserrat_48, 0);
        lv_obj_set_style_transform_pivot_x(digit.label, LV_PCT(50), 0);
        lv_obj_set_style_transform_pivot_y(digit.label, LV_PCT(50), 0);
        lv_obj_set_style_transform_scale(digit.label, digit_scale, 0);
        lv_label_set_text(digit.label, "0");
        lv_obj_center(digit.label);
    }

    clock_date_label_ = lv_label_create(clock_box_);

    // The weather: the icon, the temperature now and today's high and low. It
    // hides until WeatherService has a reading. The weather page has the place.
    clock_weather_row_ = CreateRow(clock_box_, theme->spacing(4));
    clock_weather_icon_ = lv_image_create(clock_weather_row_);
    lv_obj_set_size(clock_weather_icon_, WEATHER_ICON_SIZE, WEATHER_ICON_SIZE);
    clock_temp_label_ = lv_label_create(clock_weather_row_);
    lv_obj_set_style_text_font(clock_temp_label_, &lv_font_montserrat_24, 0);
    lv_label_set_text(clock_temp_label_, "");
    clock_range_label_ = lv_label_create(clock_weather_row_);
    lv_obj_set_style_text_font(clock_range_label_, &lv_font_montserrat_14, 0);
    lv_label_set_text(clock_range_label_, "");
    lv_obj_add_flag(clock_weather_row_, LV_OBJ_FLAG_HIDDEN);

    SetupMediaUI();
    SetupPages();
    qr_.Create(lv_screen_active(), width_, height_);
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
    const ClockPalette& palette = PaletteFor(theme, clock_night_);
    lv_obj_set_style_bg_color(clock_box_, lv_color_hex(palette.background), 0);
    for (int i = 0; i < 4; i++) {
        lv_obj_set_style_bg_color(clock_digits_[i].card,
                                  lv_color_hex(i < 2 ? palette.hour_card : palette.minute_card), 0);
        lv_obj_set_style_text_color(clock_digits_[i].label, lv_color_hex(palette.digit), 0);
    }
    for (auto colon_dot : clock_colon_dots_) {
        lv_obj_set_style_bg_color(colon_dot, lv_color_hex(palette.colon), 0);
    }
    lv_obj_set_style_text_color(clock_battery_label_, lv_color_hex(palette.muted), 0);
    lv_obj_set_style_text_color(clock_network_label_, lv_color_hex(palette.muted), 0);
    lv_obj_set_style_text_color(clock_alarm_label_, lv_color_hex(palette.colon), 0);
    lv_obj_set_style_text_color(clock_date_label_, lv_color_hex(palette.muted), 0);
    lv_obj_set_style_text_color(clock_range_label_, lv_color_hex(palette.muted), 0);
    lv_obj_set_style_image_recolor(clock_weather_icon_, lv_color_hex(palette.digit), 0);
    lv_obj_set_style_image_recolor_opa(clock_weather_icon_, palette.icon_tint, 0);
    clock_battery_level_ = -2;  // recolor the battery on the next refresh

    // The player screen: the same background, the bars from the hour card's
    // color to the minute card's.
    lv_obj_set_style_bg_color(media_box_, lv_color_hex(palette.background), 0);
    lv_obj_set_style_text_color(media_icon_, lv_color_hex(palette.colon), 0);
    lv_obj_set_style_text_color(media_time_, lv_color_hex(palette.muted), 0);
    lv_obj_set_style_text_color(media_title_, lv_color_hex(palette.text), 0);
    lv_obj_set_style_text_color(media_lyric_, lv_color_hex(palette.text), 0);
    lv_obj_set_style_text_color(media_next_lyric_, lv_color_hex(palette.muted), 0);
    for (int i = 0; i < kMediaBars; i++) {
        lv_color_t color =
            lv_color_mix(lv_color_hex(palette.minute_card), lv_color_hex(palette.hour_card),
                         static_cast<uint8_t>(255 * i / (kMediaBars - 1)));
        if (clock_night_) {
            color = lv_color_hex(palette.digit);
        }
        lv_obj_set_style_bg_color(media_bars_[i], color, 0);
    }

    for (auto page : pages_) {
        page->SetPalette(palette);
    }
    qr_.SetPalette(palette);
    lv_obj_set_style_text_color(scroll_hint_, lv_color_hex(palette.muted), 0);
    dot_colors_ = {lv_color_hex(palette.colon),
                   lv_color_mix(lv_color_hex(palette.muted), lv_color_hex(palette.background),
                                LV_OPA_40)};
    dots_page_ = kNoPage;
    ShowDots(!lv_obj_has_flag(dots_box_, LV_OBJ_FLAG_HIDDEN));
    if (shown_page_ != nullptr) {
        shown_page_->Refresh();
    }
}

// Every device state change sets the status, so the clock hides as listening starts.
void IdleClockDisplay::SetStatus(const char* status) {
    AssistantCoreLcdDisplay::SetStatus(status);
    RefreshLinkQr();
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
    RefreshLinkQr();
    RefreshClockHeader();
    RefreshIdleClock(update_all);
}

void IdleClockDisplay::SetChatMessage(const char* role, const char* content) {
    AssistantCoreLcdDisplay::SetChatMessage(role, content);
    // An alarm, an error or a task result must be seen. Subtitles are not
    // "system": the reply that comes with a QR code leaves it on the screen.
    if (std::string_view(role) == "system" && content != nullptr && content[0] != '\0') {
        DisplayLockGuard lock(this);
        CloseLinkQr();
    }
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

// A bell with the time left on a timer, or when an alarm of the next 24 hours
// rings. Empty for none.
static std::string NextAlarmText() {
    const auto next = AlarmService::GetInstance().GetNext();
    if (!next) {
        return "";
    }
    const int64_t left_us = next->due_us - esp_timer_get_time();
    const int left = static_cast<int>((left_us + 999999) / 1000000);
    if (left_us < 0 || left > 24 * 3600) {
        return "";
    }
    if (next->timer) {
        return LV_SYMBOL_BELL " " + FormatTimeLeft(left);
    }
    char text[16];
    snprintf(text, sizeof(text), LV_SYMBOL_BELL " %02d:%02d", next->hour, next->minute);
    return text;
}

// Mirrors the status bar's battery and network icons and adds the battery level.
void IdleClockDisplay::RefreshClockHeader() {
    int level = -1;
    bool charging = false;
    bool discharging = false;
    if (!Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
        level = -1;
    }
    const auto alarm = NextAlarmText();

    DisplayLockGuard lock(this);
    if (clock_box_ == nullptr) {
        return;
    }
    if (alarm != clock_alarm_shown_) {
        clock_alarm_shown_ = alarm;
        lv_label_set_text(clock_alarm_label_, alarm.c_str());
    }
    if (battery_icon_ != clock_battery_shown_) {
        clock_battery_shown_ = battery_icon_;
        lv_label_set_text(clock_battery_icon_, battery_icon_ ? battery_icon_ : "");
    }
    if (network_icon_ != clock_network_shown_) {
        clock_network_shown_ = network_icon_;
        lv_label_set_text(clock_network_label_, network_icon_ ? network_icon_ : "");
    }
    if (level != clock_battery_level_ || charging != clock_battery_charging_) {
        clock_battery_level_ = level;
        clock_battery_charging_ = charging;
        if (level < 0) {
            lv_label_set_text(clock_battery_label_, "");
        } else {
            lv_label_set_text_fmt(clock_battery_label_, "%d%%", level);
        }
        // Green when charging or above 40%, peach down to 20%, red below.
        const ClockPalette& palette = PaletteFor(current_theme_, clock_night_);
        lv_color_t color = lv_color_hex(palette.muted);
        if (level >= 0) {
            color = lv_color_hex(charging || level > 40 ? palette.mild
                                 : level > 20           ? palette.warm
                                                        : palette.hot);
        }
        lv_obj_set_style_text_color(clock_battery_icon_, color, 0);
    }
}

void IdleClockDisplay::RefreshWeather() {
    WeatherReading reading;
    const bool have = WeatherService::GetInstance().GetReading(&reading);

    DisplayLockGuard lock(this);
    if (clock_box_ == nullptr) {
        return;
    }
    if (shown_page_ == &weather_page_) {
        weather_page_.Refresh();
    }
    if (!have) {
        lv_obj_add_flag(clock_weather_row_, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_image_set_src(clock_weather_icon_,
                     &weather_icons[WeatherService::IconFor(reading.wmo_code, reading.is_day)]);
    lv_label_set_text_fmt(clock_temp_label_, "%d\xC2\xB0" "C", reading.temp_c);
    lv_obj_set_style_text_color(clock_temp_label_, TemperatureColor(PaletteFor(current_theme_, clock_night_), reading.temp_c), 0);
    if (reading.has_range) {
        lv_label_set_text_fmt(clock_range_label_, LV_SYMBOL_UP " %d\xC2\xB0  " LV_SYMBOL_DOWN " %d\xC2\xB0",
                              reading.high_c, reading.low_c);
        lv_obj_remove_flag(clock_range_label_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(clock_range_label_, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_remove_flag(clock_weather_row_, LV_OBJ_FLAG_HIDDEN);
}

// The clock, or the page the user swiped to, shows while the device idles with
// an empty chat area, a set time and no notification on the status bar.
void IdleClockDisplay::RefreshIdleClock(bool force) {
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    DisplayLockGuard lock(this);
    if (clock_box_ == nullptr) {
        return;
    }
    // Read under the lock: the player's tasks refresh the clock too, and a
    // state read before a wait could put the clock over a conversation.
    const bool idle = Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
    const bool free = idle && ChatAreaEmpty();
    const bool visible = free && esp_timer_get_time() >= clock_held_until_us_.load() &&
                         tm_now.tm_year >= kFirstValidYear - 1900 &&
                         lv_obj_has_flag(notification_label_, LV_OBJ_FLAG_HIDDEN);
    // A conversation or an alarm ends at the clock. A notification, such as the
    // volume, comes back to the page.
    if (!free || esp_timer_get_time() >= page_until_us_.load()) {
        GoToPage(kHomePage);
    }
    // While music plays, the player screen takes the clock's place.
    const bool media = visible && page_ == kHomePage && MediaPlayer::GetInstance().IsActive();
    const bool was_visible = clock_visible_;
    if (visible != clock_visible_) {
        clock_visible_ = visible;
        force = true;
        if (visible) {
            WeatherService::GetInstance().Kick();  // fetches only if one is due
        } else {
            if (clock_paused_gif_ && gif_controller_ && !gif_controller_->IsPlaying()) {
                gif_controller_->Resume();
            }
            clock_paused_gif_ = false;
        }
    }
    SetHidden(clock_box_, !visible || media || page_ != kHomePage);
    ShowMedia(media);
    ClockPage* page = visible ? PageAt(page_) : nullptr;
    if (page != shown_page_) {
        if (shown_page_ != nullptr) {
            SetHidden(shown_page_->box(), true);
        }
        if (page != nullptr) {
            SetHidden(page->box(), false);
        }
        shown_page_ = page;
        force = true;
    }
    // The player fills its screen to the bottom.
    ShowDots(visible && !media);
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
        if (shown_page_ == &alarm_page_) {
            alarm_page_.Refresh();  // counts down every second
        }
        return;
    }
    if (IsNight(tm_now) != clock_night_) {
        clock_night_ = !clock_night_;
        ApplyClockTheme(current_theme_);
        // Recolors the battery at the next header refresh, within a second. Not
        // here: the player's tasks get here too, and the battery is read on the
        // main task only.
        clock_battery_level_ = -2;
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
    // Once a minute: a reading that has grown too old hides here.
    RefreshWeather();
    if (shown_page_ != nullptr && shown_page_ != &weather_page_) {
        shown_page_->Refresh();
    }
}

void IdleClockDisplay::SetupPages() {
    auto theme = static_cast<LvglTheme*>(current_theme_);
    for (auto page : pages_) {
        page->Create(lv_screen_active(), theme, width_, height_);
    }
    // One dot per page, over whichever page shows.
    dots_box_ = CreateRow(lv_screen_active(), 6);
    for (auto& dot : dots_) {
        dot = CreateBox(dots_box_);
        lv_obj_set_size(dot, kDotSize, kDotSize);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    }
    lv_obj_align(dots_box_, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_add_flag(dots_box_, LV_OBJ_FLAG_HIDDEN);
    scroll_hint_ = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(scroll_hint_, &lv_font_montserrat_14, 0);
    lv_label_set_text(scroll_hint_, "");
    lv_obj_add_flag(scroll_hint_, LV_OBJ_FLAG_HIDDEN);
}

ClockPage* IdleClockDisplay::PageAt(int index) {
    switch (index) {
    case -1:
        return &alarm_page_;
    case 1:
        return &weather_page_;
    case kCalendarPage:
        return days_off_open_ ? static_cast<ClockPage*>(&days_off_page_) : &calendar_page_;
    case kMonthPage:
        return &month_page_;
    default:
        return nullptr;  // the clock, or the player
    }
}

// Display lock held. A page is left as it opens: today, this month.
void IdleClockDisplay::GoToPage(int index) {
    if (index != page_) {
        page_ = index;
        days_off_open_ = false;
        month_page_.ShowThisMonth();
    }
}

// Display lock held.
void IdleClockDisplay::ShowDots(bool show) {
    SetHidden(dots_box_, !show);
    const char* hint = page_ == kMonthPage        ? LV_SYMBOL_UP " " LV_SYMBOL_DOWN
                       : page_ != kCalendarPage   ? ""
                       : days_off_open_           ? LV_SYMBOL_UP
                                                  : LV_SYMBOL_DOWN;
    SetHidden(scroll_hint_, !show || hint[0] == '\0');
    if (std::string_view(lv_label_get_text(scroll_hint_)) != hint) {
        lv_label_set_text(scroll_hint_, hint);
        // One up: past the bottom edge it would give the screen a scrollbar.
        lv_obj_align_to(scroll_hint_, dots_box_, LV_ALIGN_OUT_RIGHT_MID, 10, -1);
    }
    if (!show || dots_page_ == page_) {
        return;
    }
    dots_page_ = page_;
    for (int i = 0; i < kPageCount; i++) {
        lv_obj_set_style_bg_color(dots_[i], dot_colors_[i == page_ - kFirstPage ? 0 : 1], 0);
    }
}

void IdleClockDisplay::KeepPage() { page_until_us_.store(esp_timer_get_time() + kPageTimeoutUs); }

// Display lock held. False, with no code up, if it does not fit.
bool IdleClockDisplay::ShowQr(QrCode kind, const std::string& data, const std::string& title,
                              const std::string& small_print) {
    qr_code_ = qr_.Show(data, title, small_print) ? kind : QrCode::kNone;
    return qr_code_ == kind;
}

// Display lock held. True if that code was up.
bool IdleClockDisplay::CloseQr(QrCode kind) {
    if (qr_code_ != kind) {
        return false;
    }
    qr_code_ = QrCode::kNone;
    qr_.Hide();
    return true;
}

bool IdleClockDisplay::ShowLinkQr(const std::string& url, const std::string& title,
                                  const std::string& site) {
    DisplayLockGuard lock(this);
    // Setup has its own code on the screen, and the link would not open anyway.
    if (clock_box_ == nullptr || qr_code_ == QrCode::kSetupJoin ||
        qr_code_ == QrCode::kSetupPage) {
        return false;
    }
    link_qr_was_idle_ = false;
    link_qr_until_us_ = esp_timer_get_time() + kLinkQrUs;
    return ShowQr(QrCode::kLink, url, title, site);
}

// The code stays through the conversation that asked for it and on the idle
// screen after it. What starts next closes it.
void IdleClockDisplay::RefreshLinkQr() {
    DisplayLockGuard lock(this);
    if (qr_code_ != QrCode::kLink) {
        return;
    }
    const auto state = Application::GetInstance().GetDeviceState();
    // Speech alone starts nothing new: with push to talk the device is idle
    // between a tool call and the answer about it.
    const bool new_conversation =
        link_qr_was_idle_ && (state == kDeviceStateConnecting || state == kDeviceStateListening);
    if (esp_timer_get_time() >= link_qr_until_us_ || new_conversation) {
        CloseLinkQr();
    } else if (state == kDeviceStateIdle) {
        link_qr_was_idle_ = true;
    }
}

void IdleClockDisplay::ShowSetupQr(const SetupHotspot& hotspot, bool phone_joined) {
    DisplayLockGuard lock(this);
    const auto kind = phone_joined ? QrCode::kSetupPage : QrCode::kSetupJoin;
    if (clock_box_ == nullptr || qr_code_ == kind) {
        return;
    }
    // On both screens: a second phone may want to join.
    const std::string password = "Password: " + hotspot.password;
    if (phone_joined) {
        ShowQr(kind, hotspot.url + "/?lang=" + Lang::CODE, kScanForSetupPage,
               hotspot.url + "\n" + password);
    } else {
        ShowQr(kind, "WIFI:T:WPA;S:" + hotspot.name + ";P:" + hotspot.password + ";;", kScanForWifi,
               hotspot.name + "\n" + password);
    }
}

void IdleClockDisplay::HideSetupQr() {
    DisplayLockGuard lock(this);
    CloseQr(QrCode::kSetupJoin);
    CloseQr(QrCode::kSetupPage);
}

void IdleClockDisplay::Swipe(int step) {
    DisplayLockGuard lock(this);
    if (CloseLinkQr()) {
        return;
    }
    auto& app = Application::GetInstance();
    // A message left on the idle screen covers the pages: the swipe takes it
    // away. Not while the clock is held back for the reply to a question.
    if (app.GetDeviceState() == kDeviceStateIdle && !ChatAreaEmpty() &&
        esp_timer_get_time() >= clock_held_until_us_.load()) {
        app.DismissAlert();
        return;
    }
    // Pages turn only on a screen that shows them: not over a conversation.
    if (!clock_visible_) {
        return;
    }
    KeepPage();
    GoToPage(std::clamp(page_ + step, kFirstPage, kLastPage));
    RefreshIdleClock();
}

void IdleClockDisplay::Scroll(int step) {
    DisplayLockGuard lock(this);
    if (CloseLinkQr() || !clock_visible_) {
        return;
    }
    KeepPage();
    if (page_ == kCalendarPage) {
        days_off_open_ = step > 0;
    } else if (page_ == kMonthPage) {
        month_page_.Turn(step);
        month_page_.Refresh();
    }
    RefreshIdleClock();
}

// The player screen: what plays, how long, a spectrum, and the lyrics when
// the track has them. A 15 fps LVGL timer draws it while it shows and the
// screen is on.
void IdleClockDisplay::SetupMediaUI() {
    media_box_ = CreateBox(lv_screen_active());
    lv_obj_set_size(media_box_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(media_box_, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(media_box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(media_box_, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(media_box_, LV_OBJ_FLAG_HIDDEN);

    // A symbol for music, radio or buffering, and the time played.
    lv_obj_t* header = CreateBox(media_box_);
    lv_obj_set_size(header, LV_PCT(80), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    media_icon_ = lv_label_create(header);
    lv_obj_set_style_text_font(media_icon_, &lv_font_montserrat_14, 0);
    lv_label_set_text(media_icon_, "");
    media_time_ = lv_label_create(header);
    lv_obj_set_style_text_font(media_time_, &lv_font_montserrat_14, 0);
    lv_label_set_text(media_time_, "");

    media_title_ = lv_label_create(media_box_);
    lv_obj_set_width(media_title_, LV_PCT(85));
    lv_obj_set_style_text_align(media_title_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(media_title_, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_label_set_text(media_title_, "");

    // The bars stand on the bottom of their row and grow up.
    const int row_w = width_ * 84 / 100;
    const int gap = 4;
    media_bar_max_ = height_ * 32 / 100;
    lv_obj_t* bars = CreateBox(media_box_);
    lv_obj_set_size(bars, row_w, media_bar_max_);
    lv_obj_set_flex_flow(bars, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bars, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(bars, gap, 0);
    const int bar_w = (row_w - gap * (kMediaBars - 1)) / kMediaBars;
    for (auto& bar : media_bars_) {
        bar = CreateBox(bars);
        lv_obj_set_size(bar, bar_w, 3);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(bar, 2, 0);
    }

    media_lyric_ = lv_label_create(media_box_);
    lv_obj_set_width(media_lyric_, LV_PCT(90));
    lv_obj_set_style_text_align(media_lyric_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(media_lyric_, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(media_lyric_, "");
    lv_obj_add_flag(media_lyric_, LV_OBJ_FLAG_HIDDEN);

    media_next_lyric_ = lv_label_create(media_box_);
    lv_obj_set_width(media_next_lyric_, LV_PCT(90));
    lv_obj_set_style_text_align(media_next_lyric_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(media_next_lyric_, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(media_next_lyric_, "");
    lv_obj_add_flag(media_next_lyric_, LV_OBJ_FLAG_HIDDEN);

    media_timer_ = lv_timer_create(
        [](lv_timer_t* timer) {
            static_cast<IdleClockDisplay*>(lv_timer_get_user_data(timer))->UpdateMedia();
        },
        66, this);
    lv_timer_pause(media_timer_);
}

void IdleClockDisplay::RefreshMedia() { RefreshIdleClock(true); }

void IdleClockDisplay::SetPowerSaveMode(bool on) {
    DisplayLockGuard lock(this);
    if (on) {
        CloseLinkQr();
    }
    if (on && page_ != kHomePage) {
        page_until_us_.store(0);  // wakes to the clock
        RefreshIdleClock();
    }
    AssistantCoreLcdDisplay::SetPowerSaveMode(on);
    screen_asleep_ = on;
    UpdateMediaTimer();
}

// Display lock held.
void IdleClockDisplay::ShowMedia(bool show) {
    if (media_box_ == nullptr || show == media_shown_) {
        return;
    }
    media_shown_ = show;
    if (show) {
        media_title_shown_.clear();
        media_icon_shown_ = nullptr;
        media_lyric_index_ = -2;
        media_second_ = UINT32_MAX;
        lv_obj_remove_flag(media_box_, LV_OBJ_FLAG_HIDDEN);
        UpdateMedia();
    } else {
        lv_obj_add_flag(media_box_, LV_OBJ_FLAG_HIDDEN);
    }
    UpdateMediaTimer();
}

// Display lock held. Draw only what someone can see.
void IdleClockDisplay::UpdateMediaTimer() {
    if (media_timer_ == nullptr) {
        return;
    }
    const bool run = media_shown_ && !screen_asleep_;
    MediaPlayer::GetInstance().SetSpectrumEnabled(run);
    if (run) {
        lv_timer_resume(media_timer_);
    } else {
        lv_timer_pause(media_timer_);
    }
}

// Display lock held (the LVGL timer runs under it).
void IdleClockDisplay::UpdateMedia() {
    auto& player = MediaPlayer::GetInstance();
    auto status = player.GetStatus();

    if (status.title != media_title_shown_) {
        media_title_shown_ = status.title;
        lv_label_set_text(media_title_, status.title.c_str());
    }
    const char* icon = status.state == MediaState::kBuffering ? LV_SYMBOL_REFRESH
                       : status.live                          ? LV_SYMBOL_VOLUME_MAX
                                                              : LV_SYMBOL_AUDIO;
    if (icon != media_icon_shown_) {
        media_icon_shown_ = icon;
        lv_label_set_text(media_icon_, icon);
    }
    uint32_t second = status.position_ms / 1000;
    if (second != media_second_) {
        media_second_ = second;
        if (second >= 3600) {
            lv_label_set_text_fmt(media_time_, "%u:%02u:%02u", static_cast<unsigned>(second / 3600),
                                  static_cast<unsigned>(second / 60 % 60),
                                  static_cast<unsigned>(second % 60));
        } else {
            lv_label_set_text_fmt(media_time_, "%u:%02u", static_cast<unsigned>(second / 60),
                                  static_cast<unsigned>(second % 60));
        }
    }

    static_assert(kMediaBars == MediaPlayer::kSpectrumBars);
    uint8_t levels[kMediaBars];
    player.GetSpectrum(levels);
    for (int i = 0; i < kMediaBars; i++) {
        int h = std::max(3, levels[i] * media_bar_max_ / 255);
        if (lv_obj_get_height(media_bars_[i]) != h) {
            lv_obj_set_height(media_bars_[i], h);
        }
    }

    if (!player.HasLyrics()) {
        if (media_lyric_index_ != -2) {
            media_lyric_index_ = -2;
            lv_obj_add_flag(media_lyric_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(media_next_lyric_, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    int index;
    std::string current;
    std::string next;
    player.GetLyrics(status.position_ms, &index, &current, &next);
    if (index != media_lyric_index_) {
        if (media_lyric_index_ == -2) {
            lv_obj_remove_flag(media_lyric_, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(media_next_lyric_, LV_OBJ_FLAG_HIDDEN);
        }
        media_lyric_index_ = index;
        lv_label_set_text(media_lyric_, current.c_str());
        lv_label_set_text(media_next_lyric_, next.c_str());
    }
}
