#include "clock_pages.h"

#include "alarm_service.h"
#include "assets/lang_config.h"
#include "lunar_calendar.h"
#include "weather_service.h"

#include <esp_timer.h>

#include <algorithm>
#include <ctime>
#include <string_view>

namespace {

constexpr bool kVietnamese = std::string_view(Lang::CODE).starts_with("vi");

constexpr const char* kShortDays[] = {"CN", "T2", "T3", "T4", "T5", "T6", "T7"};
constexpr const char* kShortDaysEn[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
constexpr const char* kLongDays[] = {"Chủ Nhật", "Thứ Hai", "Thứ Ba", "Thứ Tư",
                                     "Thứ Năm",  "Thứ Sáu", "Thứ Bảy"};
constexpr const char* kMonthsEn[] = {"January",   "February", "March",    "April",
                                     "May",       "June",     "July",     "August",
                                     "September", "October",  "November", "December"};
constexpr const char* kTimer = kVietnamese ? "Hẹn giờ" : "Timer";
constexpr const char* kAlarm = kVietnamese ? "Báo thức" : "Alarm";
constexpr int kDay = 86400;

const char* ShortDay(int weekday) {
    return kVietnamese ? kShortDays[weekday] : kShortDaysEn[weekday];
}

std::string RepeatText(uint8_t days) {
    switch (days) {
    case 0x7F:
        return kVietnamese ? "Hằng ngày" : "Every day";
    case 0x3E:
        return kVietnamese ? "T2 đến T6" : "Weekdays";
    case 0x41:
        return kVietnamese ? "Cuối tuần" : "Weekends";
    default:
        break;
    }
    std::string text;
    for (int i = 1; i <= 7; i++) {  // the week starts on Monday
        if (days >> (i % 7) & 1) {
            text += (text.empty() ? "" : ", ") + std::string(ShortDay(i % 7));
        }
    }
    return text;
}

std::string RangeText(int high, int low) {
    return LV_SYMBOL_UP " " + std::to_string(high) + "\xC2\xB0  " LV_SYMBOL_DOWN " " +
           std::to_string(low) + "\xC2\xB0";
}

lv_obj_t* CreateLabel(lv_obj_t* parent, const lv_font_t* font = nullptr) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, "");
    if (font != nullptr) {
        lv_obj_set_style_text_font(label, font, 0);
    }
    return label;
}

// A label that takes the width its row has left and ends in dots.
lv_obj_t* CreateGrowingLabel(lv_obj_t* row, int height) {
    lv_obj_t* label = CreateLabel(row);
    lv_obj_set_flex_grow(label, 1);
    lv_obj_set_height(label, height);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    return label;
}

// For a label that may end in dots: LVGL writes them into the label's own text,
// so what was set last has to be kept apart.
void SetShortenedText(lv_obj_t* label, std::string* last, const std::string& text) {
    if (*last != text) {
        *last = text;
        lv_label_set_text(label, text.c_str());
    }
}

lv_obj_t* CreateWideRow(lv_obj_t* parent) {
    lv_obj_t* row = CreateRow(parent, 8);
    lv_obj_set_width(row, LV_PCT(84));
    return row;
}

lv_obj_t* CreateColumn(lv_obj_t* parent) {
    lv_obj_t* column = CreateBox(parent);
    lv_obj_set_size(column, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(column, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return column;
}

void SetTextColor(lv_obj_t* obj, uint32_t color) {
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
}

}  // namespace

void ClockPage::Create(lv_obj_t* parent, LvglTheme* theme, int width, int height) {
    box_ = CreateBox(parent);
    lv_obj_set_size(box_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(box_, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_top(box_, 6, 0);
    lv_obj_set_style_pad_bottom(box_, 12, 0);  // the page dots
    lv_obj_set_flex_flow(box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box_, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);
    Build(theme, width, height);
}

void ClockPage::SetPalette(const ClockPalette& palette) {
    palette_ = &palette;
    lv_obj_set_style_bg_color(box_, lv_color_hex(palette.background), 0);
    SetTextColor(box_, palette.text);  // labels inherit it
}

// Timers and alarms

void AlarmPage::Build(LvglTheme* theme, int, int) {
    const int line = lv_font_get_line_height(theme->text_font()->font());
    title_ = CreateLabel(box_);
    for (auto& row : rows_) {
        row.box = CreateWideRow(box_);
        lv_obj_t* text = CreateBox(row.box);
        lv_obj_set_flex_grow(text, 1);
        lv_obj_set_height(text, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(text, LV_FLEX_FLOW_COLUMN);
        row.name = CreateLabel(text);
        row.detail = CreateLabel(text);
        for (auto label : {row.name, row.detail}) {
            lv_obj_set_size(label, LV_PCT(100), line);
            lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        }
        row.time = CreateLabel(row.box, &lv_font_montserrat_24);
    }
    empty_ = CreateLabel(box_);
    lv_obj_set_width(empty_, LV_PCT(84));
    lv_obj_set_style_text_align(empty_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(empty_, kVietnamese ? "Chưa đặt gì.\nHãy nói: hẹn giờ 5 phút"
                                          : "Nothing set.\nSay: set a 5 minute timer");
}

void AlarmPage::SetPalette(const ClockPalette& palette) {
    ClockPage::SetPalette(palette);
    SetTextColor(title_, palette.muted);
    SetTextColor(empty_, palette.muted);
    for (auto& row : rows_) {
        SetTextColor(row.detail, palette.muted);
        row.timer = -1;
    }
}

void AlarmPage::Refresh() {
    const auto alarms = AlarmService::GetInstance().GetUpcoming();
    const int64_t now_us = esp_timer_get_time();
    const int64_t wall = time(nullptr);

    std::string title = kVietnamese ? "Hẹn giờ, báo thức" : "Timers and alarms";
    if (alarms.size() > kRows) {
        title += " (" + std::to_string(alarms.size()) + ")";
    }
    SetText(title_, title);
    SetHidden(empty_, !alarms.empty());

    for (size_t i = 0; i < kRows; i++) {
        auto& row = rows_[i];
        SetHidden(row.box, i >= alarms.size());
        if (i >= alarms.size()) {
            continue;
        }
        const auto& alarm = alarms[i];
        const int64_t left = std::max<int64_t>(0, (alarm.due_us - now_us + 999999) / 1000000);
        std::string detail;
        if (alarm.timer) {
            detail = alarm.label.empty() ? "" : kTimer;
            SetText(row.time, FormatTimeLeft(static_cast<int>(left)));
        } else {
            // The clock holds local time, so a day is a multiple of 86400 s.
            const bool today = (wall + left) / kDay == wall / kDay;
            detail = alarm.days != 0 ? RepeatText(alarm.days)
                     : today         ? (kVietnamese ? "Hôm nay" : "Today")
                                     : (kVietnamese ? "Ngày mai" : "Tomorrow");
            char text[8];
            snprintf(text, sizeof(text), "%02d:%02d", alarm.hour, alarm.minute);
            SetText(row.time, text);
        }
        SetShortenedText(row.name, &row.name_text,
                         !alarm.label.empty() ? alarm.label
                         : alarm.timer        ? kTimer
                                              : kAlarm);
        SetShortenedText(row.detail, &row.detail_text, detail);
        SetHidden(row.detail, detail.empty());
        if (row.timer != alarm.timer) {
            row.timer = alarm.timer;
            SetTextColor(row.time, alarm.timer ? palette_->colon : palette_->cold);
        }
    }
}

// Weather

void WeatherPage::Build(LvglTheme* theme, int, int) {
    place_ = CreateLabel(box_);
    lv_obj_set_width(place_, LV_PCT(80));
    lv_obj_set_style_text_align(place_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(place_, LV_LABEL_LONG_MODE_WRAP);

    now_ = CreateRow(box_, theme->spacing(3));
    icon_ = lv_image_create(now_);
    lv_obj_set_size(icon_, WEATHER_ICON_SIZE * 3 / 2, WEATHER_ICON_SIZE * 3 / 2);
    lv_image_set_inner_align(icon_, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_scale(icon_, LV_SCALE_NONE * 3 / 2);
    temp_ = CreateLabel(now_, &lv_font_montserrat_48);
    lv_obj_t* today = CreateColumn(now_);
    lv_obj_set_style_pad_row(today, 4, 0);
    range_ = CreateLabel(today, &lv_font_montserrat_14);
    rain_ = CreateLabel(today, &lv_font_montserrat_14);

    days_ = CreateWideRow(box_);
    lv_obj_set_flex_align(days_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    for (auto& day : day_) {
        day.box = CreateColumn(days_);
        lv_obj_set_style_pad_row(day.box, 2, 0);
        day.name = CreateLabel(day.box);
        day.icon = lv_image_create(day.box);
        day.range = CreateLabel(day.box, &lv_font_montserrat_14);
    }
}

void WeatherPage::SetPalette(const ClockPalette& palette) {
    ClockPage::SetPalette(palette);
    SetTextColor(range_, palette.muted);
    SetTextColor(rain_, palette.cold);
    lv_obj_set_style_image_recolor(icon_, lv_color_hex(palette.digit), 0);
    lv_obj_set_style_image_recolor_opa(icon_, palette.icon_tint, 0);
    for (auto& day : day_) {
        SetTextColor(day.name, palette.muted);
        lv_obj_set_style_image_recolor(day.icon, lv_color_hex(palette.digit), 0);
        lv_obj_set_style_image_recolor_opa(day.icon, palette.icon_tint, 0);
    }
}

void WeatherPage::Refresh() {
    static_assert(std::size(decltype(day_){}) == WeatherReading::kNextDays);
    WeatherReading reading;
    WeatherService::Missing missing{};
    const bool have = WeatherService::GetInstance().GetReading(&reading, &missing);
    SetHidden(now_, !have);
    SetHidden(days_, !have);
    if (!have) {
        switch (missing) {
            case WeatherService::Missing::kForecast:
                SetText(place_, kVietnamese ? "Chưa có tin thời tiết" : "No weather yet");
                break;
            case WeatherService::Missing::kPlace:
                SetText(place_, kVietnamese ? "Chưa rõ thành phố.\nHãy nói: đặt thời tiết ở Đà Nẵng"
                                            : "City unknown.\nSay: set the weather to Da Nang");
                break;
            case WeatherService::Missing::kCity:
                SetText(place_, (kVietnamese ? "Không tìm thấy " : "Cannot find ") +
                                    WeatherService::GetInstance().GetCity());
                break;
        }
        return;
    }
    SetText(place_, reading.place);
    lv_image_set_src(icon_,
                     &weather_icons[WeatherService::IconFor(reading.wmo_code, reading.is_day)]);
    SetText(temp_, std::to_string(reading.temp_c) + "\xC2\xB0");
    lv_obj_set_style_text_color(temp_, TemperatureColor(*palette_, reading.temp_c), 0);
    SetHidden(range_, !reading.has_range);
    SetText(range_, RangeText(reading.high_c, reading.low_c));
    SetHidden(rain_, reading.rain_pct < 0);
    SetText(rain_, LV_SYMBOL_TINT " " + std::to_string(reading.rain_pct) + "%");
    for (int i = 0; i < WeatherReading::kNextDays; i++) {
        const auto& next = reading.next_days[i];
        SetHidden(day_[i].box, !next.valid);
        if (!next.valid) {
            continue;
        }
        SetText(day_[i].name, ShortDay(next.weekday));
        lv_image_set_src(day_[i].icon, &weather_icons[WeatherService::IconFor(next.wmo_code, true)]);
        SetText(day_[i].range, std::to_string(next.high_c) + "\xC2\xB0 " +
                                   std::to_string(next.low_c) + "\xC2\xB0");
    }
}

// Calendar

void CalendarPage::Build(LvglTheme* theme, int width, int height) {
    lv_obj_t* cards = CreateRow(box_, width * 3 / 100);
    for (auto card : {&solar_, &lunar_}) {
        card->box = CreateColumn(cards);
        lv_obj_set_size(card->box, width * 41 / 100, height * 53 / 100);
        lv_obj_set_flex_align(card->box, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_opa(card->box, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(card->box, width * 3 / 100, 0);
        card->top = CreateLabel(card->box);
        card->number = CreateLabel(card->box, &lv_font_montserrat_48);
        card->bottom = CreateLabel(card->box);
    }
    for (auto& line : lines_) {
        line.box = CreateRow(box_, 4);
        lv_obj_set_width(line.box, LV_PCT(95));
        line.name =
            CreateGrowingLabel(line.box, lv_font_get_line_height(theme->text_font()->font()));
        line.left = CreateLabel(line.box);
    }
    // Last: the shortest line, between the rounded corners of the panel.
    names_ = CreateLabel(box_);
}

void CalendarPage::SetPalette(const ClockPalette& palette) {
    ClockPage::SetPalette(palette);
    lv_obj_set_style_bg_color(solar_.box, lv_color_hex(palette.hour_card), 0);
    lv_obj_set_style_bg_color(lunar_.box, lv_color_hex(palette.minute_card), 0);
    SetTextColor(solar_.box, palette.digit);
    SetTextColor(lunar_.box, palette.digit);
    SetTextColor(names_, palette.muted);
    day_ = -1;  // the lines have their colors by what they show
}

void CalendarPage::Refresh() {
    const time_t now = time(nullptr);
    const int64_t today = now / kDay;  // the clock holds local time
    if (today == day_) {
        return;
    }
    day_ = today;
    struct tm tm;
    gmtime_r(&now, &tm);  // the same day as today
    SetText(solar_.top, kVietnamese ? kLongDays[tm.tm_wday] : ShortDay(tm.tm_wday));
    SetText(solar_.number, std::to_string(tm.tm_mday));
    SetText(solar_.bottom,
            kVietnamese ? "Tháng " + std::to_string(tm.tm_mon + 1) : kMonthsEn[tm.tm_mon]);

    const auto lunar = ToLunarDate(today);
    SetHidden(lunar_.box, !lunar);
    SetHidden(names_, !lunar || !kVietnamese);
    if (lunar) {
        SetText(lunar_.number, std::to_string(lunar->day));
        const std::string month = std::to_string(lunar->month);
        if (kVietnamese) {
            SetText(lunar_.top, LunarYearName(lunar->year));
            // "Tháng" does not fit before "nhuận".
            SetText(lunar_.bottom, lunar->leap ? month + " nhuận" : "Tháng " + month);
        } else {
            SetText(lunar_.top, "Lunar");
            SetText(lunar_.bottom, "Month " + month + (lunar->leap ? "+" : ""));
        }
        SetText(names_, "Âm lịch: ngày " + LunarDayName(today));
    }

    const auto occasions = NextOccasions(today, kVietnamese);
    for (size_t i = 0; i < std::size(lines_); i++) {
        auto& line = lines_[i];
        SetHidden(line.box, i >= occasions.size());
        if (i >= occasions.size()) {
            continue;
        }
        const auto& occasion = occasions[i];
        SetText(line.name, occasion.name);
        SetText(line.left, occasion.days_left == 0 ? (kVietnamese ? "Hôm nay" : "Today")
                                                   : std::to_string(occasion.days_left) +
                                                         (kVietnamese ? " ngày" : " days"));
        SetTextColor(line.left, occasion.day_off ? palette_->colon : palette_->muted);
    }
}
