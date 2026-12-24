#include "weather_service.h"

#include "assets/lang_config.h"
#include "board.h"
#include "settings.h"
#include "vietnam_cities.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>

#define TAG "Weather"

namespace {

constexpr int64_t kMinuteUs = 60LL * 1000 * 1000;
constexpr int64_t kIntervalUs = 60 * kMinuteUs;
constexpr int64_t kStaleUs = 3 * 60 * kMinuteUs;
constexpr int64_t kIpPlaceRefreshUs = 24 * 60 * kMinuteUs;
constexpr int64_t kFirstRetryUs = kMinuteUs;
constexpr int kHttpTimeoutMs = 10000;
constexpr size_t kCityMax = 64;
// A fetch that is due waits for can_fetch; look again this often.
constexpr TickType_t kRecheckTicks = pdMS_TO_TICKS(60 * 1000);

constexpr bool kVietnamese = std::string_view(Lang::CODE).starts_with("vi");
constexpr const char* kLanguage = kVietnamese ? "vi" : "en";

struct JsonDeleter {
    void operator()(cJSON* json) const { cJSON_Delete(json); }
};
using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;

std::string UrlEncode(const std::string& value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : value) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

bool HttpGet(const std::string& url, std::string* body) {
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp();
    http->SetTimeout(kHttpTimeoutMs);
    http->SetHeader("Accept", "application/json");
    if (auto opened = http->Open("GET", url); !opened) {
        ESP_LOGW(TAG, "GET %s: %s", url.c_str(), opened.error().ToString().c_str());
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        ESP_LOGW(TAG, "GET %s: status %d", url.c_str(), status ? *status : -1);
        http->Close();
        return false;
    }
    *body = http->ReadAll();
    http->Close();
    return true;
}

// At most max_bytes of text, without cutting a UTF-8 character in half.
std::string TruncateUtf8(const std::string& text, size_t max_bytes) {
    if (text.size() <= max_bytes) {
        return text;
    }
    size_t end = max_bytes;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
        end--;
    }
    return text.substr(0, end);
}

std::string FormatCoordinate(double value) {
    char text[16];
    snprintf(text, sizeof(text), "%.4f", value);
    return text;
}

// Number index of an array member of daily, such as daily.temperature_2m_max[0].
bool DailyNumber(cJSON* daily, const char* name, int index, int* out) {
    cJSON* values = daily != nullptr ? cJSON_GetObjectItem(daily, name) : nullptr;
    cJSON* value = cJSON_IsArray(values) ? cJSON_GetArrayItem(values, index) : nullptr;
    if (!cJSON_IsNumber(value)) {
        return false;
    }
    *out = static_cast<int>(lround(value->valuedouble));
    return true;
}

// The weekday of "2026-12-24", 0 for Sunday; -1 if it is not a date. From the
// forecast and not the clock: a reading can outlive midnight.
int WeekdayOf(const char* date) {
    int year = 0;
    int month = 0;
    int day = 0;
    if (date == nullptr || sscanf(date, "%d-%d-%d", &year, &month, &day) != 3 || month < 1 ||
        month > 12) {
        return -1;
    }
    static constexpr int kOffsets[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3) {
        year--;
    }
    return (year + year / 4 - year / 100 + year / 400 + kOffsets[month - 1] + day) % 7;
}

bool ParseForecast(const std::string& body, WeatherReading* reading) {
    JsonPtr root(cJSON_Parse(body.c_str()));
    cJSON* current = root ? cJSON_GetObjectItem(root.get(), "current") : nullptr;
    cJSON* temp = current ? cJSON_GetObjectItem(current, "temperature_2m") : nullptr;
    cJSON* code = current ? cJSON_GetObjectItem(current, "weather_code") : nullptr;
    cJSON* is_day = current ? cJSON_GetObjectItem(current, "is_day") : nullptr;
    if (!cJSON_IsNumber(temp) || !cJSON_IsNumber(code)) {
        ESP_LOGW(TAG, "Forecast without current weather");
        return false;
    }
    reading->temp_c = static_cast<int>(lround(temp->valuedouble));
    reading->wmo_code = code->valueint;
    reading->is_day = !cJSON_IsNumber(is_day) || is_day->valueint != 0;

    cJSON* daily = cJSON_GetObjectItem(root.get(), "daily");
    reading->has_range = DailyNumber(daily, "temperature_2m_max", 0, &reading->high_c) &&
                         DailyNumber(daily, "temperature_2m_min", 0, &reading->low_c);
    if (!DailyNumber(daily, "precipitation_probability_max", 0, &reading->rain_pct)) {
        reading->rain_pct = -1;
    }
    cJSON* dates = daily != nullptr ? cJSON_GetObjectItem(daily, "time") : nullptr;
    for (int i = 0; i < WeatherReading::kNextDays; i++) {
        auto& day = reading->next_days[i];
        cJSON* date = cJSON_IsArray(dates) ? cJSON_GetArrayItem(dates, i + 1) : nullptr;
        day.weekday = WeekdayOf(cJSON_IsString(date) ? date->valuestring : nullptr);
        day.valid = day.weekday >= 0 &&
                    DailyNumber(daily, "temperature_2m_max", i + 1, &day.high_c) &&
                    DailyNumber(daily, "temperature_2m_min", i + 1, &day.low_c) &&
                    DailyNumber(daily, "weather_code", i + 1, &day.wmo_code);
    }
    return true;
}

}  // namespace

void WeatherService::Start(Config config) {
    if (task_ != nullptr) {
        return;
    }
    config_ = std::move(config);
    {
        Settings settings("weather");
        std::lock_guard<std::mutex> lock(mutex_);
        city_ = settings.GetString("city");
        place_valid_ = LoadPlace(&place_);
    }
    // TLS needs the stack. It stays in internal RAM: NVS reads run on it.
    xTaskCreate(TaskEntry, "weather", 8192, this, 2, &task_);
}

void WeatherService::Kick() {
    if (task_ != nullptr) {
        xTaskNotifyGive(task_);
    }
}

bool WeatherService::GetReading(WeatherReading* out, Missing* missing) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!reading_valid_ || esp_timer_get_time() - fetched_us_ > kStaleUs) {
        if (missing != nullptr) {
            *missing = missing_;
        }
        return false;
    }
    *out = reading_;
    return true;
}

std::string WeatherService::GetCity() {
    std::lock_guard<std::mutex> lock(mutex_);
    return city_;
}

std::string WeatherService::SetCity(const std::string& city) {
    const VietnamCity* known = FindVietnamCity(city);
    const std::string name = known != nullptr ? known->name : TruncateUtf8(city, kCityMax);
    {
        // The weather task saves places under the same lock, so the place of
        // the old city cannot land after this.
        std::lock_guard<std::mutex> lock(mutex_);
        Settings settings("weather", true);
        settings.EraseKey("place");
        if (name.empty()) {
            settings.EraseKey("city");
        } else {
            settings.SetString("city", name);
        }
        city_ = name;
        generation_++;
        place_valid_ = false;
        relocate_us_ = 0;
        missing_ = Missing::kForecast;
        reading_valid_ = false;
        next_us_ = 0;
        fails_ = 0;
    }
    ESP_LOGI(TAG, "City: %s", name.empty() ? "(by internet address)" : name.c_str());
    if (config_.on_update) {
        config_.on_update();
    }
    Kick();
    return known != nullptr ? name : "";
}

// Kept as "latitude,longitude,name".
bool WeatherService::LoadPlace(Place* place) {
    Settings settings("weather");
    const std::string saved = settings.GetString("place");
    const size_t first = saved.find(',');
    const size_t second = first == std::string::npos ? first : saved.find(',', first + 1);
    if (second == std::string::npos) {
        return false;
    }
    place->latitude = saved.substr(0, first);
    place->longitude = saved.substr(first + 1, second - first - 1);
    place->name = saved.substr(second + 1);
    return true;
}

void WeatherService::SavePlace(const Place& place) {
    const std::string value = place.latitude + "," + place.longitude + "," + place.name;
    Settings settings("weather", true);
    if (settings.GetString("place") != value) {
        settings.SetString("place", value);
    }
}

weather_icon_t WeatherService::IconFor(int wmo_code, bool is_day) {
    switch (wmo_code) {
    case 0:
        return is_day ? WEATHER_ICON_SUN : WEATHER_ICON_MOON;
    case 1:
        return is_day ? WEATHER_ICON_SUN_SMALL_CLOUD : WEATHER_ICON_MOON;
    case 2:
        return is_day ? WEATHER_ICON_SUN_CLOUD : WEATHER_ICON_CLOUD;
    case 45:
    case 48:
        return WEATHER_ICON_FOG;
    case 51: case 53: case 55: case 56: case 57:  // drizzle
    case 61: case 63: case 66: case 67:           // rain, freezing rain
        return WEATHER_ICON_RAIN;
    case 65:
    case 82:
        return WEATHER_ICON_HEAVY_RAIN;
    case 80:
    case 81:
        return is_day ? WEATHER_ICON_SUN_RAIN : WEATHER_ICON_RAIN;
    case 71: case 73: case 75: case 77: case 85: case 86:
        return WEATHER_ICON_SNOW;
    case 95:
    case 96:
    case 99:
        return WEATHER_ICON_THUNDER;
    default:  // 3 overcast, and any code WMO adds later
        return WEATHER_ICON_CLOUD;
    }
}

void WeatherService::TaskEntry(void* arg) {
    static_cast<WeatherService*>(arg)->Run();
}

void WeatherService::Run() {
    while (true) {
        const int64_t now = esp_timer_get_time();
        int64_t next;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            next = next_us_;
        }
        TickType_t wait = kRecheckTicks;
        if (now >= next) {
            if (config_.can_fetch && config_.can_fetch()) {
                Cycle();
                continue;
            }
        } else {
            const TickType_t until_due = pdMS_TO_TICKS((next - now) / 1000) + 1;
            wait = until_due < wait ? until_due : wait;
        }
        ulTaskNotifyTake(pdTRUE, wait);
    }
}

void WeatherService::Cycle() {
    const int64_t now = esp_timer_get_time();
    Place place;
    bool have_place;
    bool locate;
    uint32_t generation;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        generation = generation_;
        place = place_;
        have_place = place_valid_;
        locate = !have_place || (city_.empty() && now >= relocate_us_);
    }

    if (locate) {
        Place found;
        bool not_found = false;
        const bool located = Locate(&found, &not_found);
        if (!located && !have_place) {
            Fail(generation, not_found           ? Missing::kCity
                             : GetCity().empty() ? Missing::kPlace
                                                 : Missing::kForecast);
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) {
            return;  // the city changed meanwhile: look the new one up now
        }
        if (located) {
            place = found;
            place_ = found;
            place_valid_ = true;
            missing_ = Missing::kForecast;
            relocate_us_ = now + kIpPlaceRefreshUs;
            SavePlace(found);
        } else {
            ESP_LOGW(TAG, "No place by internet address: still %s", place.name.c_str());
            relocate_us_ = now + kIntervalUs;
        }
    }

    // A conversation may have started while locating: leave the forecast for
    // when the device is idle again. next_us_ is still due.
    if (config_.can_fetch && !config_.can_fetch()) {
        return;
    }

    WeatherReading reading;
    if (!FetchForecast(place, &reading)) {
        Fail(generation, Missing::kForecast);
        return;
    }
    reading.place = place.name;
    ESP_LOGI(TAG, "%s: %d C, code %d, %d..%d C, rain %d%%", place.name.c_str(), reading.temp_c,
             reading.wmo_code, reading.low_c, reading.high_c, reading.rain_pct);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) {
            return;  // the city changed meanwhile: this reading is for the old one
        }
        reading_ = reading;
        reading_valid_ = true;
        fetched_us_ = now;
        fails_ = 0;
        next_us_ = now + kIntervalUs;
    }
    if (config_.on_update) {
        config_.on_update();
    }
}

void WeatherService::Fail(uint32_t generation, Missing missing) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (generation != generation_) {
            return;  // the city changed meanwhile: look the new one up now
        }
        missing_ = missing;
        fails_++;
        int64_t delay = kIntervalUs;
        // An unknown city stays unknown until the owner changes it.
        if (missing != Missing::kCity && fails_ <= 8) {
            const int64_t backoff = kFirstRetryUs << (fails_ - 1);
            delay = backoff < delay ? backoff : delay;
        }
        next_us_ = esp_timer_get_time() + delay;
        ESP_LOGW(TAG, "Fetch failed (%d in a row), next try in %lld min", fails_,
                 delay / kMinuteUs);
    }
    if (config_.on_update) {
        config_.on_update();  // the weather page says what is missing
    }
}

bool WeatherService::Locate(Place* place, bool* not_found) {
    const std::string city = GetCity();
    if (!city.empty()) {
        return LocateCity(city, place, not_found);
    }
    return LocateByIp(place);
}

bool WeatherService::LocateCity(const std::string& city, Place* place, bool* not_found) {
    if (const VietnamCity* known = FindVietnamCity(city)) {
        *place = Place{known->name, known->latitude, known->longitude};
        return true;
    }
    std::string body;
    const std::string url = "https://geocoding-api.open-meteo.com/v1/search?name=" +
                            UrlEncode(city) + "&count=1&format=json&language=" + kLanguage;
    if (!HttpGet(url, &body)) {
        return false;
    }
    JsonPtr root(cJSON_Parse(body.c_str()));
    cJSON* results = root ? cJSON_GetObjectItem(root.get(), "results") : nullptr;
    cJSON* first = cJSON_IsArray(results) ? cJSON_GetArrayItem(results, 0) : nullptr;
    cJSON* name = first ? cJSON_GetObjectItem(first, "name") : nullptr;
    cJSON* latitude = first ? cJSON_GetObjectItem(first, "latitude") : nullptr;
    cJSON* longitude = first ? cJSON_GetObjectItem(first, "longitude") : nullptr;
    cJSON* code = first ? cJSON_GetObjectItem(first, "country_code") : nullptr;
    cJSON* country = first ? cJSON_GetObjectItem(first, "country") : nullptr;
    if (!cJSON_IsString(name) || !cJSON_IsNumber(latitude) || !cJSON_IsNumber(longitude)) {
        ESP_LOGW(TAG, "City not found: %s", city.c_str());
        *not_found = root != nullptr;
        return false;
    }
    place->name = name->valuestring;
    // Abroad with the country, so a namesake shows as one.
    if (cJSON_IsString(code) && strcmp(code->valuestring, "VN") != 0 && cJSON_IsString(country)) {
        place->name += std::string(", ") + country->valuestring;
    }
    place->latitude = FormatCoordinate(latitude->valuedouble);
    place->longitude = FormatCoordinate(longitude->valuedouble);
    return true;
}

// ipinfo.io gives the coordinates and an English city name. Open-Meteo
// geocoding then names the city in the UI language ("Thành phố Hồ Chí Minh"),
// if it finds a place of that name in the same country.
bool WeatherService::LocateByIp(Place* place) {
    std::string body;
    if (!HttpGet("https://ipinfo.io/json", &body)) {
        return false;
    }
    JsonPtr root(cJSON_Parse(body.c_str()));
    cJSON* loc = root ? cJSON_GetObjectItem(root.get(), "loc") : nullptr;
    cJSON* city = root ? cJSON_GetObjectItem(root.get(), "city") : nullptr;
    cJSON* country = root ? cJSON_GetObjectItem(root.get(), "country") : nullptr;
    if (!cJSON_IsString(loc) || !cJSON_IsString(city)) {
        ESP_LOGW(TAG, "No location for this internet address");  // e.g. a private address
        return false;
    }
    const std::string_view loc_text(loc->valuestring);
    const size_t comma = loc_text.find(',');
    if (comma == std::string_view::npos) {
        return false;
    }
    place->latitude = std::string(loc_text.substr(0, comma));
    place->longitude = std::string(loc_text.substr(comma + 1));
    place->name = city->valuestring;

    const std::string url = "https://geocoding-api.open-meteo.com/v1/search?name=" +
                            UrlEncode(place->name) + "&count=1&format=json&language=" + kLanguage;
    if (HttpGet(url, &body)) {
        JsonPtr names(cJSON_Parse(body.c_str()));
        cJSON* results = names ? cJSON_GetObjectItem(names.get(), "results") : nullptr;
        cJSON* first = cJSON_IsArray(results) ? cJSON_GetArrayItem(results, 0) : nullptr;
        cJSON* name = first ? cJSON_GetObjectItem(first, "name") : nullptr;
        cJSON* code = first ? cJSON_GetObjectItem(first, "country_code") : nullptr;
        if (cJSON_IsString(name) && cJSON_IsString(code) && cJSON_IsString(country) &&
            strcmp(code->valuestring, country->valuestring) == 0) {
            place->name = name->valuestring;
        }
    }
    return true;
}

bool WeatherService::FetchForecast(const Place& place, WeatherReading* reading) {
    std::string body;
    const std::string url = "https://api.open-meteo.com/v1/forecast?latitude=" + place.latitude +
                            "&longitude=" + place.longitude +
                            "&current=temperature_2m,weather_code,is_day"
                            "&daily=temperature_2m_max,temperature_2m_min,"
                            "precipitation_probability_max,weather_code"
                            "&forecast_days=" +
                            std::to_string(1 + WeatherReading::kNextDays) + "&timezone=auto";
    return HttpGet(url, &body) && ParseForecast(body, reading);
}
