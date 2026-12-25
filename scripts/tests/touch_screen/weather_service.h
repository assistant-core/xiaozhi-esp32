#pragma once
#include "weather_icons.h"

#include <string>

struct WeatherReading {
    static constexpr int kNextDays = 3;
    struct Day {
        bool valid = false;
        int weekday = 0;
        int high_c = 0;
        int low_c = 0;
        int wmo_code = 0;
    };
    std::string place;
    int temp_c = 0;
    int high_c = 0;
    int low_c = 0;
    bool has_range = false;
    int rain_pct = -1;
    int wmo_code = 0;
    bool is_day = true;
    Day next_days[kNextDays];
};

struct WeatherService {
    enum class Missing { kForecast, kPlace, kCity };
    static WeatherService& GetInstance() {
        static WeatherService service;
        return service;
    }
    void Kick() {}
    std::string GetCity() const { return ""; }
    bool GetReading(WeatherReading*, Missing* missing = nullptr) {
        if (missing != nullptr) {
            *missing = Missing::kPlace;
        }
        return false;
    }
    static weather_icon_t IconFor(int, bool) { return WEATHER_ICON_SUN; }
};
