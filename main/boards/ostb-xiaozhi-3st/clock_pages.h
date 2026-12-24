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

#endif  // CLOCK_PAGES_H
