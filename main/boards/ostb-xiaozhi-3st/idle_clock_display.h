#ifndef IDLE_CLOCK_DISPLAY_H
#define IDLE_CLOCK_DISPLAY_H

#include "assistantcore_lcd_display.h"
#include "clock_pages.h"
#include "qr_screen.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>

// SPI LCD UI of the 2.0" Touch board. It keeps the stock screen (the face in
// the middle with subtitles, or the WeChat-style chat) and covers it with an
// idle clock (battery, network, flip-card time, date and the weather from
// WeatherService) while the device idles with no chat text showing. While
// MediaPlayer plays, a player screen takes the clock's place: the title, a
// spectrum and the lyrics.
//
// A swipe closes a message that covers the clock. Otherwise swipes turn pages
// beside the clock: timers and alarms to its left, the weather, today's date and
// the month to its right. Up and down show more of the same: the days off
// under today, other months under this one. The pages only show things. The
// clock comes back 30 s after the last touch, after a conversation or an alarm,
// and when the screen turns off.
//
// A QR code can cover all of it: the one for Wi-Fi setup, or a link the
// assistant shows.
class IdleClockDisplay : public AssistantCoreLcdDisplay {
public:
    using AssistantCoreLcdDisplay::AssistantCoreLcdDisplay;
    using AssistantCoreLcdDisplay::ShowNotification;

    void SetupUI() override;
    void SetTheme(Theme* theme) override;
    void SetStatus(const char* status) override;
    void ShowNotification(const char* notification, int duration_ms = 3000) override;
    void UpdateStatusBar(bool update_all = false) override;
    void SetChatMessage(const char* role, const char* content) override;
    void RemoveChatMessage(const char* role, const char* content) override;
    void ClearChatMessages() override;
    void SetPowerSaveMode(bool on) override;

    // Shows the latest WeatherService reading, or hides the weather when there
    // is none. Any task.
    void RefreshWeather();

    // Closes the message on the idle screen, or else goes step pages to the
    // right, or to the left if negative. The main task.
    void Swipe(int step);
    // Goes down to what comes later on a page that has more, or up if step is
    // negative. The main task.
    void Scroll(int step);
    // A touch: the page stays for another 30 s. Any task.
    void KeepPage();

    // MediaPlayer started, paused, resumed or stopped. Any task.
    void RefreshMedia();

    // Shows a link as a QR code, with the site it opens. It stays for two
    // minutes, or until a swipe, a message or an alarm, the next conversation or
    // the screen turning off. False if the link is too long. The main task.
    bool ShowLinkQr(const std::string& url, const std::string& title, const std::string& site);
    // True while a link is up: the board keeps the screen on for it. The main task.
    bool ShowsLinkQr() const { return qr_code_ == QrCode::kLink; }
    // The QR code that joins a phone to the setup hotspot or, once one has
    // joined, the code that opens the setup page: after a scan with the Camera,
    // iPhones do not open it by themselves until the user goes to the Wi-Fi
    // settings. Cheap to call again. The main task.
    struct SetupHotspot {
        std::string name;
        std::string password;
        std::string url;  // of the setup page
    };
    void ShowSetupQr(const SetupHotspot& hotspot, bool phone_joined);
    void HideSetupQr();

    // Keeps the clock and the player off the screen until then (esp_timer
    // time): the device is idle, but a reply is on its way. Any task.
    void HoldClock(int64_t until_us) { clock_held_until_us_.store(until_us); }

    // One card of the flip clock. Public so the animation callbacks can use it.
    struct ClockDigit {
        lv_obj_t* card = nullptr;
        lv_obj_t* label = nullptr;
        int shown = -1;
        int pending = -1;
    };

private:
    lv_obj_t* clock_box_ = nullptr;
    lv_obj_t* clock_battery_icon_ = nullptr;
    lv_obj_t* clock_battery_label_ = nullptr;
    lv_obj_t* clock_network_label_ = nullptr;
    lv_obj_t* clock_alarm_label_ = nullptr;  // the next timer or alarm
    std::string clock_alarm_shown_;
    lv_obj_t* clock_date_label_ = nullptr;
    lv_obj_t* clock_weather_row_ = nullptr;
    lv_obj_t* clock_weather_icon_ = nullptr;
    lv_obj_t* clock_temp_label_ = nullptr;
    lv_obj_t* clock_range_label_ = nullptr;
    ClockDigit clock_digits_[4];
    lv_obj_t* clock_colon_dots_[2] = {};
    const char* clock_battery_shown_ = nullptr;
    const char* clock_network_shown_ = nullptr;
    int clock_battery_level_ = -1;
    bool clock_battery_charging_ = false;
    bool clock_night_ = false;  // 22:00 to 06:00: the warm night colors
    std::atomic<bool> clock_visible_{false};  // the clock, the player or a page
    std::atomic<int64_t> clock_held_until_us_{0};
    bool clock_paused_gif_ = false;
    int clock_minute_ = -1;

    static constexpr int kFirstPage = -1;
    static constexpr int kHomePage = 0;
    static constexpr int kCalendarPage = 2;
    static constexpr int kMonthPage = 3;
    static constexpr int kLastPage = kMonthPage;
    static constexpr int kPageCount = kLastPage - kFirstPage + 1;
    static constexpr int kNoPage = kLastPage + 1;
    static constexpr int kDotSize = 5;
    static constexpr int64_t kPageTimeoutUs = 30 * 1000000;
    AlarmPage alarm_page_;
    WeatherPage weather_page_;
    CalendarPage calendar_page_;
    DaysOffPage days_off_page_;
    MonthPage month_page_;
    const std::array<ClockPage*, 5> pages_ = {&alarm_page_, &weather_page_, &calendar_page_,
                                              &days_off_page_, &month_page_};
    ClockPage* shown_page_ = nullptr;
    int page_ = kHomePage;
    bool days_off_open_ = false;  // in place of the calendar page
    std::atomic<int64_t> page_until_us_{0};
    lv_obj_t* dots_box_ = nullptr;
    lv_obj_t* dots_[kPageCount] = {};
    std::array<lv_color_t, 2> dot_colors_ = {};  // this page, the others
    int dots_page_ = kNoPage;                    // the page the dots show
    lv_obj_t* scroll_hint_ = nullptr;            // arrows: where there is more

    static constexpr int kMediaBars = 16;
    lv_obj_t* media_box_ = nullptr;
    lv_obj_t* media_icon_ = nullptr;
    lv_obj_t* media_time_ = nullptr;
    lv_obj_t* media_title_ = nullptr;
    lv_obj_t* media_bars_[kMediaBars] = {};
    lv_obj_t* media_lyric_ = nullptr;
    lv_obj_t* media_next_lyric_ = nullptr;
    lv_timer_t* media_timer_ = nullptr;
    int media_bar_max_ = 0;
    int media_lyric_index_ = -2;
    uint32_t media_second_ = UINT32_MAX;
    const char* media_icon_shown_ = nullptr;
    std::string media_title_shown_;
    bool media_shown_ = false;
    bool screen_asleep_ = false;

    static constexpr int64_t kLinkQrUs = 120 * 1000000;
    enum class QrCode { kNone, kLink, kSetupJoin, kSetupPage };
    QrScreen qr_;
    QrCode qr_code_ = QrCode::kNone;
    int64_t link_qr_until_us_ = 0;
    bool link_qr_was_idle_ = false;  // since the link is up

    void ApplyClockTheme(Theme* theme);
    bool ShowQr(QrCode kind, const std::string& data, const std::string& title,
                const std::string& small_print);
    bool CloseQr(QrCode kind);
    bool CloseLinkQr() { return CloseQr(QrCode::kLink); }
    void RefreshLinkQr();
    bool ChatAreaEmpty();
    void RefreshIdleClock(bool force = false);
    void RefreshClockHeader();
    void SetupPages();
    ClockPage* PageAt(int index);
    void GoToPage(int index);
    void ShowDots(bool show);
    void SetupMediaUI();
    void ShowMedia(bool show);
    void UpdateMediaTimer();
    void UpdateMedia();
};

#endif  // IDLE_CLOCK_DISPLAY_H
