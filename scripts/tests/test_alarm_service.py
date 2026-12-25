"""Ring alarms on the host: AlarmService against a virtual clock and a fake device."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SHARED = ROOT / "main/boards/assistantcore-common"

STUBS = r'''
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <expected>
#include <functional>
#include <map>
#include <mutex>
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
#define ESP_LOGI(...)
#define ESP_LOGW(...)
#define ESP_ERROR_CHECK(x) (void)(x)
int64_t mono_us = 5000000, wall_s = 0;
int64_t esp_timer_get_time() { return mono_us; }
time_t fake_time(void*) { return wall_s; }
#define time(x) fake_time(x)
constexpr int ESP_TIMER_TASK = 0;
struct esp_timer_create_args_t { void (*callback)(void*); void* arg; int dispatch_method;
                                 const char* name; bool skip_unhandled_events; };
using esp_timer_handle_t = int*;
esp_timer_create_args_t ticker{};
int esp_timer_create(const esp_timer_create_args_t* args, esp_timer_handle_t*) { ticker = *args; return 0; }
int esp_timer_start_periodic(esp_timer_handle_t, int64_t) { return 0; }
namespace Lang { constexpr const char* CODE = "vi-VN";
namespace Sounds { constexpr std::string_view OGG_ALARM = "alarm"; } }
std::map<std::string, std::string> nvs;
struct Settings {
    Settings(const char*, bool) {}
    std::string GetString(const char* key) { return nvs[key]; }
    void SetString(const char* key, const std::string& value) { nvs[key] = value; }
};
struct Codec { int volume = 70; int output_volume() { return volume; } };
struct Display { std::string notification;
                 void ShowNotification(const char* text, int) { notification = text; } };
struct Board { Codec codec; Display display;
    static Board& GetInstance() { static Board b; return b; }
    Codec* GetAudioCodec() { return &codec; }
    Display* GetDisplay() { return &display; } };
enum DeviceState { kDeviceStateIdle, kDeviceStateConnecting, kDeviceStateListening,
                   kDeviceStateSpeaking, kDeviceStateNotifying, kDeviceStateUpgrading };
struct AudioService { int rings = 0; bool busy = false;
    bool IsPlaybackIdle() { return !busy; }
    void PlaySound(std::string_view) { rings++; }
    void ResetDecoder() {} };
struct Application {
    DeviceState state = kDeviceStateIdle; bool voice = false; AudioService audio;
    std::string alert; std::vector<std::function<void()>> jobs;
    static Application& GetInstance() { static Application a; return a; }
    DeviceState GetDeviceState() { return state; }
    bool IsVoiceDetected() { return voice; }
    AudioService& GetAudioService() { return audio; }
    void Schedule(std::function<void()> job) { jobs.push_back(job); }
    void Alert(const char*, const char* message, const char*) { alert = message; }
    void DismissAlert() { alert.clear(); }
    void ToggleChatState() { CHECK(state == kDeviceStateListening); state = kDeviceStateIdle; }
    void Drain() { while (!jobs.empty()) { auto now = std::move(jobs); jobs.clear(); for (auto& j : now) j(); } }
};
struct cJSON; struct ImageContent;
using ReturnValue = std::variant<bool, int, std::string, cJSON*, ImageContent*>;
using ToolResult = std::expected<ReturnValue, std::string>;
enum PropertyType { kPropertyTypeInteger, kPropertyTypeString };
struct Property { std::string name; std::variant<int, std::string> v;
    Property(const char* n, PropertyType, int value, int, int) : name(n), v(value) {}
    Property(const char* n, PropertyType, int, int) : name(n), v(0) {}
    Property(const char* n, PropertyType, std::string value) : name(n), v(value) {}
    Property& SetDescription(const char*) { return *this; }
    template <typename T> T value() const { return std::get<T>(v); } };
struct PropertyList { std::vector<Property> list;
    PropertyList() = default;
    PropertyList(std::vector<Property> l) : list(std::move(l)) {}
    void AddProperty(const Property& p) { list.push_back(p); }
    const Property& operator[](const char* n) const { for (auto& p : list) if (p.name == n) return p; abort(); } };
struct McpServer {
    struct Tool { PropertyList properties; std::function<ToolResult(const PropertyList&)> call; };
    std::map<std::string, Tool> tools;
    static McpServer& GetInstance() { static McpServer s; return s; }
    void AddTool(const char* name, const char*, PropertyList p, std::function<ToolResult(const PropertyList&)> f) {
        tools[name] = {p, f}; } };
'''

MAIN = r'''
constexpr int64_t kThursday = 1798070400;  // 2026-12-24 00:00
auto& app = Application::GetInstance();
int wakes = 0;
void Tick(int seconds) {
    for (int i = 0; i < seconds; i++) {
        mono_us += 1000000; wall_s += 1;
        ticker.callback(ticker.arg);
        app.Drain();
    }
}
ToolResult Call(const char* name, std::map<std::string, std::variant<int, std::string>> args = {}) {
    auto tool = McpServer::GetInstance().tools.at(name);
    for (auto& p : tool.properties.list) if (args.count(p.name)) p.v = args[p.name];
    return tool.call(tool.properties);
}
std::string Text(const ToolResult& r) { CHECK(r.has_value()); return std::get<std::string>(*r); }
int main() {
    auto& alarms = AlarmService::GetInstance();
    alarms.Initialize({.wake = []() { wakes++; }, .on_change = nullptr});
    alarms.RegisterTools();
    // No clock: alarms are refused, timers work.
    CHECK(!Call("self.alarm.set", {{"time", "06:30"}}));
    CHECK(!Call("self.alarm.set"));
    CHECK(!Call("self.alarm.set", {{"time", "06:30"}, {"after_seconds", 5}}));
    CHECK(!alarms.HasPending());
    wall_s = kThursday;
    CHECK(Text(Call("self.alarm.set", {{"after_seconds", 600}, {"label", "Trứng"}})) ==
          "Set. Timer 1 \"Trứng\" rings in 0 h 10 min 0 s, at 00:10 on Thu 2026-12-24.");
    CHECK(alarms.HasPending() && alarms.DueWithin(600) && !alarms.DueWithin(500));
    CHECK(nvs["book"].find("Trứng") != std::string::npos);

    // Rings, repeats, and a key only silences it.
    Tick(599);
    CHECK(!alarms.IsRinging() && !alarms.StopRinging());
    Tick(1);
    CHECK(alarms.IsRinging() && wakes == 1 && app.alert == "Trứng" && app.audio.rings == 1);
    CHECK(nvs["book"].empty());
    Tick(5);
    CHECK(app.audio.rings == 6);
    app.audio.busy = true;  // never into a full queue
    Tick(3);
    CHECK(app.audio.rings == 6);
    app.audio.busy = false;
    CHECK(alarms.StopRinging() && !alarms.StopRinging());
    ticker.callback(ticker.arg);  // a tick before the ring has ended
    app.Drain();
    Tick(5);
    CHECK(!alarms.IsRinging() && app.audio.rings == 6 && app.alert.empty() && !alarms.HasPending());

    // Nobody comes: it stops on its own.
    Call("self.alarm.set", {{"after_seconds", 1}});
    Tick(62);
    CHECK(alarms.IsRinging() == false || app.audio.rings > 60);
    Tick(2);
    CHECK(!alarms.IsRinging() && !alarms.HasPending());

    // Due while the assistant speaks: waits, then closes the conversation.
    app.audio.rings = 0;
    app.state = kDeviceStateSpeaking;
    Call("self.alarm.set", {{"after_seconds", 2}});
    Tick(30);
    CHECK(!alarms.IsRinging() && app.audio.rings == 0 && alarms.HasPending());
    CHECK(Board::GetInstance().display.notification == "Hẹn giờ đã xong");
    app.state = kDeviceStateListening;
    Tick(2);
    CHECK(app.state == kDeviceStateIdle && alarms.IsRinging() && app.audio.rings >= 1);
    // The wake word takes over.
    Tick(8);
    app.state = kDeviceStateConnecting;
    Tick(1);
    CHECK(!alarms.IsRinging());
    app.state = kDeviceStateIdle;
    Tick(3);
    CHECK(!alarms.IsRinging());

    // Someone is talking: they get a moment.
    app.state = kDeviceStateListening;
    app.voice = true;
    Call("self.alarm.set", {{"after_seconds", 1}});
    Tick(8);
    CHECK(app.state == kDeviceStateListening);
    Tick(6);
    CHECK(app.state == kDeviceStateIdle && alarms.IsRinging());
    app.voice = false;
    // A reply that cuts the ring off at once: it rings again after it.
    app.state = kDeviceStateSpeaking;
    Tick(3);
    CHECK(!alarms.IsRinging() && alarms.HasPending());
    app.state = kDeviceStateIdle;
    Tick(1);
    CHECK(alarms.IsRinging());
    alarms.StopRinging();
    app.Drain();

    // Alarms: list, cancel, muted speaker.
    Board::GetInstance().codec.volume = 0;
    wall_s = kThursday;
    CHECK(Text(Call("self.alarm.set", {{"time", "06:30"}, {"days", "daily"}})).find("muted") != std::string::npos);
    CHECK(Text(Call("self.alarm.list")) ==
          "Alarm 1 rings in 6 h 30 min 0 s, at 06:30 on Thu 2026-12-24, repeats: daily.\n");
    auto next = alarms.GetNext();
    CHECK(next && !next->timer && next->hour == 6 && next->minute == 30 && next->days == 0x7F);
    CHECK(alarms.GetUpcoming().size() == 1);
    CHECK(!Call("self.alarm.cancel", {{"id", 7}}));
    Tick(23400);
    CHECK(alarms.IsRinging() && app.alert == "Báo thức 06:30" && alarms.HasPending());
    alarms.StopRinging();
    app.Drain();
    CHECK(alarms.HasPending());  // tomorrow's
    CHECK(Call("self.alarm.cancel", {{"id", 0}}).has_value());
    CHECK(!alarms.HasPending() && Text(Call("self.alarm.list")) == "None set.");
    CHECK(!alarms.GetNext() && alarms.GetUpcoming().empty());
}
'''


def source(*names):
    return "\n".join(line for name in names for line in (SHARED / name).read_text().splitlines()
                     if not line.startswith(('#include "', "#include <esp_", "#define TAG")))


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class AlarmServiceTest(unittest.TestCase):
    def test_ringing(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "test.cc"
            path.write_text("\n".join((STUBS, source(
                "alarm_book.h", "alarm_book.cc", "alarm_service.h", "alarm_service.cc"), MAIN)))
            binary = str(path.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++23", "-fsanitize=address,undefined", str(path),
                                    "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == "__main__":
    unittest.main()
