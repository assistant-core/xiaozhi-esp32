"""Run the Assistant Core idle power stages on the host, on a virtual clock."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
COMMON = ROOT / "main/boards/common"
SHARED = ROOT / "main/boards/assistantcore-common"

STUBS = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
using esp_err_t = int;
constexpr int ESP_OK = 0, ESP_TIMER_TASK = 0, CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ = 240;
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_ERROR_CHECK(result) CHECK((result) == ESP_OK)
#define pdMS_TO_TICKS(ms) (ms)
void vTaskDelay(int) {}
const char* esp_err_to_name(int) { return ""; }
int64_t now_us = 1000000;
int64_t esp_timer_get_time() { return now_us; }
struct esp_timer_create_args_t {
    void (*callback)(void*);
    void* arg;
    int dispatch_method;
    const char* name;
    bool skip_unhandled_events;
};
struct Timer { esp_timer_create_args_t args; int64_t due = 0, period = 0; };
using esp_timer_handle_t = Timer*;
std::vector<Timer*> timers;
int esp_timer_create(const esp_timer_create_args_t* args, Timer** timer) {
    timers.push_back(*timer = new Timer{*args});
    return ESP_OK;
}
int esp_timer_start_periodic(Timer* t, int64_t us) { t->due = now_us + us; t->period = us; return ESP_OK; }
int esp_timer_start_once(Timer* t, uint64_t us) { t->due = now_us + us; t->period = 0; return ESP_OK; }
int esp_timer_stop(Timer* t) { t->due = 0; return ESP_OK; }
void esp_timer_delete(Timer*) {}
struct esp_pm_config_t { int max_freq_mhz, min_freq_mhz; bool light_sleep_enable; };
int cpu_min = 240;
int esp_pm_configure(const esp_pm_config_t* config) { cpu_min = config->min_freq_mhz; return ESP_OK; }
bool sleep_mode = true;
struct Settings {
    Settings(const char*, bool) {}
    bool GetBool(const char*, bool) { return sleep_mode; }
    int GetInt(const char*, int fallback) { return fallback; }
};
struct AudioService {
    bool wake_word = true;
    bool IsWakeWordRunning() { return wake_word; }
    void EnableWakeWordDetection(bool enable) { wake_word = enable; }
};
struct Codec { void EnableInput(bool) {} };
struct Display { bool asleep = false; void SetPowerSaveMode(bool on) { asleep = on; } };
struct Backlight {
    int level = 75;
    int brightness() { return level; }
    void SetBrightness(int value) { level = value; }
    void RestoreBrightness() { level = 75; }
};
struct Board {
    Display display;
    Backlight backlight;
    static Board& GetInstance() { static Board board; return board; }
    Codec* GetAudioCodec() { return nullptr; }
    Display* GetDisplay() { return &display; }
    Backlight* GetBacklight() { return &backlight; }
};
enum DeviceState { kDeviceStateIdle };
struct Application {
    bool idle = true;
    AudioService audio;
    std::vector<std::function<void()>> pending;
    static Application& GetInstance() { static Application app; return app; }
    bool CanEnterSleepMode() { return idle; }
    DeviceState GetDeviceState() { return kDeviceStateIdle; }
    AudioService& GetAudioService() { return audio; }
    void Schedule(std::function<void()> callback) { pending.push_back(callback); }
};
void Tick(int seconds) {
    for (int i = 0; i < seconds; i++) {
        now_us += 1000000;
        for (size_t t = 0; t < timers.size(); t++) {
            auto timer = timers[t];
            if (timer->due == 0 || timer->due > now_us) continue;
            timer->due = timer->period ? now_us + timer->period : 0;
            timer->args.callback(timer->args.arg);
        }
        auto callbacks = std::move(Application::GetInstance().pending);
        Application::GetInstance().pending.clear();
        for (auto& callback : callbacks) callback();
    }
}
'''

MAIN = r'''
int main(int argc, char** argv) {
    CHECK(argc == 2);
    std::string test = argv[1];
    bool music = false;
    bool alarm = false;
    int power_offs = 0;
    auto& audio = Application::GetInstance().audio;
    auto& board = Board::GetInstance();
    IdlePowerManager power({
        .power_off = test == "alarm_set" ? std::function<void()>([&]() { power_offs++; }) : nullptr,
        .keep_awake = [&]() { return music; },
        .hold_power = [&]() { return alarm; },
    });
    auto screen_off = [&]() { return board.display.asleep && board.backlight.level == 0; };
    auto standby = [&]() { return !audio.wake_word && cpu_min == 40; };

    if (test == "stages") {
        Tick(59);
        CHECK(!screen_off());
        Tick(1);
        CHECK(screen_off() && !standby());
        Tick(239);
        CHECK(!standby());
        Tick(1);
        CHECK(standby());
        CHECK(power.WakeUp());
        Tick(1);
        CHECK(!screen_off() && !standby() && audio.wake_word && cpu_min == 240);
    } else if (test == "long_song") {
        music = true;
        Tick(1200);
        CHECK(screen_off() && !standby());
        music = false;
        power.KeepAwakeEnded();
        Tick(299);
        CHECK(!standby() && screen_off());  // "Hi Lily" works, in the dark
        Tick(2);
        CHECK(standby());
    } else if (test == "short_song") {
        music = true;
        Tick(290);
        music = false;
        power.KeepAwakeEnded();
        Tick(299);
        CHECK(!standby());
        Tick(2);
        CHECK(standby());
    } else if (test == "end_not_reported_yet") {
        // The song is over, but its callback has not run when standby looks.
        music = true;
        Tick(1200);
        music = false;
        Tick(2);
        CHECK(!standby());
        power.KeepAwakeEnded();
        Tick(302);
        CHECK(standby());
    } else if (test == "turned_off_while_waiting") {
        music = true;
        Tick(400);
        sleep_mode = false;
        music = false;
        power.KeepAwakeEnded();
        Tick(1000);
        CHECK(!standby() && !screen_off());
    } else if (test == "charging") {
        music = true;
        Tick(1200);
        music = false;
        power.KeepAwakeEnded();
        power.SetOnBattery(false);
        Tick(1000);
        CHECK(!standby() && !screen_off());
        power.SetOnBattery(true);
        Tick(300);
        CHECK(standby());
    } else if (test == "alarm_set") {
        // Standby, but the power stays on for the alarm.
        alarm = true;
        Tick(3000);
        CHECK(standby() && screen_off() && power_offs == 0);
        CHECK(power.WakeUp());
        Tick(1);
        CHECK(!standby() && audio.wake_word);
        Tick(400);
        CHECK(standby() && power_offs == 0);
        alarm = false;
        Tick(61);
        CHECK(power_offs == 1);
    } else {
        CHECK(false);
    }
    _Exit(0);
}
'''


def without_includes(path):
    return "\n".join(line for line in path.read_text().splitlines()
                     if not line.startswith(("#include", "#pragma once", "#define TAG")))


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class IdlePowerManagerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        source = pathlib.Path(tmp.name) / "test.cc"
        source.write_text("\n".join([
            STUBS, *(without_includes(path) for path in (
                COMMON / "power_save_timer.h", COMMON / "power_save_timer.cc",
                SHARED / "idle_power_manager.h", SHARED / "idle_power_manager.cc")), MAIN]))
        cls.binary = str(source.with_suffix(""))
        build = subprocess.run(["c++", "-std=c++20", "-fsanitize=address,undefined", str(source),
                                "-o", cls.binary], capture_output=True, text=True)
        assert build.returncode == 0, build.stderr

    def run_case(self, name):
        result = subprocess.run([self.binary, name], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_stages(self):
        self.run_case("stages")

    def test_wake_word_outlives_a_long_song(self):
        self.run_case("long_song")

    def test_wake_word_outlives_a_short_song(self):
        self.run_case("short_song")

    def test_song_end_not_reported_yet(self):
        self.run_case("end_not_reported_yet")

    def test_standby_turned_off_while_waiting(self):
        self.run_case("turned_off_while_waiting")

    def test_charging_cancels_a_waiting_standby(self):
        self.run_case("charging")

    def test_an_alarm_holds_the_power(self):
        self.run_case("alarm_set")


if __name__ == "__main__":
    unittest.main()
