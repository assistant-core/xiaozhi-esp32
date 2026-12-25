"""Run the weather service on the host with a fake network, clock and NVS."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SHARED = ROOT / "main/boards/assistantcore-common"
CJSON = ROOT / "managed_components/espressif__cjson/cJSON"

STUBS = r'''
#include <cJSON.h>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
#define ESP_LOGI(...) ((void)TAG)
#define ESP_LOGW(...) ((void)TAG)
int64_t now_us = 5000000;
int64_t esp_timer_get_time() { return now_us; }
using TaskHandle_t = int*;
using TickType_t = uint32_t;
#define pdMS_TO_TICKS(x) (x)
constexpr int pdTRUE = 1;
int task;
void xTaskCreate(void (*)(void*), const char*, int, void*, int, TaskHandle_t* out) { *out = &task; }
void xTaskNotifyGive(TaskHandle_t) {}
void ulTaskNotifyTake(int, TickType_t) {}
namespace Lang { constexpr const char* CODE = "vi-VN"; }
enum weather_icon_t { WEATHER_ICON_SUN, WEATHER_ICON_MOON, WEATHER_ICON_SUN_SMALL_CLOUD,
    WEATHER_ICON_SUN_CLOUD, WEATHER_ICON_CLOUD, WEATHER_ICON_FOG, WEATHER_ICON_RAIN,
    WEATHER_ICON_HEAVY_RAIN, WEATHER_ICON_SUN_RAIN, WEATHER_ICON_SNOW, WEATHER_ICON_THUNDER };
std::map<std::string, std::string> nvs;
int nvs_writes = 0;
struct Settings {
    Settings(const char*, bool = false) {}
    std::string GetString(const char* key) { return nvs.contains(key) ? nvs[key] : ""; }
    void SetString(const char* key, const std::string& value) { nvs[key] = value; nvs_writes++; }
    void EraseKey(const char* key) { nvs.erase(key); }
};
// What each service answers; "" is a 429.
std::string by_ip, geocoded;
bool forecast_up = true;
std::function<void()> during_lookup;
int ip_calls = 0, geo_calls = 0;
std::string forecast_url;
struct Error { std::string ToString() const { return "error"; } };
struct Http {
    std::string body;
    void SetTimeout(int) {}
    void SetHeader(const char*, const char*) {}
    std::expected<void, Error> Open(const char*, const std::string& url) {
        if (url.starts_with("https://ipinfo.io/")) { ip_calls++; body = by_ip;
            if (during_lookup) during_lookup(); }
        else if (url.starts_with("https://geocoding-api")) { geo_calls++; body = geocoded; }
        else { forecast_url = url; body = forecast_up ?
            R"({"current":{"temperature_2m":30.4,"weather_code":1,"is_day":1}})" : ""; }
        return {};
    }
    std::expected<int, Error> GetStatusCode() { return body.empty() ? 429 : 200; }
    std::string ReadAll() { return body; }
    void Close() {}
};
struct Network { std::unique_ptr<Http> CreateHttp() { return std::make_unique<Http>(); } };
struct Board { Network network;
    static Board& GetInstance() { static Board b; return b; }
    Network* GetNetwork() { return &network; } };
#define private public
'''

CITIES = r'''
void Is(const char* said, const char* name) {
    const VietnamCity* city = FindVietnamCity(said);
    if ((city == nullptr) != (name == nullptr) || (city && std::string(city->name) != name)) {
        fprintf(stderr, "%s: %s\n", said, city ? city->name : "none");
        _Exit(1);
    }
}
int main() {
    for (const char* said : {"Hồ Chí Minh", "Thành phố Hồ Chí Minh", "TP HCM", "TP.HCM", "tphcm",
                             "HCM", "Sài Gòn", "sai gon", "SÀI GÒN", "Saigon", "Ho Chi Minh City",
                             "Quận 7, TP. Hồ Chí Minh", "Sa\u0300i Go\u0300n"}) {
        Is(said, "Thành phố Hồ Chí Minh");
    }
    Is("Hanoi", "Hà Nội"); Is("Hoa Lư", "Ninh Bình"); Is("Hà Nội, Việt Nam", "Hà Nội"); Is("ÐÀ LẠT", "Đà Lạt");
    Is("tỉnh Bình Dương", "Bình Dương"); Is("Thừa Thiên Huế", "Huế"); Is("Đắc Lắc", "Đắk Lắk");
    Is("Bà Rịa - Vũng Tàu", "Bà Rịa"); Is("Thành phố Vinh", "Vinh"); Is("Vĩnh Long", "Vĩnh Long");
    Is("Quy Nhơn", "Quy Nhơn"); Is("Hạ Long", "Hạ Long"); Is("Qui Nhơn", "Quy Nhơn");
    Is("", nullptr); Is(" , ,", nullptr); Is("Tokyo", nullptr); Is("Thành phố", nullptr);
    Is("TP", nullptr); Is("東京", nullptr); Is("\xE1\xBA", nullptr); Is("\xFF\xC3", nullptr);
    // Every name finds its own row, and every place is in Vietnam.
    for (const auto& city : kCities) {
        CHECK(FindVietnamCity(city.name) == &city);
        const double lat = atof(city.latitude), lon = atof(city.longitude);
        CHECK(lat > 8.5 && lat < 23.4 && lon > 102.1 && lon < 109.5);
    }
}
'''

PLACES = r'''
using Missing = WeatherService::Missing;
constexpr int64_t kMin = 60LL * 1000 * 1000;
constexpr const char* kIpHcm = R"({"city":"Quận Bảy","country":"VN","loc":"10.7118,106.7364"})";
constexpr const char* kIpDaNang = R"({"city":"Da Nang","country":"VN","loc":"16.0678,108.2208"})";
int updates = 0;
bool idle = true;
std::unique_ptr<WeatherService> weather;
void Boot() {
    weather.reset(new WeatherService());
    weather->Start({.can_fetch = [] { return idle; }, .on_update = [] { updates++; }});
}
void Pass(int64_t minutes) {  // the task, a look a minute
    for (int64_t i = 0; i <= minutes; i++) {
        if (now_us >= weather->next_us_ && idle) weather->Cycle();
        if (i < minutes) now_us += kMin;
    }
}
std::string Shown() {
    WeatherReading reading; Missing missing{};
    if (weather->GetReading(&reading, &missing)) return reading.place;
    return missing == Missing::kPlace ? "?place" : missing == Missing::kCity ? "?city" : "?forecast";
}
int main() {
    // The rate limit from the first boot: no city, never another city's weather.
    Boot();
    CHECK(Shown() == "?forecast");
    Pass(0);
    CHECK(Shown() == "?place" && updates == 1 && forecast_url.empty() && ip_calls == 1);
    Pass(7);  // again after 1, 2 and 4 minutes, not after an hour
    CHECK(ip_calls == 4);
    // It answers again: the place shows, and is kept.
    by_ip = kIpHcm;
    Pass(8);
    CHECK(Shown() == "Quận Bảy" && forecast_url.find("latitude=10.7118&longitude=106.7364") != std::string::npos);
    CHECK(nvs["place"] == "10.7118,106.7364,Quận Bảy");
    // A day later the lookup fails: the last place stays, and is tried each hour.
    by_ip = "";
    ip_calls = 0;
    Pass(24 * 60);
    CHECK(Shown() == "Quận Bảy" && ip_calls == 1);
    Pass(60);
    CHECK(Shown() == "Quận Bảy" && ip_calls == 2);
    // So does a restart, with one write for all of it.
    Boot();
    Pass(0);
    CHECK(Shown() == "Quận Bảy" && nvs_writes == 1);
    // The unit moved: the next lookup that works wins.
    by_ip = kIpDaNang;
    Pass(60);
    CHECK(Shown() == "Da Nang" && nvs["place"].starts_with("16.0678,"));

    // A city from the list needs no lookup, and outlives a restart.
    ip_calls = geo_calls = 0;
    CHECK(weather->SetCity("sài gòn") == "Thành phố Hồ Chí Minh" && Shown() == "?forecast");
    CHECK(!nvs.contains("place") && nvs["city"] == "Thành phố Hồ Chí Minh");
    Pass(0);
    CHECK(Shown() == "Thành phố Hồ Chí Minh" && forecast_url.find("latitude=10.8230&") != std::string::npos);
    Boot();
    Pass(48 * 60);
    CHECK(Shown() == "Thành phố Hồ Chí Minh" && ip_calls == 0 && geo_calls == 0);
    // An older firmware saved the words as said, and no place.
    nvs = {{"city", "Sài Gòn"}};
    Boot();
    Pass(0);
    CHECK(Shown() == "Thành phố Hồ Chí Minh" && geo_calls == 0);

    // Any other city is looked up once; abroad it shows the country.
    geocoded = R"({"results":[{"name":"Tokyo","latitude":35.6895,"longitude":139.69171,"country_code":"JP","country":"Nhật Bản"}]})";
    CHECK(weather->SetCity("Tokyo").empty());
    Pass(0);
    CHECK(Shown() == "Tokyo, Nhật Bản" && geo_calls == 1 && nvs["city"] == "Tokyo");
    geocoded = "";
    Boot();
    Pass(0);
    CHECK(Shown() == "Tokyo, Nhật Bản" && geo_calls == 1);
    // A name nothing has: said so, asked again each hour. A dead geocoder is not that.
    geocoded = R"({"generationtime_ms":0.1})";
    weather->SetCity("Abcxyz");
    geo_calls = 0;
    Pass(30);
    CHECK(Shown() == "?city" && geo_calls == 1);
    geocoded = "";
    weather->SetCity("Abcxyz");
    Pass(0);
    CHECK(Shown() == "?forecast");

    // Back to the internet address, with the lookup down: the city is gone.
    by_ip = "";
    CHECK(weather->SetCity("").empty() && !nvs.contains("city"));
    Pass(0);
    CHECK(Shown() == "?place");
    // A city set while a lookup runs wins over its result.
    by_ip = kIpHcm;
    weather->SetCity("");
    during_lookup = [] { during_lookup = nullptr; weather->SetCity("Đà Nẵng"); };
    Pass(0);
    CHECK(!nvs.contains("place") && Shown() == "?forecast");
    Pass(0);
    CHECK(Shown() == "Đà Nẵng" && nvs["place"].starts_with("16.0678,"));
    // So does one set while a lookup fails: it is due now, with no backoff.
    by_ip = "";
    weather->SetCity("");
    during_lookup = [] { during_lookup = nullptr; weather->SetCity("Huế"); };
    Pass(0);
    CHECK(weather->next_us_ == 0 && weather->fails_ == 0);
    by_ip = kIpHcm;
    // A long name is cut between characters.
    std::string longest;
    for (int i = 0; i < 21; i++) longest += "ộ";  // 3 bytes each
    weather->SetCity(longest + "ộ");              // the 22nd would end at byte 66
    CHECK(weather->GetCity() == longest);
    weather->SetCity(std::string(64, 'a') + "ộ");
    CHECK(weather->GetCity() == std::string(64, 'a'));
    // A conversation starts while locating: the place is kept, the forecast waits.
    weather->SetCity("");
    forecast_url.clear();
    during_lookup = [] { during_lookup = nullptr; idle = false; };
    Pass(0);
    CHECK(forecast_url.empty() && nvs["place"].starts_with("10.7118,"));
    idle = true;
    ip_calls = 0;
    Pass(0);
    CHECK(Shown() == "Quận Bảy" && ip_calls == 0);
    // The forecast is down: an old reading goes away after three hours.
    forecast_up = false;
    Pass(4 * 60);
    CHECK(Shown() == "?forecast");
}
'''


FORECAST = r'''
int main() {
    // An answer of api.open-meteo.com, 2026-12-24, shortened.
    const std::string body = R"({"current":{"temperature_2m":30.7,"weather_code":0,"is_day":1},
        "daily":{"time":["2026-12-24","2026-12-25","2026-12-26","2026-12-27"],
        "temperature_2m_max":[34.6,35.9,34.4,32.2],"temperature_2m_min":[25.1,25.9,25.3,23.6],
        "precipitation_probability_max":[20,98,94,8],"weather_code":[51,53,80,2]}})";
    WeatherReading r;
    CHECK(ParseForecast(body, &r));
    CHECK(r.temp_c == 31 && r.is_day && r.has_range && r.high_c == 35 && r.low_c == 25);
    CHECK(r.rain_pct == 20 && r.next_days[0].valid && r.next_days[0].weekday == 5);
    CHECK(r.next_days[2].weekday == 0 && r.next_days[2].high_c == 32 && r.next_days[2].low_c == 24);
    CHECK(r.next_days[1].wmo_code == 80);
    // Days that are missing or null are left out; the weather now still counts.
    WeatherReading partial;
    CHECK(ParseForecast(R"({"current":{"temperature_2m":-0.4,"weather_code":3},
        "daily":{"time":["2026-12-31","2027-01-01"],"temperature_2m_max":[null,20],
        "temperature_2m_min":[10,11],"weather_code":[1,2]}})", &partial));
    CHECK(partial.temp_c == 0 && !partial.has_range && partial.rain_pct == -1);
    CHECK(partial.next_days[0].valid && partial.next_days[0].weekday == 5);
    CHECK(!partial.next_days[1].valid);
    WeatherReading none;
    CHECK(ParseForecast(R"({"current":{"temperature_2m":1,"weather_code":3}})", &none));
    CHECK(!none.has_range && !none.next_days[0].valid);
    CHECK(!ParseForecast("{}", &none) && !ParseForecast("<html>", &none));
    CHECK(WeekdayOf("2028-02-29") == 2 && WeekdayOf("today") == -1 && WeekdayOf(nullptr) == -1);
}
'''


def source(*names):
    return "\n".join(line for name in names for line in (SHARED / name).read_text().splitlines()
                     if not line.startswith('#include "') and not line.startswith("#include <freertos")
                     and not line.startswith("#include <esp_") and line != "#include <cJSON.h>")


@unittest.skipUnless(shutil.which("c++") and shutil.which("cc"), "requires a host C/C++ compiler")
@unittest.skipUnless((CJSON / "cJSON.c").is_file(), "requires the cJSON component: build once first")
class WeatherServiceTest(unittest.TestCase):
    def run_cpp(self, *parts):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            (path / "test.cc").write_text("\n".join((STUBS, *parts)))
            sanitize = "-fsanitize=address,undefined"
            for command in (["cc", sanitize, "-c", str(CJSON / "cJSON.c"), "-o", str(path / "cjson.o")],
                            ["c++", "-std=c++23", "-Wall", sanitize, f"-I{CJSON}", str(path / "test.cc"),
                             str(path / "cjson.o"), "-o", str(path / "test")]):
                build = subprocess.run(command, capture_output=True, text=True)
                self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(path / "test")], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_vietnam_cities(self):
        self.run_cpp(source("vietnamese_text.h", "vietnamese_text.cc", "vietnam_cities.h", "vietnam_cities.cc"), CITIES)

    def test_places(self):
        self.run_cpp(source("vietnamese_text.h", "vietnamese_text.cc", "vietnam_cities.h", "vietnam_cities.cc", "url_encode.h", "weather_service.h",
                            "weather_service.cc"), PLACES)

    def test_forecast(self):
        self.run_cpp(source("vietnamese_text.h", "vietnamese_text.cc", "vietnam_cities.h", "vietnam_cities.cc", "url_encode.h", "weather_service.h",
                            "weather_service.cc"), FORECAST)


if __name__ == "__main__":
    unittest.main()
