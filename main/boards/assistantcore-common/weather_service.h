#ifndef WEATHER_SERVICE_H
#define WEATHER_SERVICE_H

#include "weather_icons.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

// The weather now and in the next days, for the idle clock and the weather
// page, from Open-Meteo (CC BY 4.0, no key).
//
// The place is a city the owner set (from the list in vietnam_cities.h, or else
// looked up with Open-Meteo geocoding) or, with no city set, the device's
// internet address (ipinfo.io), refreshed once a day. The last place found is
// kept in NVS and stands in when the lookup fails. With no place at all there
// is no weather: another city's would pass for the right one. The forecast is
// fetched once an hour; a failure retries after 1, 2, 4 ... minutes, up to the
// hour. A reading older than three hours is not shown.
//
// Fetches run on their own task, and only when can_fetch says so: the board
// passes "screen on and idle", so a screen nobody sees costs no TLS
// handshake at 40 MHz, and a conversation is never slowed. Kick() asks for a
// fetch now if one is due, for when the clock comes back into view.
struct WeatherReading {
    static constexpr int kNextDays = 3;
    struct Day {
        bool valid = false;
        int weekday = 0;  // 0 is Sunday
        int high_c = 0;
        int low_c = 0;
        int wmo_code = 0;
    };

    std::string place;  // as Open-Meteo names it, in the UI language
    int temp_c = 0;     // rounded
    int high_c = 0;
    int low_c = 0;
    bool has_range = false;
    int rain_pct = -1;  // today's highest chance of rain, -1 if unknown
    int wmo_code = 0;
    bool is_day = true;
    Day next_days[kNextDays];  // from tomorrow on
};

class WeatherService {
public:
    struct Config {
        std::function<bool()> can_fetch;
        std::function<void()> on_update;  // called from the weather task
    };

    static WeatherService& GetInstance() {
        static WeatherService instance;
        return instance;
    }

    WeatherService(const WeatherService&) = delete;
    WeatherService& operator=(const WeatherService&) = delete;

    void Start(Config config);
    void Kick();

    enum class Missing {
        kForecast,  // not fetched yet, or the fetch failed
        kPlace,     // no city set, and the internet address gave no place
        kCity,      // no place has the name the owner set
    };

    // False with no reading, or one too old to show; missing then says why.
    bool GetReading(WeatherReading* out, Missing* missing = nullptr);

    // The city the owner set, or "" to locate by internet address. SetCity
    // returns the name of the city if it is on the list; any other is looked
    // up later, on the weather task.
    std::string GetCity();
    std::string SetCity(const std::string& city);

    static weather_icon_t IconFor(int wmo_code, bool is_day);

private:
    WeatherService() = default;

    struct Place {
        std::string name;
        std::string latitude;
        std::string longitude;
    };

    Config config_;
    TaskHandle_t task_ = nullptr;

    std::mutex mutex_;  // guards everything below
    std::string city_;
    uint32_t generation_ = 0;  // bumped when the city changes
    bool place_valid_ = false;
    Place place_;
    int64_t relocate_us_ = 0;  // when to look the internet address up again
    Missing missing_ = Missing::kForecast;
    bool reading_valid_ = false;
    WeatherReading reading_;
    int64_t fetched_us_ = 0;
    int64_t next_us_ = 0;
    int fails_ = 0;

    static void TaskEntry(void* arg);
    void Run();
    void Cycle();
    bool Locate(Place* place, bool* not_found);
    bool LocateCity(const std::string& city, Place* place, bool* not_found);
    bool LocateByIp(Place* place);
    bool FetchForecast(const Place& place, WeatherReading* reading);
    void Fail(uint32_t generation, Missing missing);
    static bool LoadPlace(Place* place);
    static void SavePlace(const Place& place);
};

#endif  // WEATHER_SERVICE_H
