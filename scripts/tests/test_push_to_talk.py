"""How Application starts a conversation (push to talk, or asked by the server), and the Opus decoder's retry, on the host."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


CHECK = r'''
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
#define ESP_LOGI(...)
#define ESP_LOGE(...)
'''

APP = r'''
enum DeviceState { kDeviceStateIdle, kDeviceStateConnecting, kDeviceStateListening, kDeviceStateSpeaking,
    kDeviceStateNotifying, kDeviceStateActivating, kDeviceStateWifiConfiguring, kDeviceStateAudioTesting };
enum ListeningMode { kListeningModeAutoStop, kListeningModeManualStop, kListeningModeRealtime };
enum { kAbortReasonNone };
enum class PowerSaveLevel { PERFORMANCE };
struct Board { static Board& GetInstance() { static Board b; return b; } void SetPowerSaveLevel(PowerSaveLevel) {} };
struct Protocol { bool open = false, fails = false; int stops = 0, opens = 0;
    bool IsAudioChannelOpened() { return open; }
    bool OpenAudioChannel() { opens++; return open = !fails; }
    void SendStopListening() { stops++; } };
struct Audio { void EnableAudioTesting(bool) {} };
struct Application {
    std::unique_ptr<Protocol> protocol_ = std::make_unique<Protocol>();
    Audio audio_service_;
    DeviceState state = kDeviceStateIdle;
    ListeningMode listening_mode_ = kListeningModeRealtime;
    bool play_popup_on_listening_ = false;
    int aborts = 0;
    std::deque<std::function<void()>> jobs;
    DeviceState GetDeviceState() const { return state; }
    bool SetDeviceState(DeviceState s) { state = s; return true; }
    void Schedule(std::function<void()> f) { jobs.push_back(f); }
    void Drain() { while (!jobs.empty()) { auto f = jobs.front(); jobs.pop_front(); f(); } }
    void StopNotification() {}
    void AbortSpeaking(int) { aborts++; }
    void SetListeningMode(ListeningMode mode);
    void ContinueOpenAudioChannel(ListeningMode mode);
    void HandleStartListeningEvent();
    void HandleStopListeningEvent();
    std::function<bool()> start_conversation_guard_;
    ListeningMode GetDefaultListeningMode() const { return kListeningModeRealtime; }
    bool StartConversation();
    @can
};
@functions
int main() {
    {   // Hold, talk, let go; then again on the open channel.
        Application a;
        CHECK(a.CanPushToTalk());
        a.HandleStartListeningEvent(); a.Drain();
        CHECK(a.state == kDeviceStateListening && a.listening_mode_ == kListeningModeManualStop);
        CHECK(a.play_popup_on_listening_);
        a.play_popup_on_listening_ = false;  // played
        a.HandleStopListeningEvent();
        CHECK(a.state == kDeviceStateIdle && a.protocol_->stops == 1);
        // The reply: a new hold cuts it short.
        a.state = kDeviceStateSpeaking;
        CHECK(a.CanPushToTalk());
        a.HandleStartListeningEvent();
        CHECK(a.aborts == 1 && a.state == kDeviceStateListening && a.protocol_->opens == 1);
        CHECK(a.play_popup_on_listening_);
    }
    {   // Let go before the channel opened: nobody is holding, so nothing listens.
        Application a;
        a.HandleStartListeningEvent();
        CHECK(a.state == kDeviceStateConnecting);
        a.HandleStopListeningEvent(); a.Drain();
        CHECK(a.state == kDeviceStateIdle && a.protocol_->opens == 0 && !a.play_popup_on_listening_);
    }
    {   // No server.
        Application a;
        a.protocol_->fails = true;
        a.HandleStartListeningEvent(); a.Drain();
        CHECK(a.state == kDeviceStateIdle && !a.play_popup_on_listening_);
    }
    {   // A hands-free conversation is left alone.
        Application a;
        a.listening_mode_ = kListeningModeRealtime;
        for (auto s : {kDeviceStateListening, kDeviceStateSpeaking, kDeviceStateConnecting}) {
            a.state = s;
            CHECK(!a.CanPushToTalk());
        }
    }
    {   // Asked by the server: its answer leaves before the channel opens, and the popup
        // says that the microphone is on.
        Application a;
        bool answered = false;
        CHECK(a.StartConversation() && a.state == kDeviceStateConnecting);
        a.Schedule([&]() { answered = true; CHECK(a.protocol_->opens == 0); });
        a.Drain();
        CHECK(answered && a.protocol_->opens == 1);
        CHECK(a.state == kDeviceStateListening && a.listening_mode_ == kListeningModeRealtime);
        CHECK(a.play_popup_on_listening_);
    }
    {   // Whatever else is going on stays as it is.
        Application a;
        for (auto s : {kDeviceStateConnecting, kDeviceStateListening, kDeviceStateSpeaking,
                       kDeviceStateNotifying, kDeviceStateActivating, kDeviceStateWifiConfiguring}) {
            a.state = s;
            CHECK(!a.StartConversation() && a.state == s);
        }
        a.state = kDeviceStateIdle;  // an alarm rings
        a.start_conversation_guard_ = []() { return false; };
        CHECK(!a.StartConversation() && a.state == kDeviceStateIdle);
        a.start_conversation_guard_ = nullptr;
        a.protocol_ = nullptr;  // still starting
        CHECK(!a.StartConversation());
        CHECK(a.jobs.empty() && a.aborts == 0);
    }
    {   // The channel did not open: no popup is left over for the next conversation.
        Application a;
        a.protocol_->fails = true;
        CHECK(a.StartConversation());
        a.Drain();
        CHECK(a.state == kDeviceStateIdle && !a.play_popup_on_listening_);
    }
}
'''

DECODER = r'''
constexpr int ESP_AUDIO_MONO = 1;
struct esp_opus_dec_cfg_t { int rate, duration; };
#define OPUS_DEC_CFG(rate, duration) {rate, duration}
#define RATE_CVT_CFG(a, b, c) {a, b, c}
struct esp_ae_rate_cvt_cfg_t { int a, b, c; };
int opens = 0, closes = 0, token;
bool fail = false;
int esp_opus_dec_open(esp_opus_dec_cfg_t*, unsigned, void** out) { opens++; *out = fail ? nullptr : &token; return fail; }
void esp_opus_dec_close(void*) { closes++; }
int esp_ae_rate_cvt_open(esp_ae_rate_cvt_cfg_t*, void** out) { *out = &token; return 0; }
void esp_ae_rate_cvt_close(void*) {}
struct Codec { int output_sample_rate() { return 24000; } };
struct Board { static Board& GetInstance() { static Board b; return b; } Codec c; Codec* GetAudioCodec() { return &c; } };
struct AudioService {
    std::mutex decoder_mutex_;
    void* opus_decoder_ = nullptr; void* output_resampler_ = nullptr;
    int decoder_sample_rate_ = 0, decoder_duration_ms_ = 60, decoder_frame_size_ = 0;
    void SetDecodeSampleRate(int sample_rate, int frame_duration);
};
@function
int main() {
    AudioService a;
    a.SetDecodeSampleRate(24000, 60);
    a.SetDecodeSampleRate(24000, 60);
    CHECK(opens == 1 && a.opus_decoder_);
    fail = true;
    a.SetDecodeSampleRate(48000, 60);
    CHECK(opens == 2 && closes == 1 && !a.opus_decoder_);
    // Back to the format of the last decoder that worked: it must open again.
    fail = false;
    a.SetDecodeSampleRate(24000, 60);
    CHECK(opens == 3 && a.opus_decoder_ && a.decoder_mutex_.try_lock());
}
'''


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class PushToTalkTest(unittest.TestCase):
    def run_cpp(self, code):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "test.cc"
            path.write_text(CHECK + code)
            binary = str(path.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++20", "-fsanitize=address,undefined", str(path),
                                    "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_starting_a_conversation(self):
        cc = (ROOT / "main/application.cc").read_text()
        header = (ROOT / "main/application.h").read_text()
        self.run_cpp(APP.replace("@can", function(header, "bool CanPushToTalk() const"))
                     .replace("@functions", "\n".join(function(cc, signature) for signature in (
                         "void Application::ContinueOpenAudioChannel(",
                         "void Application::HandleStartListeningEvent(",
                         "void Application::HandleStopListeningEvent(",
                         "void Application::SetListeningMode(",
                         "bool Application::StartConversation("))))

    def test_a_decoder_that_failed_opens_again(self):
        cc = (ROOT / "main/audio/audio_service.cc").read_text()
        self.run_cpp(DECODER.replace("@function",
                                     function(cc, "void AudioService::SetDecodeSampleRate(")))


if __name__ == "__main__":
    unittest.main()
