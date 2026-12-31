#include "adc_battery_monitor.h"
#include "alarm_service.h"
#include "application.h"
#include "assets/lang_config.h"
#include "idle_clock_display.h"
#include "button.h"
#include "codecs/box_audio_codec.h"
#include "config.h"
#include "external_power.h"
#include "i2c_device.h"
#include "idle_power_manager.h"
#include "mcp_server.h"
#include "media_player.h"
#include "media_tools.h"
#include "qr_link.h"
#include "settings.h"
#include "touch_filter.h"
#include "touch_gesture.h"
#include "weather_service.h"
#include "wifi_board.h"

#include <wifi_manager.h>

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_nv3023.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>
#include <esp_timer.h>
#include <iot_button.h>

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#define TAG "OstbXiaozhi3st"

// NV3030B init sequence for the ostb-xiaozhi-3st panel, sent through the
// nv3023 driver. Taken from TienHuyIoT/xiaozhi-esp32_vietnam (ostb-xiaozhi-3st),
// the firmware these units ship with.
static const nv3023_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xfd, (const uint8_t[]){0x06, 0x08}, 2, 0},
    {0x61, (const uint8_t[]){0x07, 0x04}, 2, 0},
    {0x62, (const uint8_t[]){0x00, 0x44, 0x45}, 3, 0},
    {0x63, (const uint8_t[]){0x41, 0x07, 0x12, 0x12}, 4, 0},
    {0x64, (const uint8_t[]){0x37}, 1, 0},
    {0x65, (const uint8_t[]){0x09, 0x10, 0x21}, 3, 0},
    {0x66, (const uint8_t[]){0x09, 0x10, 0x21}, 3, 0},
    {0x67, (const uint8_t[]){0x20, 0x40}, 2, 0},
    {0x68, (const uint8_t[]){0x90, 0x4c, 0x7C, 0x66}, 4, 0},
    {0xb1, (const uint8_t[]){0x0F, 0x02, 0x01}, 3, 0},
    {0xB4, (const uint8_t[]){0x01}, 1, 0},
    {0xB5, (const uint8_t[]){0x02, 0x02, 0x0a, 0x14}, 4, 0},
    {0xB6, (const uint8_t[]){0x04, 0x01, 0x9f, 0x00, 0x02}, 5, 0},
    {0xdf, (const uint8_t[]){0x11}, 1, 0},
    {0xE2, (const uint8_t[]){0x13, 0x00, 0x00, 0x30, 0x33, 0x3f}, 6, 0},
    {0xE5, (const uint8_t[]){0x3f, 0x33, 0x30, 0x00, 0x00, 0x13}, 6, 0},
    {0xE1, (const uint8_t[]){0x00, 0x57}, 2, 0},
    {0xE4, (const uint8_t[]){0x58, 0x00}, 2, 0},
    {0xE0, (const uint8_t[]){0x01, 0x03, 0x0d, 0x0e, 0x0e, 0x0c, 0x15, 0x19}, 8, 0},
    {0xE3, (const uint8_t[]){0x1a, 0x16, 0x0C, 0x0f, 0x0e, 0x0d, 0x02, 0x01}, 8, 0},
    {0xE6, (const uint8_t[]){0x00, 0xff}, 2, 0},
    {0xE7, (const uint8_t[]){0x01, 0x04, 0x03, 0x03, 0x00, 0x12}, 6, 0},
    {0xE8, (const uint8_t[]){0x00, 0x70, 0x00}, 3, 0},
    {0xEc, (const uint8_t[]){0x52}, 1, 0},
    {0xF1, (const uint8_t[]){0x01, 0x01, 0x02}, 3, 0},
    {0xF6, (const uint8_t[]){0x09, 0x10, 0x00, 0x00}, 4, 0},
    {0xfd, (const uint8_t[]){0xfa, 0xfc}, 2, 0},
    {0x3a, (const uint8_t[]){0x05}, 1, 0},
    {0x35, (const uint8_t[]){0x00}, 1, 0},
    {0x36, (const uint8_t[]){0xa8}, 1, 0},
    {0x20, (const uint8_t[]){0}, 0, 0},    // Inversion off
    {0x11, (const uint8_t[]){0}, 0, 200},  // Sleep out
    {0x29, (const uint8_t[]){0}, 0, 10},   // Display on
};

class Cst816x : public I2cDevice {
public:
    struct TouchPoint_t {
        int num = 0;
        int x = -1;
        int y = -1;
    };

    Cst816x(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        uint8_t chip_id = ReadReg(0xA7);
        ESP_LOGI(TAG, "Get touch chip ID: 0x%02X", chip_id);
        read_buffer_ = new uint8_t[6];
        // By default the chip resets itself after 5 s of touch without a
        // gesture and after a 10 s press, which reads as letting go. 0 turns
        // both off, for push to talk (CST816S registers AutoReset and
        // LongPressTime).
        SetSelfReset(false);
    }

    ~Cst816x() {
        delete[] read_buffer_;
    }

    // On, as the chip starts, it recovers from a touch that never ends. The chip
    // takes this only while awake: during a touch and for 2 s after it.
    void SetSelfReset(bool on) {
        if (on == self_reset_) {
            return;
        }
        const uint8_t registers[][2] = {{0xFB, uint8_t(on ? 5 : 0)}, {0xFC, uint8_t(on ? 10 : 0)}};
        for (const auto& data : registers) {
            if (i2c_master_transmit(i2c_device_, data, sizeof(data), 50) != ESP_OK) {
                ESP_LOGW(TAG, "Touch register 0x%02X not written", data[0]);
                return;
            }
        }
        self_reset_ = on;
        ESP_LOGI(TAG, "Touch chip self reset %s", on ? "on" : "off");
    }

    // Reports a failed transfer instead of aborting like ReadRegs: the bus is
    // shared with the audio codec and polled 20 times a second, and one glitch
    // must not restart the board.
    bool UpdateTouchPoint() {
        const uint8_t reg = 0x02;
        if (i2c_master_transmit_receive(i2c_device_, &reg, 1, read_buffer_, 6, 50) != ESP_OK) {
            return false;
        }
        tp_.num = TouchFilter::IsTouch(read_buffer_[0]) ? 1 : 0;
        tp_.x = ((read_buffer_[1] & 0x0F) << 8) | read_buffer_[2];
        tp_.y = ((read_buffer_[3] & 0x0F) << 8) | read_buffer_[4];
        return true;
    }

    const TouchPoint_t &GetTouchPoint() {
        return tp_;
    }

private:
    uint8_t *read_buffer_ = nullptr;
    TouchPoint_t tp_;
    bool self_reset_ = true;
};

// The 2.0" panel has rounded corners: keep the icons, the chat text and the
// low battery warning clear of them. During Wi-Fi setup it shows the QR code of
// the setup hotspot.
class TouchBoardDisplay : public IdleClockDisplay {
public:
    using IdleClockDisplay::IdleClockDisplay;

    void SetStatus(const char* status) override {
        IdleClockDisplay::SetStatus(status);
        RefreshSetupQr();
    }

    void UpdateStatusBar(bool update_all = false) override {
        IdleClockDisplay::UpdateStatusBar(update_all);
        RefreshSetupQr();
    }

    void SetupUI() override {
        IdleClockDisplay::SetupUI();
        DisplayLockGuard lock(this);
        if (top_bar_ == nullptr) {
            return;
        }
        lv_obj_set_style_pad_left(top_bar_, 48, 0);
        lv_obj_set_style_pad_right(top_bar_, 48, 0);
        if (content_ != nullptr) {  // WeChat-style chat
            lv_obj_set_style_pad_left(content_, 24, 0);
            lv_obj_set_style_pad_right(content_, 24, 0);
            lv_obj_set_style_pad_bottom(content_, 12, 0);
        }
        if (bottom_bar_ != nullptr) {  // subtitles under the face
            lv_obj_set_style_pad_bottom(bottom_bar_, 12, 0);
            lv_obj_set_width(chat_message_label_, LV_HOR_RES * 4 / 5);
            // The inset icons leave no room for "Đang lắng nghe..." between
            // them, so the status text gets its own line under the icons.
            lv_obj_update_layout(top_bar_);
            lv_obj_set_style_pad_top(status_bar_, 0, 0);
            lv_obj_set_y(status_bar_, lv_obj_get_height(top_bar_));
        }
        lv_obj_set_width(low_battery_popup_, LV_HOR_RES * 3 / 4);
        lv_obj_align(low_battery_popup_, LV_ALIGN_BOTTOM_MID, 0, -12);
    }

private:
    // Not during the microphone test, which a double tap starts from setup and
    // which shows on the screen below.
    void RefreshSetupQr() {
        // Asks WifiManager only during setup: a status can be set with the display
        // locked, and WifiManager may be waiting for an event that needs it.
        if (Application::GetInstance().GetDeviceState() != kDeviceStateWifiConfiguring) {
            HideSetupQr();
            return;
        }
        auto& wifi = WifiManager::GetInstance();
        const SetupHotspot hotspot{wifi.GetApSsid(), wifi.GetApPassword(), wifi.GetApWebUrl()};
        // Empty until the hotspot is up and once setup has ended.
        if (hotspot.name.empty() || hotspot.password.empty() || hotspot.url.empty()) {
            HideSetupQr();
            return;
        }
        ShowSetupQr(hotspot, wifi.GetApClientCount() > 0);
    }
};

class OstbXiaozhi3stBoard : public WifiBoard {
private:
    static constexpr const char* kCannotPlay =
        std::string_view(Lang::CODE).starts_with("vi") ? "Không phát được: " : "Cannot play: ";
    static constexpr const char* kScanToOpen =
        std::string_view(Lang::CODE).starts_with("vi") ? "Quét để mở" : "Scan to open";

    i2c_master_bus_handle_t i2c_bus_;
    Cst816x *cst816d_ = nullptr;
    Button boot_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    IdleClockDisplay* display_;
    std::unique_ptr<AdcBatteryMonitor> battery_monitor_;
    ExternalPower external_power_;  // main task only
    std::unique_ptr<IdlePowerManager> power_;
    esp_lcd_panel_handle_t panel_ = nullptr;

    // Screen off after 1 min idle, standby after 5 min. Standby is the last
    // stage: there is no power latch, the BOOT button sits inside the case,
    // and GPIO39/40 are not RTC pins, so nothing outside the case could wake
    // the chip from deep sleep. A touch or a key wakes it from standby. The
    // button between the volume keys is a hardware power key: the firmware
    // cannot read it, and holding it cuts the power.
    void InitializePower() {
        power_ = std::make_unique<IdlePowerManager>(IdlePowerManager::Config{
            .screen_off_seconds = 60,
            .standby_seconds = 5 * 60,
            .on_wake = []() { WeatherService::GetInstance().Kick(); },
            // On the cable with a full battery only the screen turns off: a
            // board on a desk keeps listening for the wake word.
            .keep_awake =
                [this]() {
                    return external_power_.connected() || MediaPlayer::GetInstance().NeedsPower();
                },
        });
    }

    // Light sleep lets go of every pin. These must hold their level: the panel's
    // reset, the backlight and the amplifier would float, and the keys, the
    // charger's status and I2C need their pull-ups. Once is enough: the system
    // sets this only at startup.
    static void KeepPinsInLightSleep() {
        for (gpio_num_t pin :
             {DISPLAY_SDA_PIN, DISPLAY_SCL_PIN, DISPLAY_CS_PIN, DISPLAY_DC_PIN, DISPLAY_RST_PIN,
              DISPLAY_BACKLIGHT_PIN, AUDIO_CODEC_PA_PIN, AUDIO_CODEC_I2C_SDA_PIN,
              AUDIO_CODEC_I2C_SCL_PIN, AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_BCLK,
              AUDIO_I2S_GPIO_DOUT, CHARGE_DETECT_PIN, BOOT_BUTTON_GPIO, VOLUME_UP_BUTTON_GPIO,
              VOLUME_DOWN_BUTTON_GPIO}) {
            gpio_sleep_sel_dis(pin);
        }
    }

    // Music played on the device itself. It plays only while the
    // device is idle: a conversation pauses it.
    void InitializeMedia() {
        MediaPlayer::GetInstance().Initialize({
            .can_play =
                [this]() {
                    return Application::GetInstance().GetDeviceState() == kDeviceStateIdle &&
                           !AlarmService::GetInstance().IsRinging() && !AwaitingReply();
                },
            .on_change =
                [this]() {
                    if (!MediaPlayer::GetInstance().NeedsPower()) {
                        power_->KeepAwakeEnded();
                    }
                    display_->RefreshMedia();
                },
            .on_failed =
                [this](const std::string& title) {
                    // On the main task, after the idle status that would hide the message.
                    Application::GetInstance().Schedule([this, message = kCannotPlay + title]() {
                        power_->WakeUp();  // a dead server can outlast the screen
                        display_->ShowNotification(message.c_str(), 5000);
                    });
                },
        });
    }

    // The idle clock's weather. It is fetched only while someone can see it:
    // the screen on and the device idle, so never during a conversation.
    void InitializeWeather() {
        WeatherService::GetInstance().Start({
            .can_fetch =
                [this]() {
                    return !power_->IsLowPower() &&
                           Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
                },
            .on_update = [this]() { display_->RefreshWeather(); },
        });
    }

    void InitializeBattery() {
        // ADC2_CH6 (GPIO17) behind a 100k/100k divider. GPIO47 is the
        // charger's open-drain status output: low while charging.
        battery_monitor_ = std::make_unique<AdcBatteryMonitor>(
            ADC_UNIT_2, ADC_CHANNEL_6, 100.0f, 100.0f, CHARGE_DETECT_PIN, true);
    }

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    // Push to talk leaves the device idle between letting go and the reply.
    // Neither music nor the clock must come back in between.
    static constexpr int64_t kReplyWaitUs = 15 * 1000000;
    static constexpr int64_t kTouchTooLateUs = 1500 * 1000;
    // The last word often ends as the finger lifts.
    static constexpr int kHoldTailMs = 200;
    std::atomic<int64_t> awaiting_reply_until_us_{0};

    bool AwaitingReply() const { return esp_timer_get_time() < awaiting_reply_until_us_.load(); }

    static bool KeyDown() {
        return gpio_get_level(BOOT_BUTTON_GPIO) == 0 ||
               gpio_get_level(VOLUME_UP_BUTTON_GPIO) == 0 ||
               gpio_get_level(VOLUME_DOWN_BUTTON_GPIO) == 0;
    }

    // The button driver looks at the keys 200 times a second, which would keep
    // the chip out of light sleep. In standby the touch task looks instead. The
    // driver starts again once the key that woke the board is up, so that press
    // does nothing else. Touch task only.
    void WatchKeysInStandby() {
        if (!keys_paused_) {
            keys_paused_ = power_->IsStandby() && iot_button_stop() == ESP_OK;
        } else if (KeyDown()) {
            OnlyWakes();
        } else if (!power_->IsStandby()) {
            iot_button_resume();
            keys_paused_ = false;
        }
    }
    bool keys_paused_ = false;

    // On the main task, unless it was busy for long, as when the network is
    // gone: touches made meanwhile would all come at once, long after.
    static void ScheduleTouch(std::function<void()> action) {
        Application::GetInstance().Schedule(
            [action = std::move(action), touched_us = esp_timer_get_time()]() {
                if (esp_timer_get_time() - touched_us > kTouchTooLateUs) {
                    ESP_LOGW(TAG, "Touch dropped: the main task was busy");
                    return;
                }
                action();
            });
    }

    static void PressPlayerButton(PlayerScreen::Button button) {
        using Button = PlayerScreen::Button;
        auto& player = MediaPlayer::GetInstance();
        switch (button) {
            case Button::kPrevious: SkipMedia(-1); break;
            case Button::kPause: player.SetPaused(!player.GetStatus().user_paused); break;
            case Button::kNext: SkipMedia(1); break;
            case Button::kStop: player.Stop(); break;
            case Button::kNone: break;
        }
    }

    // A touch wakes the screen or silences an alarm. A double tap starts or
    // stops a chat. Holding the screen is push to talk: the assistant answers
    // when it is let go. A swipe sideways closes the message on the idle screen
    // or turns its page; up or down shows more of a page. A single tap works the
    // player's buttons and does nothing elsewhere, and neither does the touch
    // that woke the screen.
    static void touchpad_daemon(void *param) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        auto &board = (OstbXiaozhi3stBoard&)Board::GetInstance();
        auto &app = Application::GetInstance();
        auto touchpad = board.GetTouchpad();
        TouchGesture gesture;
        TouchFilter filter;
        bool talking = false;
        bool touched = false;
        while (1) {
            // A quick swipe lasts about 100 ms, so look often while a finger is down.
            vTaskDelay(pdMS_TO_TICKS(touched ? 20 : board.power_->IsLowPower() ? 50 : 30));
            board.WatchKeysInStandby();
            if (board.AwaitingReply() && app.GetDeviceState() == kDeviceStateSpeaking) {
                // The reply is here: when it ends, idle means idle again.
                board.awaiting_reply_until_us_ = 0;
                board.display_->HoldClock(0);
            }
            if (touchpad->UpdateTouchPoint()) {
                const auto& point = touchpad->GetTouchPoint();
                touched = filter.Update(point.num != 0, esp_timer_get_time(), point.x, point.y);
                if (point.num != 0) {
                    // Off for push to talk, or a hold would end after 5 s.
                    touchpad->SetSelfReset(filter.stuck());
                }
            } else {
                touched = filter.Failed();
                // Log the first failure, then about every 10 s.
                if (filter.failures() == 1 || filter.failures() % 300 == 0) {
                    ESP_LOGW(TAG, "Touch read failed (%d in a row)", filter.failures());
                }
                if (touched && !talking) {
                    continue;  // a hold does not start on an old reading, but it still ends
                }
            }
            const int x = filter.x();
            const int y = filter.y();
            switch (gesture.Update(touched, esp_timer_get_time(), x, y)) {
                case TouchGesture::Event::kPress:
                    if (board.OnlyWakes()) {
                        gesture.IgnorePress();
                    } else {
                        board.display_->KeepPage();
                    }
                    break;
                case TouchGesture::Event::kSwipeLeft:
                    app.Schedule([&board]() { board.display_->Swipe(1); });
                    break;
                case TouchGesture::Event::kSwipeRight:
                    app.Schedule([&board]() { board.display_->Swipe(-1); });
                    break;
                case TouchGesture::Event::kSwipeUp:
                    app.Schedule([&board]() { board.display_->Scroll(1); });
                    break;
                case TouchGesture::Event::kSwipeDown:
                    app.Schedule([&board]() { board.display_->Scroll(-1); });
                    break;
                case TouchGesture::Event::kTap: {
                    const auto button = board.display_->PlayerButtonAt(x, y);
                    if (MediaPlayer::GetInstance().IsActive()) {
                        ESP_LOGI(TAG, "Tap at %d,%d: player button %d", x, y,
                                 static_cast<int>(button));
                    }
                    if (button != PlayerScreen::Button::kNone) {
                        gesture.UseTap();  // two quick taps skip twice
                        ScheduleTouch([&board, button]() {
                            PressPlayerButton(button);
                            board.display_->FlashPlayerButton(button);
                        });
                    }
                    break;
                }
                case TouchGesture::Event::kDoubleTap:
                    ESP_LOGI(TAG, "Double tap: toggle chat");
                    // It also gives up on the reply to a hold, so music goes on.
                    board.awaiting_reply_until_us_ = 0;
                    board.display_->HoldClock(0);
                    ScheduleTouch([&app]() { app.ToggleChatState(); });
                    break;
                case TouchGesture::Event::kHoldStart:
                    talking = app.CanPushToTalk();
                    if (talking) {
                        ESP_LOGI(TAG, "Hold: push to talk");
                        board.awaiting_reply_until_us_ = 0;
                        app.StartListening();
                    }
                    break;
                case TouchGesture::Event::kHoldEnd:
                    if (talking) {
                        talking = false;
                        vTaskDelay(pdMS_TO_TICKS(kHoldTailMs));
                        if (app.GetDeviceState() == kDeviceStateListening) {
                            const int64_t until_us = esp_timer_get_time() + kReplyWaitUs;
                            board.awaiting_reply_until_us_ = until_us;
                            board.display_->HoldClock(until_us);
                        }
                        app.StopListening();
                    }
                    break;
                default:
                    break;
            }
        }
        vTaskDelete(NULL);
    }

    void InitializeTouchpad() {
        esp_err_t err = i2c_master_probe(i2c_bus_, 0x15, pdMS_TO_TICKS(100));
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Touch controller found at I2C address 0x15");
            cst816d_ = new Cst816x(i2c_bus_, 0x15);
            // Waking the screen and toggling the chat log and schedule from here.
            xTaskCreate(touchpad_daemon, "tp", 3072, NULL, 5, NULL);
        } else {
            ESP_LOGW(TAG, "Touch controller not found at I2C address 0x15");
        }
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SDA_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SCL_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_io_spi_config_t io_config =
            NV3023_PANEL_IO_SPI_CONFIG(DISPLAY_CS_PIN, DISPLAY_DC_PIN, NULL, NULL);
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        nv3023_vendor_config_t vendor_config = {
            .init_cmds = lcd_init_cmds,
            .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(nv3023_lcd_init_cmd_t),
        };
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
        panel_config.bits_per_pixel = 16;
        panel_config.vendor_config = &vendor_config;
        ESP_ERROR_CHECK(esp_lcd_new_panel_nv3023(panel_io, &panel_config, &panel_));

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, false));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new TouchBoardDisplay(panel_io, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                         DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                         DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);

        // LVGL reads the time itself, so the timer that counts it every 5 ms can
        // go: it would keep the chip out of light sleep.
        DisplayLockGuard lock(display_);
        lv_tick_set_cb([]() -> uint32_t { return esp_timer_get_time() / 1000; });
        lvgl_port_stop();
        lv_timer_enable(true);  // lvgl_port_stop() turned LVGL's own timers off
    }

    // Every key and touch asks this first. True: it silenced an alarm or woke
    // the screen, and does nothing else.
    bool OnlyWakes() {
        const bool silenced = AlarmService::GetInstance().StopRinging();
        const bool woke = power_->WakeUp();
        return silenced || woke;
    }

    void InitializeAlarms() {
        AlarmService::GetInstance().Initialize({
            .wake = [this]() { power_->WakeUp(); },
            .on_change = [this]() { display_->RefreshMedia(); },
        });
        // An update at night restarts the board: not on battery, and not just
        // before an alarm.
        Application::GetInstance().SetBackgroundUpdateGuard([this]() {
            return external_power_.connected() && !AlarmService::GetInstance().DueWithin(15 * 60) &&
                   !MediaPlayer::GetInstance().IsActive();
        });
        // A conversation silences a ringing alarm, which only the user may do.
        Application::GetInstance().SetStartConversationGuard(
            []() { return !AlarmService::GetInstance().IsRinging(); });
    }

    // This board's tools, after the ones every board has (McpServer::AddCommonTools). The
    // assistant sees them in this order: by group, the ones used most first.
    void InitializeTools() {
        RegisterMediaTools();
        AlarmService::GetInstance().RegisterTools();
        AddWeatherTool();
        AddQrTool();
        AddWifiTool();
    }

    void AddWeatherTool() {
        McpServer::GetInstance().AddTool(
            "self.weather.set_city",
            "Set the city whose weather the device's clock shows. It only changes the clock: it "
            "does not tell you the weather. Tell the user the place in the result.",
            PropertyList({
                Property("city", kPropertyTypeString, std::string(""))
                    .SetDescription("The full official name, such as \"Đà Nẵng\" or \"Thành phố Hồ "
                                    "Chí Minh\"; for a ward, a district or a small town, its "
                                    "province. Default: empty, which finds the place from the "
                                    "device's internet address."),
            }),
            [](const PropertyList& properties) -> ToolResult {
                const std::string city = properties["city"].value<std::string>();
                const std::string found = WeatherService::GetInstance().SetCity(city);
                if (!found.empty()) {
                    return "The clock now shows the weather in " + found + ".";
                }
                if (city.empty()) {
                    return "No city is set. The device finds the place from its internet address, "
                           "which can be the wrong city.";
                }
                return "\"" + city +
                       "\" is not on the device's list of Vietnamese cities. It is looked up online "
                       "after this conversation, and may not be found or may be another place of "
                       "that name: the weather page shows which one.";
            });
    }

    void AddQrTool() {
        McpServer::GetInstance().AddTool(
            "self.screen.show_qr",
            "Show a web link as a QR code on the device's screen, for the user to open on their "
            "phone: a page, a form, a map. Use it when the user asks for a link or needs to open "
            "one, but not for payment codes. The code stays for two minutes or until the user "
            "swipes it away. For the Wi-Fi QR code use self.system.reconfigure_wifi.",
            PropertyList({
                Property("url", kPropertyTypeString)
                    .SetDescription("The full http:// or https:// link, one the user or a tool "
                                    "gave you, never one you made up."),
                Property("title", kPropertyTypeString, std::string(""))
                    .SetDescription("What the link is, in a few words. Default: empty, a general "
                                    "line."),
            }),
            [this](const PropertyList& properties) -> ToolResult {
                const auto url = properties["url"].value<std::string>();
                auto title = properties["title"].value<std::string>();
                const auto site = LinkHost(url);
                if (site.empty()) {
                    return std::unexpected(
                        "Not shown: give a full http:// or https:// link, with special characters "
                        "percent-encoded and without a user name.");
                }
                if (title.empty()) {
                    title = kScanToOpen;
                }
                if (!display_->ShowLinkQr(url, title, site)) {
                    return std::unexpected(
                        "Not shown: the link is too long for this screen. About 180 characters fit.");
                }
                power_->WakeUp();
                return "The QR code is on the screen. Ask the user to scan it with their phone, and "
                       "do not read the link aloud.";
            });
    }

    // For a new network, by voice while the old one still works.
    void AddWifiTool() {
        McpServer::GetInstance().AddTool(
            "self.system.reconfigure_wifi",
            "Put the device in Wi-Fi setup mode to change its network. The screen then shows the "
            "Wi-Fi QR code, which the user scans with a phone to choose a network: use this when "
            "they ask to open or show the Wi-Fi QR code. It does not share the current network. The "
            "conversation ends at once and the device stays offline until setup is done on the "
            "phone, or for about ten minutes if nobody does it, so first tell the user this and get "
            "a clear yes.",
            PropertyList(), [this](const PropertyList&) -> ToolResult {
                EnterWifiConfigMode();
                return true;
            });
    }

    void InitializeButtons() {
        // Boot button: click to enter WiFi config (during startup) or toggle chat
        boot_button_.OnClick([this]() {
            if (OnlyWakes()) {
                return;
            }
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });

        boot_button_.OnMultipleClick([this]() {
            if (OnlyWakes()) {
                return;
            }
            EnterWifiConfigMode();
        }, 6);

        // Volume Up
        volume_up_button_.OnClick([this]() {
            if (OnlyWakes()) {
                return;
            }
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        volume_up_button_.OnDoubleClick([this]() {
            if (OnlyWakes()) {
                return;
            }
            Application::GetInstance().ToggleChatState();
        });

        volume_up_button_.OnLongPress([this]() {
            if (OnlyWakes()) {
                return;
            }
            GetAudioCodec()->SetOutputVolume(100);
            GetDisplay()->ShowNotification(Lang::Strings::MAX_VOLUME);
        });

        // Volume Down
        volume_down_button_.OnClick([this]() {
            if (OnlyWakes()) {
                return;
            }
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });

        // Wi-Fi setup from outside the case (the BOOT button sits inside it).
        volume_down_button_.OnMultipleClick([this]() {
            if (OnlyWakes()) {
                return;
            }
            EnterWifiConfigMode();
        }, 5);

        volume_down_button_.OnLongPress([this]() {
            if (OnlyWakes()) {
                return;
            }
            GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED);
        });
    }

public:
    OstbXiaozhi3stBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        setup_password_ = true;
        InitializePower();
        InitializeI2c();
        InitializeTouchpad();
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
        GetBacklight()->RestoreBrightness();

        InitializeBattery();
        InitializeWeather();
        InitializeMedia();
        InitializeAlarms();
        InitializeTools();
        KeepPinsInLightSleep();
    }

    Cst816x *GetTouchpad() {
        return cst816d_;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN,
            AUDIO_CODEC_ES8311_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual void StartNetwork() override {
        // Late enough for a recorder on the USB port, which a restart cuts off
        // for a moment.
        ESP_LOGI(TAG, "Last restart: %s", ResetReasonName(esp_reset_reason()));
        WifiBoard::StartNetwork();
    }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        charging = battery_monitor_->IsCharging();
        discharging = !charging;
        level = battery_monitor_->GetBatteryLevel();
        // The status bar asks every second, on the main task.
        if (external_power_.Update(charging, level, battery_monitor_->last_reading_us(),
                                   esp_timer_get_time())) {
            ESP_LOGI(TAG, "Power: %s (charging=%d, level=%d%%)",
                     external_power_.connected() ? "cable" : "battery", charging, level);
            power_->SetOnBattery(!external_power_.charging());
        }
        if (display_->ShowsLinkQr()) {
            power_->WakeUp();  // the screen goes off a minute after the code, not under it
        }
        return true;
    }

    // A conversation, including one the wake word or the server starts, ends
    // the idle cycle.
    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) {
            power_->WakeUp();
        }
        WifiBoard::SetPowerSaveLevel(level);
    }
};

DECLARE_BOARD(OstbXiaozhi3stBoard);
