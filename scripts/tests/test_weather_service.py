"""Run the weather service's city handling and forecast parsing on the host."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "main/boards/assistantcore-common/weather_service.cc"
CJSON = ROOT / "managed_components/espressif__cjson/cJSON/cJSON.c"


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class WeatherServiceTest(unittest.TestCase):
    def test_change_of_city(self):
        source = SOURCE.read_text()
        code = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
#define ESP_LOGI(...)
#define ESP_LOGW(...)
constexpr int64_t kMinuteUs = 60000000, kIntervalUs = 60 * kMinuteUs, kFirstRetryUs = kMinuteUs;
constexpr size_t kCityMax = 64;
int64_t esp_timer_get_time() { return 1000; }
struct Settings {
    Settings(const char*, bool) {}
    void EraseKey(const char*) {}
    void SetString(const char*, const std::string&) {}
};
struct WeatherService {
    struct { std::function<void()> on_update; } config_;
    std::mutex mutex_;
    std::string city_;
    uint32_t generation_ = 0;
    bool place_valid_ = false, reading_valid_ = false;
    int64_t next_us_ = 0;
    int fails_ = 0;
    void Kick() {}
    void SetCity(const std::string& city);
    void Fail(uint32_t generation, bool wait_full_interval);
};
''' + "\n".join(function(source, signature) for signature in (
            "std::string TruncateUtf8(", "void WeatherService::SetCity(",
            "void WeatherService::Fail(")) + r'''
int main() {
    WeatherService weather;
    std::string city;
    for (int i = 0; i < 21; i++) city += "ộ";  // 3 bytes each
    weather.SetCity(city + "ộ");               // the 22nd would end at byte 66
    CHECK(weather.city_ == city);
    weather.SetCity(std::string(64, 'a') + "ộ");
    CHECK(weather.city_ == std::string(64, 'a'));
    weather.SetCity("Đà Nẵng");
    CHECK(weather.city_ == "Đà Nẵng");

    // A lookup of the old city fails after the change: the new one is due now.
    uint32_t old = weather.generation_;
    weather.SetCity("Huế");
    weather.Fail(old, true);
    CHECK(weather.next_us_ == 0 && weather.fails_ == 0);
    weather.Fail(weather.generation_, false);
    CHECK(weather.next_us_ == 1000 + kFirstRetryUs && weather.fails_ == 1);
    weather.Fail(weather.generation_, true);
    CHECK(weather.next_us_ == 1000 + kIntervalUs);
}
'''
        self.run_cpp(code)

    @unittest.skipUnless(CJSON.exists(), "requires managed_components (run a build first)")
    def test_forecast(self):
        source = SOURCE.read_text()
        header = SOURCE.with_suffix(".h").read_text()
        code = r'''
#include <cJSON.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
#define ESP_LOGW(...)
struct JsonDeleter { void operator()(cJSON* json) const { cJSON_Delete(json); } };
using JsonPtr = std::unique_ptr<cJSON, JsonDeleter>;
''' + "\n".join((function(header, "struct WeatherReading {") + ";",
                   function(source, "bool DailyNumber("), function(source, "int WeekdayOf("),
                   function(source, "bool ParseForecast("))) + r'''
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
        self.run_cpp(code, "-I", str(CJSON.parent), "-x", "c++", str(CJSON))

    def run_cpp(self, code, *arguments):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "test.cc"
            path.write_text(code)
            binary = str(path.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++20", "-fsanitize=address,undefined", str(path),
                                    *arguments, "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == "__main__":
    unittest.main()
