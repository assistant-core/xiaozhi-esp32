"""Run the weather service's city handling on the host."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = ROOT / "main/boards/assistantcore-common/weather_service.cc"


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
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "test.cc"
            path.write_text(code)
            binary = str(path.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++20", "-fsanitize=address,undefined", str(path),
                                    "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == "__main__":
    unittest.main()
