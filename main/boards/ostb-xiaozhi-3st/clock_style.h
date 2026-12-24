#ifndef CLOCK_STYLE_H
#define CLOCK_STYLE_H

#include "display.h"

#include <lvgl.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

// The clock's own colors, apart from the platform design. By day, Tokyo Night
// (github.com/folke/tokyonight.nvim): solid blue hour cards and violet minute
// cards, Night on the dark theme and Day on the light one. From 22:00 to 06:00
// a warm red on black, whatever the theme: red light disturbs sleep least.
// Flat colors only, since RGB565 shows gradients as bands.
struct ClockPalette {
    uint32_t background;
    uint32_t hour_card;
    uint32_t minute_card;
    uint32_t digit;
    uint32_t colon;
    uint32_t text;
    uint32_t muted;
    uint32_t cold;  // under 20 °C
    uint32_t mild;  // under 28 °C, and a battery above 40%
    uint32_t warm;  // under 34 °C, and a battery down to 20%
    uint32_t hot;   // from 34 °C, and a battery below 20%
    lv_opa_t icon_tint;  // how much of the digit color covers the weather icon
    // The calendar. Small text: at least 4.5:1 against the background.
    uint32_t today_box;
    uint32_t today_text;
    uint32_t lunar_key;  // the first and the 15th of a lunar month
    uint32_t day_off;
    uint32_t sunday;
};

constexpr ClockPalette kTokyoNight = {
    .background = 0x1A1B26,   // bg
    .hour_card = 0x7AA2F7,    // blue
    .minute_card = 0xBB9AF7,  // magenta
    .digit = 0x1A1B26,
    .colon = 0xFF9E64,        // orange
    .text = 0xC0CAF5,         // fg
    .muted = 0xA9B1D6,        // fg_dark
    .cold = 0x7DCFFF,         // cyan
    .mild = 0x9ECE6A,         // green
    .warm = 0xFF9E64,         // orange
    .hot = 0xF7768E,          // red
    .icon_tint = LV_OPA_TRANSP,
    .today_box = 0x7AA2F7,
    .today_text = 0x1A1B26,
    .lunar_key = 0xBB9AF7,
    .day_off = 0xFF9E64,
    .sunday = 0xF7768E,
};

// The orange and the muted text are darker than in Tokyo Night Day, where they
// reach only 3.7:1 against the background.
constexpr ClockPalette kTokyoDay = {
    .background = 0xE1E2E7,
    .hour_card = 0x2E7DE9,
    .minute_card = 0x9854F1,
    .digit = 0xFFFFFF,
    .colon = 0x965000,
    .text = 0x3760BF,
    .muted = 0x5A628C,
    .cold = 0x007197,
    .mild = 0x587539,
    .warm = 0x965000,
    .hot = 0xF52A65,
    .icon_tint = LV_OPA_TRANSP,
    .today_box = 0x2570D4,
    .today_text = 0xFFFFFF,
    .lunar_key = 0x7847BD,
    .day_off = 0x965000,
    .sunday = 0xC02050,
};

constexpr ClockPalette kNight = {
    .background = 0x000000,
    .hour_card = 0x140A08,
    .minute_card = 0x140A08,
    .digit = 0xE0512F,
    .colon = 0x9A3420,
    .text = 0xC0492B,
    .muted = 0x8F3A26,
    .cold = 0xE0512F,
    .mild = 0x8F3A26,
    .warm = 0xE0512F,
    .hot = 0xFF3B1F,
    .icon_tint = LV_OPA_70,
    .today_box = 0xE0512F,
    .today_text = 0x000000,
    .lunar_key = 0xE0512F,
    .day_off = 0xFF3B1F,
    .sunday = 0xE0512F,
};

inline bool IsNight(const struct tm& tm) { return tm.tm_hour >= 22 || tm.tm_hour < 6; }

inline const ClockPalette& PaletteFor(Theme* theme, bool night) {
    if (night) {
        return kNight;
    }
    return theme != nullptr && theme->name() == "light" ? kTokyoDay : kTokyoNight;
}

inline lv_color_t TemperatureColor(const ClockPalette& palette, int celsius) {
    if (celsius < 20) {
        return lv_color_hex(palette.cold);
    }
    if (celsius < 28) {
        return lv_color_hex(palette.mild);
    }
    if (celsius < 34) {
        return lv_color_hex(palette.warm);
    }
    return lv_color_hex(palette.hot);
}

// A plain box: no theme padding, border, background or scrolling.
inline lv_obj_t* CreateBox(lv_obj_t* parent) {
    lv_obj_t* box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    return box;
}

inline lv_obj_t* CreateRow(lv_obj_t* parent, int gap) {
    lv_obj_t* row = CreateBox(parent);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, gap, 0);
    return row;
}

// Setting the text a label has already would draw it again.
inline void SetText(lv_obj_t* label, const std::string& text) {
    if (std::strcmp(lv_label_get_text(label), text.c_str()) != 0) {
        lv_label_set_text(label, text.c_str());
    }
}

inline void SetHidden(lv_obj_t* obj, bool hidden) {
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) == hidden) {
        return;
    }
    if (hidden) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

// 1:05:09, or 5:09 under an hour.
inline std::string FormatTimeLeft(int seconds) {
    char text[16];
    if (seconds >= 3600) {
        snprintf(text, sizeof(text), "%d:%02d:%02d", seconds / 3600, seconds / 60 % 60,
                 seconds % 60);
    } else {
        snprintf(text, sizeof(text), "%d:%02d", seconds / 60, seconds % 60);
    }
    return text;
}

#endif  // CLOCK_STYLE_H
