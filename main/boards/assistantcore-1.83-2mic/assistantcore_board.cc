#include "adc_battery_monitor.h"
#include "alarm_service.h"
#include "application.h"
#include "assets/lang_config.h"
#include "assistantcore_lcd_display.h"
#include "button.h"
#include "codecs/box_audio_codec.h"
#include "config.h"
#include "external_power.h"
#include "idle_power_manager.h"
#include "mcp_server.h"
#include "settings.h"
#include "wifi_board.h"

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/rtc_io.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>

#include <memory>

#define TAG "AssistantCoreBoard"

typedef struct {
    uint8_t cmd;
    uint8_t data[16];
    uint8_t data_bytes;
    uint16_t delay_ms;
} lcd_init_cmd_t;

static const lcd_init_cmd_t nv3030b_init_cmds[] = {
    {0x36, {0x00}, 1, 0},
    {0xfd, {0x06, 0x08}, 2, 0},
    {0x61, {0x07, 0x04}, 2, 0},
    {0x62, {0x00, 0x44, 0x45}, 3, 0},
    {0x63, {0x41, 0x07, 0x12, 0x12}, 4, 0},
    {0x64, {0x37}, 1, 0},
    {0x65, {0x09, 0x10, 0x21}, 3, 0},
    {0x66, {0x09, 0x10, 0x21}, 3, 0},
    {0x67, {0x21, 0x40}, 2, 0},
    {0x68, {0x90, 0x4c, 0x50, 0x70}, 4, 0},
    {0xb1, {0x0F, 0x02, 0x01}, 3, 0},
    {0xB4, {0x01}, 1, 0},
    {0xB5, {0x02, 0x02, 0x0a, 0x14}, 4, 0},
    {0xB6, {0x04, 0x01, 0x9f, 0x00, 0x02}, 5, 0},
    {0xdf, {0x11}, 1, 0},
    {0xE2, {0x03, 0x00, 0x00, 0x30, 0x33, 0x3f}, 6, 0},
    {0xE5, {0x3f, 0x33, 0x30, 0x00, 0x00, 0x03}, 6, 0},
    {0xE1, {0x05, 0x67}, 2, 0},
    {0xE4, {0x67, 0x06}, 2, 0},
    {0xE0, {0x05, 0x06, 0x0A, 0x0C, 0x0B, 0x0B, 0x13, 0x19}, 8, 0},
    {0xE3, {0x18, 0x13, 0x0D, 0x09, 0x0B, 0x0B, 0x05, 0x06}, 8, 0},
    {0xE6, {0x00, 0xff}, 2, 0},
    {0xE7, {0x01, 0x04, 0x03, 0x03, 0x00, 0x12}, 6, 0},
    {0xE8, {0x00, 0x70, 0x00}, 3, 0},
    {0xEc, {0x52}, 1, 0},
    {0xF1, {0x01, 0x01, 0x02}, 3, 0},
    {0xF6, {0x01, 0x30, 0x00, 0x00}, 4, 0},
    {0xfd, {0xfa, 0xfc}, 2, 0},
    {0x3a, {0x55}, 1, 0}, // RGB565
    {0x35, {0x00}, 1, 0},
    {0x21, {0}, 0, 0}, // Invert
    {0x11, {0}, 0, 120}, // Sleep Out
    {0x29, {0}, 0, 10} // Display On
};

class AssistantCoreBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Button boot_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    AssistantCoreLcdDisplay* display_;
    std::unique_ptr<AdcBatteryMonitor> battery_monitor_;
    ExternalPower external_power_;  // main task only
    std::unique_ptr<IdlePowerManager> power_;
    esp_lcd_panel_handle_t panel_ = nullptr;

    // GPIO21 drives the power latch: high keeps the board powered, low lets
    // the power key's circuit cut it.
    static void InitializePowerLatch() {
        // An older firmware held the pin low through deep sleep, and the hold
        // survives the reset.
        rtc_gpio_hold_dis(POWER_LATCH_PIN);
        rtc_gpio_init(POWER_LATCH_PIN);
        rtc_gpio_set_direction(POWER_LATCH_PIN, RTC_GPIO_MODE_OUTPUT_ONLY);
        rtc_gpio_set_level(POWER_LATCH_PIN, 1);
    }

    // Releases the latch. On battery the board is off before this returns.
    // On USB it keeps running, so the latch is taken back: it must hold the
    // power when the cable comes out.
    static void PowerOff() {
        rtc_gpio_set_level(POWER_LATCH_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(1000));
        rtc_gpio_set_level(POWER_LATCH_PIN, 1);
    }

    // Screen off after 1 min idle, power off after 5 min. The power key turns
    // the board back on. A board on USB cannot power off; it stays in standby
    // (wake word off, CPU down-clocked) and a key wakes it. So does a board
    // with a timer or an alarm set, until it has rung.
    void InitializePower() {
        InitializePowerLatch();
        power_ = std::make_unique<IdlePowerManager>(IdlePowerManager::Config{
            .screen_off_seconds = 60,
            .standby_seconds = 5 * 60,
            .power_off = PowerOff,
            .hold_power = []() { return AlarmService::GetInstance().HasPending(); },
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

        // SPI panel IO config
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 0;
        io_config.pclk_hz = 80 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        // NV3030B panel config (ST7789-compatible)
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel_));

        // Manually reset the panel
        gpio_set_direction(DISPLAY_RST_PIN, GPIO_MODE_OUTPUT);
        gpio_set_level(DISPLAY_RST_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(DISPLAY_RST_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(120));

        // Send NV3030B custom commands
        for (int i = 0; i < sizeof(nv3030b_init_cmds)/sizeof(lcd_init_cmd_t); i++) {
            esp_lcd_panel_io_tx_param(panel_io, nv3030b_init_cmds[i].cmd, nv3030b_init_cmds[i].data, nv3030b_init_cmds[i].data_bytes);
            if (nv3030b_init_cmds[i].delay_ms > 0) {
                vTaskDelay(pdMS_TO_TICKS(nv3030b_init_cmds[i].delay_ms));
            }
        }

        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));

        display_ = new AssistantCoreLcdDisplay(panel_io, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                     DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                     DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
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
            .on_change = nullptr,
        });
        // An update at night restarts the board: not on battery, and not just
        // before an alarm.
        Application::GetInstance().SetBackgroundUpdateGuard([this]() {
            return external_power_.connected() && !AlarmService::GetInstance().DueWithin(15 * 60);
        });
    }

    // For a new network, by voice while the old one still works.
    void InitializeSystemTools() {
        McpServer::GetInstance().AddTool(
            "self.system.reconfigure_wifi",
            "Put the device in Wi-Fi setup mode to change its network. The conversation ends at "
            "once and the device stays offline until setup is done on a phone, so first tell the "
            "user this and get a clear yes.",
            PropertyList(), [this](const PropertyList&) -> ReturnValue {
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

        // Wi-Fi setup at any time, as on the 2.0" Touch: BOOT opens it only
        // while the board starts.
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
    AssistantCoreBoard() :
        boot_button_(BOOT_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        InitializePower();
        InitializeI2c();
        InitializeSpi();
        InitializeDisplay();
        InitializeButtons();
        GetBacklight()->RestoreBrightness();

        InitializeBattery();
        InitializeAlarms();
        InitializeSystemTools();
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

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        charging = battery_monitor_->IsCharging();
        discharging = !charging;
        level = battery_monitor_->GetBatteryLevel();
        // The status bar asks every second, on the main task.
        if (external_power_.Update(charging, level, battery_monitor_->last_reading_us(),
                                   esp_timer_get_time())) {
            ESP_LOGI(TAG, "Power: %s (charging=%d, level=%d%%)",
                     external_power_.connected() ? "cable" : "battery", charging, level);
            power_->SetOnBattery(!external_power_.connected());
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

DECLARE_BOARD(AssistantCoreBoard);
