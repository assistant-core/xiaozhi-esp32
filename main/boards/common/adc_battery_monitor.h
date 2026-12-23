#ifndef ADC_BATTERY_MONITOR_H
#define ADC_BATTERY_MONITOR_H

#include <functional>
#include <driver/gpio.h>
#include <adc_battery_estimation.h>
#include <esp_timer.h>

class AdcBatteryMonitor {
public:
    // charging_active_low: the pin is a charger's open-drain status output
    // (pulled up, low while charging) instead of a high-while-charging signal.
    AdcBatteryMonitor(adc_unit_t adc_unit, adc_channel_t adc_channel, float upper_resistor, float lower_resistor, gpio_num_t charging_pin = GPIO_NUM_NC, bool charging_active_low = false);
    ~AdcBatteryMonitor();

    bool IsCharging();
    bool IsDischarging();
    uint8_t GetBatteryLevel();
    // The last GetBatteryLevel() that read the ADC, in esp_timer time, or 0 for
    // none yet: until then the level is a placeholder.
    int64_t last_reading_us() const { return last_reading_us_; }

    void OnChargingStatusChanged(std::function<void(bool)> callback);

private:
    gpio_num_t charging_pin_;
    bool charging_active_low_;
    adc_battery_estimation_handle_t adc_battery_estimation_handle_ = nullptr;
    esp_timer_handle_t timer_handle_ = nullptr;
    bool is_charging_ = false;
    uint8_t last_level_ = 100;  // the last good reading
    int64_t last_reading_us_ = 0;
    std::function<void(bool)> on_charging_status_changed_;

    void CheckBatteryStatus();
    bool ReadChargingPin() const;
};

#endif // ADC_BATTERY_MONITOR_H
