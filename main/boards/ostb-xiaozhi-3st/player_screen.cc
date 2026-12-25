#include "player_screen.h"

#include "assets/lang_config.h"
#include "media_player.h"

#include <esp_timer.h>

#include <algorithm>
#include <string_view>

namespace {

constexpr bool kVietnamese = std::string_view(Lang::CODE).starts_with("vi");
constexpr const char* kLoading = kVietnamese ? "Đang tải..." : "Loading...";
constexpr const char* kPaused = kVietnamese ? "Tạm dừng" : "Paused";
constexpr const char* kLive = kVietnamese ? "Trực tiếp" : "Live";

constexpr int kInset = 26;        // clear of the panel's rounded corners
constexpr int kTopLineY = 6;
constexpr int kTopLineWidth = 164;  // between the time and the cross
constexpr int kTopLineX = 12;       // which are not equally wide
constexpr int kTitleY = 37;
constexpr int kMiddleY = 72;      // the spectrum, the progress or the lyrics
constexpr int kButtonsHeight = 68;  // of the touch areas, at the bottom
constexpr int kStopWidth = 76;    // of the touch area, in the corner
constexpr int kStopHeight = 48;
constexpr int kButtonSize = 48;
constexpr int64_t kFlashUs = 200 * 1000;

}  // namespace

void PlayerScreen::Setup(lv_obj_t* screen, int width, int height) {
    width_ = width;
    height_ = height;
    box_ = CreateBox(screen);
    lv_obj_set_size(box_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(box_, LV_OPA_COVER, 0);
    lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);

    // A null font is the text font of the theme, the only one with Vietnamese.
    auto label = [this](const lv_font_t* font, lv_label_long_mode_t mode, int label_width) {
        lv_obj_t* object = lv_label_create(box_);
        if (font != nullptr) {
            lv_obj_set_style_text_font(object, font, 0);
        }
        if (label_width != 0) {
            lv_obj_set_width(object, label_width);
            lv_obj_set_style_text_align(object, LV_TEXT_ALIGN_CENTER, 0);
        }
        lv_label_set_long_mode(object, mode);
        lv_label_set_text(object, "");
        return object;
    };
    time_ = label(&lv_font_montserrat_16, LV_LABEL_LONG_MODE_CLIP, 0);
    lv_obj_align(time_, LV_ALIGN_TOP_LEFT, kInset, kTopLineY + 6);
    top_line_ = label(nullptr, LV_LABEL_LONG_MODE_DOTS, kTopLineWidth);
    lv_obj_align(top_line_, LV_ALIGN_TOP_MID, kTopLineX, kTopLineY);
    stop_ = label(&lv_font_montserrat_24, LV_LABEL_LONG_MODE_CLIP, 0);
    lv_label_set_text_static(stop_, LV_SYMBOL_CLOSE);
    lv_obj_align(stop_, LV_ALIGN_TOP_RIGHT, -kInset, kTopLineY + 1);
    title_ = label(nullptr, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR, width * 84 / 100);
    lv_obj_align(title_, LV_ALIGN_TOP_MID, 0, kTitleY);

    // The bars stand on the bottom of their row and grow up.
    constexpr int kGap = 4;
    const int row_width = width * 84 / 100;
    bars_box_ = CreateBox(box_);
    lv_obj_set_width(bars_box_, row_width);
    lv_obj_set_flex_flow(bars_box_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bars_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_style_pad_column(bars_box_, kGap, 0);
    for (auto& bar : bars_) {
        bar = CreateBox(bars_box_);
        lv_obj_set_size(bar, (row_width - kGap * (kBars - 1)) / kBars, 3);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(bar, 2, 0);
    }

    // 12:34 ------------ 26:54, with room for an hour on each side.
    constexpr int kTimeWidth = 54;
    const int line_y = height - kButtonsHeight - 14;
    position_ = label(&lv_font_montserrat_14, LV_LABEL_LONG_MODE_CLIP, kTimeWidth);
    duration_ = label(&lv_font_montserrat_14, LV_LABEL_LONG_MODE_CLIP, kTimeWidth);
    lv_obj_align(position_, LV_ALIGN_TOP_LEFT, kInset - 8, line_y - 8);
    lv_obj_align(duration_, LV_ALIGN_TOP_RIGHT, 8 - kInset, line_y - 8);
    track_ = CreateBox(box_);
    lv_obj_set_size(track_, width - 2 * (kInset + kTimeWidth), 4);
    lv_obj_align(track_, LV_ALIGN_TOP_MID, 0, line_y - 1);
    played_ = CreateBox(track_);
    lv_obj_set_size(played_, 0, 4);
    for (auto line : {track_, played_}) {
        lv_obj_set_style_radius(line, 2, 0);
        lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    }

    lyric_ = label(nullptr, LV_LABEL_LONG_MODE_DOTS, width * 90 / 100);
    next_lyric_ = label(nullptr, LV_LABEL_LONG_MODE_DOTS, width * 90 / 100);

    // Each button's touch area is a third of the width: ButtonAt() says which.
    static constexpr const char* kSymbols[kButtons] = {LV_SYMBOL_PREV, LV_SYMBOL_PAUSE,
                                                       LV_SYMBOL_NEXT};
    for (int i = 0; i < kButtons; i++) {
        buttons_[i] = CreateBox(box_);
        lv_obj_set_size(buttons_[i], kButtonSize, kButtonSize);
        lv_obj_set_style_radius(buttons_[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_align(buttons_[i], LV_ALIGN_BOTTOM_MID, (i - 1) * width * 3 / 10,
                     (kButtonSize - kButtonsHeight) / 2);
        symbols_[i] = lv_label_create(buttons_[i]);
        lv_obj_set_style_text_font(symbols_[i], &lv_font_montserrat_24, 0);
        lv_label_set_text_static(symbols_[i], kSymbols[i]);
        lv_obj_center(symbols_[i]);
    }
    timer_ = lv_timer_create(
        [](lv_timer_t* timer) {
            static_cast<PlayerScreen*>(lv_timer_get_user_data(timer))->Update();
        },
        66, this);
    lv_timer_pause(timer_);
}

void PlayerScreen::SetPalette(const ClockPalette& palette, bool night) {
    palette_ = palette;
    const auto text_color = [](lv_obj_t* object, uint32_t color) {
        lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
    };
    lv_obj_set_style_bg_color(box_, lv_color_hex(palette.background), 0);
    for (auto object : {time_, stop_, position_, duration_, next_lyric_}) {
        text_color(object, palette.muted);
    }
    for (auto object : {title_, lyric_, symbols_[0], symbols_[2]}) {
        text_color(object, palette.text);
    }
    text_color(symbols_[1], palette.digit);
    // The bars go from the hour card's color to the minute card's.
    for (int i = 0; i < kBars; i++) {
        lv_obj_set_style_bg_color(
            bars_[i],
            night ? lv_color_hex(palette.digit)
                  : lv_color_mix(lv_color_hex(palette.minute_card), lv_color_hex(palette.hour_card),
                                 static_cast<uint8_t>(255 * i / (kBars - 1))),
            0);
    }
    lv_obj_set_style_bg_color(track_,
                              lv_color_mix(lv_color_hex(palette.muted),
                                           lv_color_hex(palette.background), LV_OPA_30),
                              0);
    lv_obj_set_style_bg_color(played_, lv_color_hex(night ? palette.digit : palette.hour_card), 0);
    // The cards are nearly black at night: the button needs more to be seen.
    lv_obj_set_style_bg_color(
        buttons_[1],
        night ? lv_color_mix(lv_color_hex(palette.digit), lv_color_hex(palette.background),
                             LV_OPA_20)
              : lv_color_hex(palette.hour_card),
        0);
    lv_obj_set_style_bg_opa(buttons_[1], LV_OPA_COVER, 0);
    for (auto button : {buttons_[0], buttons_[2]}) {
        lv_obj_set_style_bg_color(button, lv_color_hex(palette.muted), 0);
    }
    if (shown_) {
        Update();
    }
}

void PlayerScreen::Show(bool show) {
    if (box_ == nullptr || show == shown_) {
        return;
    }
    shown_ = show;
    if (show) {
        lyric_index_ = -2;
        layout_ = Layout::kNone;  // measured again: the assets bring another font
        Update();
    } else {
        notice_until_us_ = 0;
    }
    SetHidden(box_, !show);
    UpdateTimer();
}

void PlayerScreen::SetPanelOn(bool on) {
    panel_on_ = on;
    UpdateTimer();
}

void PlayerScreen::UpdateTimer() {
    if (timer_ == nullptr) {
        return;
    }
    const bool run = shown_ && panel_on_;
    MediaPlayer::GetInstance().SetSpectrumEnabled(run);
    if (run) {
        lv_timer_resume(timer_);
    } else {
        lv_timer_pause(timer_);
    }
}

PlayerScreen::Button PlayerScreen::ButtonAt(int x, int y) const {
    if (!shown_) {
        return Button::kNone;
    }
    if (y >= height_ - kButtonsHeight) {
        return static_cast<Button>(std::clamp(x * kButtons / width_, 0, kButtons - 1));
    }
    return y < kStopHeight && x >= width_ - kStopWidth ? Button::kStop : Button::kNone;
}

void PlayerScreen::Flash(Button button) {
    flashed_ = button;
    flash_until_us_ = esp_timer_get_time() + kFlashUs;
    if (shown_) {
        Update();
    }
}

void PlayerScreen::ShowNotice(const std::string& text, int duration_ms) {
    notice_ = text;
    notice_until_us_ = esp_timer_get_time() + int64_t(duration_ms) * 1000;
    if (shown_) {
        Update();
    }
}

void PlayerScreen::SetLayout(Layout layout) {
    if (layout == layout_) {
        return;
    }
    layout_ = layout;
    const int line = lv_font_get_line_height(lv_obj_get_style_text_font(top_line_, LV_PART_MAIN));
    lv_obj_set_height(top_line_, line);
    const bool lyrics = layout == Layout::kLyrics;
    const bool timed = layout == Layout::kTimed;
    for (auto object : {lyric_, next_lyric_}) {
        SetHidden(object, !lyrics);
    }
    for (auto object : {position_, duration_, track_}) {
        SetHidden(object, !timed);
    }
    SetHidden(title_, lyrics);
    lv_label_set_long_mode(
        top_line_, lyrics ? LV_LABEL_LONG_MODE_SCROLL_CIRCULAR : LV_LABEL_LONG_MODE_DOTS);

    int top = kMiddleY;
    int bottom = height_ - kButtonsHeight - 6;
    if (lyrics) {
        // Two lines of this one and one of the next under the bars.
        top = kTitleY + 2;
        lv_obj_set_height(lyric_, 2 * line);
        lv_obj_set_height(next_lyric_, line);
        lv_obj_align(next_lyric_, LV_ALIGN_TOP_MID, 0, bottom - line);
        lv_obj_align(lyric_, LV_ALIGN_TOP_MID, 0, bottom - 3 * line);
        bottom -= 3 * line + 6;
    } else if (timed) {
        bottom -= 22;
    }
    bar_max_ = bottom - top;
    lv_obj_set_height(bars_box_, bar_max_);
    lv_obj_align(bars_box_, LV_ALIGN_TOP_MID, 0, top);
}

void PlayerScreen::Update() {
    auto& player = MediaPlayer::GetInstance();
    const auto status = player.GetStatus();
    const int64_t now_us = esp_timer_get_time();
    const bool lyrics = player.HasLyrics();
    SetLayout(lyrics                    ? Layout::kLyrics
              : status.duration_ms != 0 ? Layout::kTimed
                                        : Layout::kPlain);

    const time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char clock[8];
    strftime(clock, sizeof(clock), "%H:%M", &tm_now);
    SetText(time_, clock);

    // What matters most right now goes on the top line.
    std::string top;
    uint32_t color = palette_.colon;
    if (now_us < notice_until_us_) {
        top = notice_;
    } else if (status.user_paused) {
        top = kPaused;
    } else if (status.state == MediaState::kBuffering) {
        top = kLoading;
    } else if (status.live) {
        top = kLive;
    } else {
        top = lyrics ? status.title : status.source;
        color = lyrics ? palette_.text : palette_.muted;
    }
    if (top != top_shown_) {
        top_shown_ = top;
        lv_label_set_text(top_line_, top.c_str());
    }
    if (!lv_color_eq(lv_obj_get_style_text_color(top_line_, LV_PART_MAIN), lv_color_hex(color))) {
        lv_obj_set_style_text_color(top_line_, lv_color_hex(color), 0);
    }
    SetText(title_, status.title);

    SetText(symbols_[1], status.user_paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE);
    for (int i = 0; i < kButtons; i++) {
        const bool main = i == 1;
        const bool works = main || status.in_list;
        const bool lit =
            works && static_cast<int>(flashed_) == i && now_us < flash_until_us_;
        const lv_opa_t back = main ? (lit ? LV_OPA_60 : LV_OPA_COVER) : (lit ? LV_OPA_40 : LV_OPA_0);
        const lv_opa_t front = works ? LV_OPA_COVER : LV_OPA_30;
        if (lv_obj_get_style_bg_opa(buttons_[i], LV_PART_MAIN) != back) {
            lv_obj_set_style_bg_opa(buttons_[i], back, 0);
        }
        if (lv_obj_get_style_text_opa(symbols_[i], LV_PART_MAIN) != front) {
            lv_obj_set_style_text_opa(symbols_[i], front, 0);
        }
    }

    static_assert(kBars == MediaPlayer::kSpectrumBars);
    uint8_t levels[kBars];
    player.GetSpectrum(levels);
    for (int i = 0; i < kBars; i++) {
        const int bar_height = std::max(3, levels[i] * bar_max_ / 255);
        if (lv_obj_get_style_height(bars_[i], LV_PART_MAIN) != bar_height) {
            lv_obj_set_height(bars_[i], bar_height);
        }
    }

    if (layout_ == Layout::kTimed) {
        const uint32_t position = std::min(status.position_ms, status.duration_ms);
        SetText(position_, FormatTimeLeft(position / 1000));
        SetText(duration_, FormatTimeLeft(status.duration_ms / 1000));
        const int full = lv_obj_get_style_width(track_, LV_PART_MAIN);
        const int played = static_cast<int>(uint64_t(full) * position / status.duration_ms);
        if (lv_obj_get_style_width(played_, LV_PART_MAIN) != played) {
            lv_obj_set_width(played_, played);
        }
    }

    if (!lyrics) {
        lyric_index_ = -2;
        return;
    }
    int index;
    std::string current;
    std::string next;
    player.GetLyrics(status.position_ms, &index, &current, &next);
    if (index != lyric_index_) {
        lyric_index_ = index;
        lv_label_set_text(lyric_, current.c_str());
        lv_label_set_text(next_lyric_, next.c_str());
    }
}
