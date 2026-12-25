#ifndef PLAYER_SCREEN_H
#define PLAYER_SCREEN_H

#include "clock_style.h"

#include <lvgl.h>

#include <atomic>
#include <cstdint>
#include <string>

// The screen while MediaPlayer is on, in the clock's place and colors. From the
// top: the time of day, what is going on (the podcast's name, "live", loading,
// paused, the volume) and a cross that stops; the title; a spectrum; how far a
// podcast episode has come; and three buttons. A song with lyrics has its title
// at the top, to make room for the lines.
//
// Call everything with the display locked, except ButtonAt().
class PlayerScreen {
public:
    enum class Button { kPrevious, kPause, kNext, kStop, kNone };

    void Setup(lv_obj_t* screen, int width, int height);
    void SetPalette(const ClockPalette& palette, bool night);

    // It draws, 15 times a second, only while shown and the panel is on.
    void Show(bool show);
    void SetPanelOn(bool on);
    bool shown() const { return shown_; }

    // The button at a touched point. Any task.
    Button ButtonAt(int x, int y) const;
    // Lights the button up for a moment: a skip takes a second or two to be heard.
    void Flash(Button button);
    // A short message on the top line, such as the volume.
    void ShowNotice(const std::string& text, int duration_ms);

private:
    static constexpr int kBars = 16;
    static constexpr int kButtons = 3;

    int width_ = 0;
    int height_ = 0;
    ClockPalette palette_ = kTokyoNight;
    std::atomic<bool> shown_{false};
    bool panel_on_ = true;
    lv_timer_t* timer_ = nullptr;

    lv_obj_t* box_ = nullptr;
    lv_obj_t* time_ = nullptr;
    lv_obj_t* top_line_ = nullptr;
    lv_obj_t* stop_ = nullptr;
    lv_obj_t* title_ = nullptr;
    lv_obj_t* bars_box_ = nullptr;
    lv_obj_t* bars_[kBars] = {};
    lv_obj_t* position_ = nullptr;
    lv_obj_t* duration_ = nullptr;
    lv_obj_t* track_ = nullptr;  // the progress line, and its played part
    lv_obj_t* played_ = nullptr;
    lv_obj_t* lyric_ = nullptr;
    lv_obj_t* next_lyric_ = nullptr;
    lv_obj_t* buttons_[kButtons] = {};
    lv_obj_t* symbols_[kButtons] = {};

    enum class Layout { kNone, kPlain, kTimed, kLyrics };
    Layout layout_ = Layout::kNone;
    int bar_max_ = 0;
    int lyric_index_ = -2;
    Button flashed_ = Button::kNone;
    int64_t flash_until_us_ = 0;
    std::string notice_;
    std::string top_shown_;  // a label with dots changes its own text
    int64_t notice_until_us_ = 0;

    void SetLayout(Layout layout);
    void UpdateTimer();
    void Update();
};

#endif  // PLAYER_SCREEN_H
