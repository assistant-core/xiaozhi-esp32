"""Run AudioService's playback queue on the host: replies, prompts and background PCM."""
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


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class AudioPlaybackQueueTest(unittest.TestCase):
    def test_background_pcm(self):
        service = (ROOT / "main/audio/audio_service.cc").read_text()
        header = (ROOT / "main/audio/audio_service.h").read_text()
        queue = (ROOT / "main/audio/fixed_queue.h").read_text().replace(
            "#include <esp_system.h>", "[[noreturn]] void esp_system_abort(const char*);")
        code = queue + r'''
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
void esp_system_abort(const char*) { abort(); }
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
#define ESP_LOGW(...)
#define MAX_PLAYBACK_TASKS_IN_QUEUE 2
#define AUDIO_POWER_CHECK_INTERVAL_MS 1000
void esp_timer_stop(int) {}
void esp_timer_start_periodic(int, int) {}
void esp_opus_dec_reset(void*) {}
enum AudioTaskType { kAudioTaskTypeDecodeToPlaybackQueue };
''' + function(header, "struct AudioTask {") + r''';
// Plays one task each time the test allows it.
struct Codec {
    std::mutex mutex;
    std::condition_variable cv;
    int allowed = 0;
    std::vector<int> played;
    bool output_enabled() { return true; }
    void EnableOutput(bool) {}
    void OutputData(std::vector<int16_t>& pcm) {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait(lock, [this]() { return allowed > 0; });
        allowed--;
        played.push_back(pcm[0]);
    }
    void Play(int n) { std::lock_guard<std::mutex> lock(mutex); allowed += n; cv.notify_all(); }
    size_t Played() { std::lock_guard<std::mutex> lock(mutex); return played.size(); }
};
struct AudioService {
    Codec codec, *codec_ = &codec;
    struct {
        std::function<void()> on_playback_drained;
        std::function<void(uint32_t, uint32_t)> on_playback_progress;
    } callbacks_;
    struct { int playback_count = 0; } debug_statistics_;
    int audio_power_timer_ = 0;
    std::chrono::steady_clock::time_point last_output_time_;
    void* opus_decoder_ = nullptr;
    std::mutex decoder_mutex_, audio_queue_mutex_;
    std::condition_variable audio_queue_cv_;
    std::atomic<bool> service_stopped_{false};
    FixedQueue<int, 8> audio_decode_queue_, audio_testing_queue_, audio_encode_queue_;
    FixedQueue<uint32_t, 3> timestamp_queue_;
    FixedQueue<AudioTask, MAX_PLAYBACK_TASKS_IN_QUEUE> audio_playback_queue_;
    bool decode_in_flight_ = false, output_in_flight_ = false, playback_drained_notified_ = true;
    size_t background_playback_tasks_ = 0;
    uint32_t playback_generation_ = 0;
    void AudioOutputTask();
    bool PushPcmToPlaybackQueue(std::vector<int16_t>&& pcm, int timeout_ms);
    bool IsIdle();
    bool IsPlaybackIdle();
    void ResetDecoder();
    void ClearPlaybackQueueLocked();
    bool IsPlaybackDrainedLocked() const;
    bool MarkPlaybackDrainedLocked();
};
'''
        for signature in ("void AudioService::AudioOutputTask()",
                          "bool AudioService::PushPcmToPlaybackQueue(",
                          "bool AudioService::IsIdle()", "bool AudioService::IsPlaybackIdle()",
                          "void AudioService::ResetDecoder()",
                          "void AudioService::ClearPlaybackQueueLocked()",
                          "bool AudioService::IsPlaybackDrainedLocked()",
                          "bool AudioService::MarkPlaybackDrainedLocked()"):
            code += function(service, signature) + "\n"
        code += r'''
bool Eventually(const std::function<bool()>& done) {
    for (int i = 0; i < 2000; i++) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
std::vector<int16_t> Pcm(int value) { return {static_cast<int16_t>(value)}; }

int main() {
    static AudioService audio;
    std::atomic<int> drained{0};
    audio.callbacks_.on_playback_drained = [&]() { drained++; };
    std::thread([]() { audio.AudioOutputTask(); }).detach();
    CHECK(audio.IsIdle() && audio.IsPlaybackIdle());

    // Music keeps the speaker busy, but the device still counts as idle.
    for (int i = 1; i <= 3; i++) CHECK(audio.PushPcmToPlaybackQueue(Pcm(i), 1000));
    CHECK(audio.IsIdle() && !audio.IsPlaybackIdle());
    auto extra = Pcm(4);
    CHECK(!audio.PushPcmToPlaybackQueue(std::move(extra), 10));  // full
    CHECK(extra.size() == 1);                                    // and pcm is kept
    audio.codec.Play(3);
    CHECK(Eventually([&]() { return audio.IsPlaybackIdle(); }));
    CHECK(Eventually([&]() { return drained == 1; }));

    // A prompt waiting for the decoder goes before more music, and is not idle.
    CHECK(audio.PushPcmToPlaybackQueue(Pcm(5), 1000));
    { std::lock_guard<std::mutex> lock(audio.audio_queue_mutex_); audio.audio_decode_queue_.push_back(1); }
    CHECK(!audio.IsIdle());
    CHECK(!audio.PushPcmToPlaybackQueue(Pcm(6), 10));
    {
        std::lock_guard<std::mutex> lock(audio.audio_queue_mutex_);
        audio.audio_decode_queue_.pop_front();
        audio.decode_in_flight_ = true;
    }
    CHECK(!audio.PushPcmToPlaybackQueue(Pcm(6), 10) && !audio.IsIdle());
    {
        std::lock_guard<std::mutex> lock(audio.audio_queue_mutex_);
        AudioTask prompt{};
        prompt.pcm = Pcm(100);
        audio.audio_playback_queue_.push_back(std::move(prompt));
        audio.decode_in_flight_ = false;
    }
    CHECK(!audio.IsIdle());  // a prompt is about to play
    CHECK(audio.PushPcmToPlaybackQueue(Pcm(6), 1000));
    audio.codec.Play(3);
    CHECK(Eventually([&]() { return audio.IsPlaybackIdle(); }));
    CHECK(audio.IsIdle());
    CHECK((audio.codec.played == std::vector<int>{1, 2, 3, 5, 100, 6}));

    // Cleared in the middle of a song: the count stays right.
    for (int i = 0; i < 3; i++) CHECK(audio.PushPcmToPlaybackQueue(Pcm(7), 1000));
    audio.ResetDecoder();
    CHECK(audio.IsIdle() && !audio.IsPlaybackIdle());  // one still in the codec
    audio.codec.Play(1);
    CHECK(Eventually([&]() { return audio.IsPlaybackIdle(); }));
    CHECK(audio.IsIdle() && audio.background_playback_tasks_ == 0);
    _Exit(0);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            source = pathlib.Path(directory) / "test.cc"
            source.write_text(code)
            binary = str(source.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++20", "-pthread", "-fsanitize=address,undefined",
                                    str(source), "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == "__main__":
    unittest.main()
