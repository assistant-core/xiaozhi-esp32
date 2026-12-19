#include "assistantcore_lcd_display.h"

#include <esp_lcd_panel_interface.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "AssistantCoreLcd"

namespace {

// MIPI DCS commands, for panel drivers that do not implement disp_sleep
// (the nv3023 driver of the 2.0" Touch).
constexpr int kDcsSleepIn = 0x10;
constexpr int kDcsSleepOut = 0x11;
// Wait after Sleep Out: 120 ms by the DCS spec, 200 ms in the NV3030B init
// sequence of the 2.0" Touch.
constexpr int kSleepOutSettleMs = 200;

// esp_lcd_panel_disp_sleep logs an error for a driver without disp_sleep, so
// check for it here and send the DCS command instead.
esp_err_t SetPanelSleep(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io, bool sleep) {
    if (panel->disp_sleep != nullptr) {
        return esp_lcd_panel_disp_sleep(panel, sleep);
    }
    esp_err_t err = esp_lcd_panel_io_tx_param(io, sleep ? kDcsSleepIn : kDcsSleepOut, nullptr, 0);
    if (!sleep) {
        vTaskDelay(pdMS_TO_TICKS(kSleepOutSettleMs));
    }
    return err;
}

}  // namespace

void AssistantCoreLcdDisplay::SetPowerSaveMode(bool on) {
    if (on) {
        // Like the stock power save: the last reply goes, so the screen wakes
        // to an idle face (or the 2.0" Touch's idle clock).
        SetChatMessage("system", "");
    }
    DisplayLockGuard lock(this);
    if (on == panel_asleep_) {
        return;
    }
    if (on) {
        if (gif_controller_ && gif_controller_->IsPlaying()) {
            gif_controller_->Pause();
            power_save_paused_gif_ = true;
        }
        SleepPanel();
    } else {
        WakePanel();
        if (power_save_paused_gif_ && gif_controller_ && !gif_controller_->IsPlaying()) {
            gif_controller_->Resume();
        }
        power_save_paused_gif_ = false;
        // The panel keeps its memory through Sleep In, but a full repaint is
        // the only way to be sure the first frame matches LVGL's state.
        lv_obj_invalidate(lv_screen_active());
    }
}

// Called under the display lock, so no flush is in flight.
void AssistantCoreLcdDisplay::SleepPanel() {
    esp_err_t err = esp_lcd_panel_disp_on_off(panel_, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Panel display off failed: %s", esp_err_to_name(err));
    }
    err = SetPanelSleep(panel_, panel_io_, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Panel sleep in failed: %s", esp_err_to_name(err));
    }
    panel_asleep_ = true;
    ESP_LOGI(TAG, "Panel asleep");
}

void AssistantCoreLcdDisplay::WakePanel() {
    esp_err_t err = SetPanelSleep(panel_, panel_io_, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Panel sleep out failed: %s", esp_err_to_name(err));
    }
    err = esp_lcd_panel_disp_on_off(panel_, true);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Panel display on failed: %s", esp_err_to_name(err));
    }
    panel_asleep_ = false;
    ESP_LOGI(TAG, "Panel awake");
}
