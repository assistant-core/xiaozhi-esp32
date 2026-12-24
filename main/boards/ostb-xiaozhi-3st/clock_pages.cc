#include "clock_pages.h"

#include "alarm_service.h"
#include "assets/lang_config.h"
#include "lunar_calendar.h"
#include "weather_service.h"

#include <esp_timer.h>

#include <algorithm>
#include <chrono>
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

// Days off

namespace {

std::chrono::year_month_day ToDate(int64_t day) {
    using namespace std::chrono;
    return sys_days{days{static_cast<int>(day)}};
}

int Weekday(int64_t day) {  // 0 is Sunday
    using namespace std::chrono;
    return static_cast<int>(weekday{sys_days{days{static_cast<int>(day)}}}.c_encoding());
}

std::string DateText(int64_t day) {
    const auto date = ToDate(day);
    const std::string day_text = std::to_string(static_cast<unsigned>(date.day()));
    const std::string month_text = std::to_string(static_cast<unsigned>(date.month()));
    return kVietnamese ? day_text + "/" + month_text : month_text + "/" + day_text;
}

}  // namespace

void DaysOffPage::Build(LvglTheme* theme, int, int) {
    title_ = CreateLabel(box_);
    lv_label_set_text(title_, kVietnamese ? "Nghỉ lễ (lịch công chức)" : "Public holidays");
    for (auto& row : rows_) {
        row.box = CreateRow(box_, 4);
        lv_obj_set_width(row.box, LV_PCT(90));
        row.name =
            CreateGrowingLabel(row.box, lv_font_get_line_height(theme->text_font()->font()));
        row.dates = CreateLabel(row.box, &lv_font_montserrat_14);
    }
}

void DaysOffPage::SetPalette(const ClockPalette& palette) {
    ClockPage::SetPalette(palette);
    SetTextColor(title_, palette.muted);
    for (size_t i = 0; i < std::size(rows_); i++) {
        SetTextColor(rows_[i].name, i == 0 ? palette.day_off : palette.text);
        SetTextColor(rows_[i].dates, i == 0 ? palette.day_off : palette.muted);
    }
}

void DaysOffPage::Refresh() {
    const int64_t today = time(nullptr) / kDay;  // the clock holds local time
    if (today == day_) {
        return;
    }
    day_ = today;
    const auto breaks = NextBreaks(today, kVietnamese);
    for (size_t i = 0; i < std::size(rows_); i++) {
        auto& row = rows_[i];
        SetHidden(row.box, i >= breaks.size());
        if (i >= breaks.size()) {
            continue;
        }
        const auto& next = breaks[i];
        SetText(row.name, next.name);
        SetText(row.dates, next.first == next.last
                               ? std::string(ShortDay(Weekday(next.first))) + "  " +
                                     DateText(next.first)
                               : DateText(next.first) + " - " + DateText(next.last));
    }
}

// Month

namespace {

constexpr int kColumns = 7;
constexpr int kColumnWidth = 40;
constexpr int kWeekdayHeight = 17;
constexpr int kMaxRowHeight = 36;
constexpr int kFirstYear = 2025;  // the lunar table has all of these years
constexpr int kLastYear = 2099;

// Where the digits of a font are in its line: the rest is room for accents.
struct Digits {
    int top;
    int height;
};

Digits DigitsOf(const lv_font_t* font) {
    lv_font_glyph_dsc_t glyph;
    lv_font_get_glyph_dsc(font, &glyph, '8', 0);
    return {font->line_height - font->base_line - glyph.box_h - glyph.ofs_y, glyph.box_h};
}

// Draws text in the middle of a column, its digits starting at y. The text has
// to outlive the drawing.
void DrawText(lv_layer_t* layer, const char* text, const lv_font_t* font, uint32_t color, int x,
              int y) {
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = font;
    dsc.color = lv_color_hex(color);
    dsc.text = text;
    dsc.align = LV_TEXT_ALIGN_CENTER;
    const int top = y - DigitsOf(font).top;
    // Wider than the column: "29/12" may stick out a little.
    const lv_area_t area = {x - 10, top, x + kColumnWidth + 9, top + font->line_height - 1};
    lv_draw_label(layer, &dsc, &area);
}

}  // namespace

void MonthPage::Build(LvglTheme*, int, int height) {
    title_ = CreateLabel(box_);
    grid_ = CreateBox(box_);
    lv_obj_set_size(grid_, kColumns * kColumnWidth, height * 82 / 100);
    lv_obj_add_event_cb(
        grid_,
        [](lv_event_t* event) {
            static_cast<const MonthPage*>(lv_event_get_user_data(event))
                ->Draw(lv_event_get_layer(event));
        },
        LV_EVENT_DRAW_MAIN, this);
}

void MonthPage::SetPalette(const ClockPalette& palette) {
    ClockPage::SetPalette(palette);
    shown_first_ = -1;  // the cells have their colors by what they show
}

void MonthPage::Turn(int months) { offset_ += months; }

void MonthPage::Refresh() {
    using namespace std::chrono;
    const int64_t today = time(nullptr) / kDay;  // the clock holds local time
    const auto date = ToDate(today);
    const year_month current{date.year(), date.month()};
    const year_month oldest{year{kFirstYear}, January};
    const year_month newest{year{kLastYear}, December};
    const year_month shown = std::clamp(current + months{offset_}, oldest, newest);
    offset_ = static_cast<int>((shown - current).count());
    const int64_t first = sys_days{shown / 1}.time_since_epoch().count();
    if (first == shown_first_ && today == shown_today_) {
        return;
    }
    shown_first_ = first;
    shown_today_ = today;

    const int month = static_cast<int>(static_cast<unsigned>(shown.month()));
    const std::string year_text = std::to_string(static_cast<int>(shown.year()));
    SetText(title_, kVietnamese ? "Tháng " + std::to_string(month) + ", " + year_text
                                : kMonthsEn[month - 1] + (" " + year_text));
    days_ = static_cast<int>(static_cast<unsigned>((shown / last).day()));
    lead_ = (Weekday(first) + 6) % 7;
    today_ = today >= first && today < first + days_ ? static_cast<int>(today - first) : -1;
    for (int i = 0; i < days_; i++) {
        auto& cell = cells_[i];
        const int64_t day = first + i;
        const auto lunar = ToLunarDate(day);
        cell.solar = std::to_string(i + 1);
        cell.lunar = lunar ? std::to_string(lunar->day) : "";
        // The lunar month is named where it starts, and on the 1st.
        if (lunar && (lunar->day == 1 || i == 0)) {
            cell.lunar += "/" + std::to_string(lunar->month);
            if (lunar->leap) {
                cell.lunar += kVietnamese ? "n" : "+";
            }
        }
        const bool key = lunar && (lunar->day == 1 || lunar->day == 15);
        cell.solar_color = i == today_        ? palette_->today_text
                           : IsDayOff(day)    ? palette_->day_off
                           : Weekday(day) == 0 ? palette_->sunday
                                              : palette_->text;
        cell.lunar_color = i == today_ ? palette_->today_text
                           : key       ? palette_->lunar_key
                                       : palette_->muted;
    }
    lv_obj_invalidate(grid_);
}

// Runs in LVGL's refresh, with the display lock held like all else here.
void MonthPage::Draw(lv_layer_t* layer) const {
    lv_area_t area;
    lv_obj_get_coords(grid_, &area);
    for (int i = 0; i < kColumns; i++) {
        const int weekday = (i + 1) % 7;
        DrawText(layer, ShortDay(weekday), &lv_font_montserrat_14,
                 weekday == 0 ? palette_->sunday : palette_->muted, area.x1 + i * kColumnWidth,
                 area.y1 + 1);
    }
    const int rows = (lead_ + days_ + kColumns - 1) / kColumns;
    const int room = static_cast<int>(lv_area_get_height(&area)) - kWeekdayHeight;
    const int row_height = std::min(kMaxRowHeight, room / rows);
    // Six rows need smaller days: about one month in five.
    // The text font is looked up each time: the one from the assets replaces the
    // built-in one after Build(), and the old one is freed.
    const lv_font_t* solar_font =
        rows > 5 ? &lv_font_montserrat_16 : lv_obj_get_style_text_font(grid_, LV_PART_MAIN);
    const int solar_height = DigitsOf(solar_font).height;
    const int gap = rows > 5 ? 3 : 4;
    const int margin =
        (row_height - solar_height - gap - DigitsOf(&lv_font_montserrat_14).height) / 2;
    for (int i = 0; i < days_; i++) {
        const auto& cell = cells_[i];
        const int x = area.x1 + (lead_ + i) % kColumns * kColumnWidth;
        const int y = area.y1 + kWeekdayHeight + (lead_ + i) / kColumns * row_height;
        if (i == today_) {
            lv_draw_rect_dsc_t box;
            lv_draw_rect_dsc_init(&box);
            box.bg_color = lv_color_hex(palette_->today_box);
            box.radius = 6;
            const lv_area_t box_area = {x + 1, y, x + kColumnWidth - 2, y + row_height - 2};
            lv_draw_rect(layer, &box, &box_area);
        }
        DrawText(layer, cell.solar.c_str(), solar_font, cell.solar_color, x, y + margin);
        DrawText(layer, cell.lunar.c_str(), &lv_font_montserrat_14, cell.lunar_color, x,
                 y + margin + solar_height + gap);
    }
}
