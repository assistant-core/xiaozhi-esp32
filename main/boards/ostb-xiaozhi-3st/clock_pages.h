#ifndef CLOCK_PAGES_H
#define CLOCK_PAGES_H

#include "clock_style.h"
#include "lvgl_theme.h"

#include <cstdint>
#include <string>

// The pages beside the idle clock. Each fills the screen, only shows things and
// starts hidden. IdleClockDisplay decides which one is seen, and calls all of
// this with the display lock held.
class ClockPage {
public:
    virtual ~ClockPage() = default;

    void Create(lv_obj_t* parent, LvglTheme* theme, int width, int height);
    lv_obj_t* box() const { return box_; }

    // Call Refresh() after it: some colors depend on what the page shows.
    virtual void SetPalette(const ClockPalette& palette);
    // Brings the page up to date. Draws nothing if nothing changed.
    virtual void Refresh() = 0;

protected:
    lv_obj_t* box_ = nullptr;
    const ClockPalette* palette_ = nullptr;

    virtual void Build(LvglTheme* theme, int width, int height) = 0;
};

// The timers and alarms set on the device, the next one first.
class AlarmPage : public ClockPage {
public:
    void SetPalette(const ClockPalette& palette) override;
    void Refresh() override;

private:
    static constexpr int kRows = 3;
    struct Row {
        lv_obj_t* box;
        lv_obj_t* name;
        lv_obj_t* detail;
        lv_obj_t* time;
        std::string name_text;  // LVGL shortens the text of a label in place
        std::string detail_text;
        int timer = -1;  // the color of time: 1 a timer, 0 an alarm, -1 not set
    };
    lv_obj_t* title_ = nullptr;
    lv_obj_t* empty_ = nullptr;
    Row rows_[kRows] = {};

    void Build(LvglTheme* theme, int width, int height) override;
};

// The weather now, today's range and chance of rain, and the next three days.
class WeatherPage : public ClockPage {
public:
    void SetPalette(const ClockPalette& palette) override;
    void Refresh() override;

private:
    struct Day {
        lv_obj_t* box;
        lv_obj_t* name;
        lv_obj_t* icon;
        lv_obj_t* range;
    };
    lv_obj_t* place_ = nullptr;
    lv_obj_t* now_ = nullptr;
    lv_obj_t* icon_ = nullptr;
    lv_obj_t* temp_ = nullptr;
    lv_obj_t* range_ = nullptr;
    lv_obj_t* rain_ = nullptr;
    lv_obj_t* days_ = nullptr;
    Day day_[3] = {};

    void Build(LvglTheme* theme, int width, int height) override;
};

// Today in the solar and the Vietnamese lunar calendar, the nearest
// holiday or observance, and the next day off.
class CalendarPage : public ClockPage {
public:
    void SetPalette(const ClockPalette& palette) override;
    void Refresh() override;

private:
    struct Card {
        lv_obj_t* box;
        lv_obj_t* top;
        lv_obj_t* number;
        lv_obj_t* bottom;
    };
    Card solar_ = {};
    Card lunar_ = {};
    lv_obj_t* names_ = nullptr;
    struct Line {
        lv_obj_t* box;
        lv_obj_t* name;
        lv_obj_t* left;
    };
    Line lines_[2] = {};
    int64_t day_ = -1;  // the day shown

    void Build(LvglTheme* theme, int width, int height) override;
};

// The public holidays of the next 12 months with the days off around them.
class DaysOffPage : public ClockPage {
public:
    void SetPalette(const ClockPalette& palette) override;
    void Refresh() override;

private:
    static constexpr int kRows = 7;
    struct Row {
        lv_obj_t* box;
        lv_obj_t* name;
        lv_obj_t* dates;
    };
    lv_obj_t* title_ = nullptr;
    Row rows_[kRows] = {};
    int64_t day_ = -1;  // the day it was made for

    void Build(LvglTheme* theme, int width, int height) override;
};

// A month, the lunar day under each day. One object draws the grid: a label
// for each number would take more than 60 of them.
class MonthPage : public ClockPage {
public:
    void SetPalette(const ClockPalette& palette) override;
    void Refresh() override;

    // Goes that many months ahead, or back if negative. Call Refresh() after it.
    void Turn(int months);
    void ShowThisMonth() { offset_ = 0; }

private:
    static constexpr int kDays = 31;
    struct Cell {
        std::string solar;
        std::string lunar;
        uint32_t solar_color;
        uint32_t lunar_color;
    };
    lv_obj_t* title_ = nullptr;
    lv_obj_t* grid_ = nullptr;
    Cell cells_[kDays] = {};
    int days_ = 0;
    int lead_ = 0;  // the empty cells before the 1st: the week starts on Monday
    int today_ = -1;  // its index in cells_, or -1
    int offset_ = 0;  // months from this one
    int64_t shown_first_ = -1;  // the 1st of the month shown
    int64_t shown_today_ = -1;

    void Build(LvglTheme* theme, int width, int height) override;
    void Draw(lv_layer_t* layer) const;
};

#endif  // CLOCK_PAGES_H
