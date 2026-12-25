"""Run the real media player on the host, against a scripted HTTP server and decoder."""
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PLAYER = ROOT / "main/boards/assistantcore-common"

HEADERS = {
    "freertos/FreeRTOS.h": r'''
#pragma once
#include <cstdint>
using TickType_t = uint32_t;
using UBaseType_t = unsigned;
constexpr TickType_t portMAX_DELAY = 0xFFFFFFFF;
constexpr int pdTRUE = 1;
#define pdMS_TO_TICKS(ms) (ms)
''',
    "freertos/task.h": r'''
#pragma once
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
struct Task {
    std::mutex mutex;
    std::condition_variable cv;
    int count = 0;
};
using TaskHandle_t = Task*;
inline thread_local Task* current_task = nullptr;
inline int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void*), const char*, uint32_t, void* arg,
                                           int, TaskHandle_t* handle, int, int) {
    auto task = new Task;
    *handle = task;
    std::thread([=]() { current_task = task; entry(arg); }).detach();
    return pdTRUE;
}
inline void xTaskNotifyGive(TaskHandle_t task) {
    std::lock_guard<std::mutex> lock(task->mutex);
    task->count++;
    task->cv.notify_all();
}
inline uint32_t ulTaskNotifyTake(int, TickType_t ticks) {
    auto task = current_task;
    std::unique_lock<std::mutex> lock(task->mutex);
    auto ready = [&]() { return task->count > 0; };
    if (ticks == portMAX_DELAY) task->cv.wait(lock, ready);
    else task->cv.wait_for(lock, std::chrono::milliseconds(ticks), ready);
    uint32_t count = task->count;
    task->count = 0;
    return count;
}
inline void vTaskDelay(TickType_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
''',
    "freertos/ringbuf.h": r'''
#pragma once
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
constexpr int RINGBUF_TYPE_BYTEBUF = 0;
struct Ring {
    std::mutex mutex;
    std::condition_variable cv;
    std::string data;
    size_t size;
};
using RingbufHandle_t = Ring*;
inline Ring* xRingbufferCreateWithCaps(size_t size, int, int) {
    auto ring = new Ring;
    ring->size = size;
    return ring;
}
inline int xRingbufferSend(Ring* ring, const void* data, size_t size, TickType_t ticks) {
    std::unique_lock<std::mutex> lock(ring->mutex);
    if (!ring->cv.wait_for(lock, std::chrono::milliseconds(ticks),
                           [&]() { return ring->data.size() + size <= ring->size; })) return 0;
    ring->data.append(static_cast<const char*>(data), size);
    ring->cv.notify_all();
    return pdTRUE;
}
inline void* xRingbufferReceiveUpTo(Ring* ring, size_t* got, TickType_t ticks, size_t max) {
    std::unique_lock<std::mutex> lock(ring->mutex);
    if (!ring->cv.wait_for(lock, std::chrono::milliseconds(ticks),
                           [&]() { return !ring->data.empty(); })) return nullptr;
    *got = std::min(max, ring->data.size());
    void* item = malloc(*got);
    memcpy(item, ring->data.data(), *got);
    ring->data.erase(0, *got);
    ring->cv.notify_all();
    return item;
}
inline void vRingbufferReturnItem(Ring*, void* item) { free(item); }
inline size_t xRingbufferGetCurFreeSize(Ring* ring) {
    std::lock_guard<std::mutex> lock(ring->mutex);
    return ring->size - ring->data.size();
}
''',
    "esp_heap_caps.h": r'''
#pragma once
#include <cstdlib>
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_INTERNAL = 2;
inline void* heap_caps_malloc(size_t size, int) { return malloc(size); }
inline void* heap_caps_aligned_alloc(size_t, size_t size, int) { return malloc(size); }
inline void heap_caps_free(void* p) { free(p); }
''',
    "esp_log.h": r'''
#pragma once
template <typename... T> void Log(T&&...) {}
#define ESP_LOGI(...) Log(__VA_ARGS__)
#define ESP_LOGW(...) Log(__VA_ARGS__)
#define ESP_LOGE(...) Log(__VA_ARGS__)
''',
    "esp_timer.h": r'''
#pragma once
#include <chrono>
#include <cstdint>
inline int64_t esp_timer_get_time() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() + 1;
}
''',
    "dl_rfft.h": r'''
#pragma once
struct dl_fft_f32_t {};
inline dl_fft_f32_t* dl_rfft_f32_init(int, int) { return nullptr; }
inline void dl_rfft_f32_run(dl_fft_f32_t*, float*) {}
inline void dl_rfft_f32_deinit(dl_fft_f32_t*) {}
''',
    "esp_ae_rate_cvt.h": r'''
#pragma once
#include <cstdint>
constexpr int ESP_AUDIO_BIT16 = 16, ESP_AE_RATE_CVT_PERF_TYPE_SPEED = 0, ESP_AE_ERR_OK = 0;
using esp_ae_rate_cvt_handle_t = void*;
using esp_ae_sample_t = void*;
struct esp_ae_rate_cvt_cfg_t {
    uint32_t src_rate, dest_rate;
    int channel, bits_per_sample, complexity, perf_type;
};
inline int esp_ae_rate_cvt_open(esp_ae_rate_cvt_cfg_t*, void** h) { *h = new int; return 0; }
inline void esp_ae_rate_cvt_close(void* h) { delete static_cast<int*>(h); }
inline void esp_ae_rate_cvt_get_max_out_sample_num(void*, uint32_t n, uint32_t* out) { *out = n; }
inline int esp_ae_rate_cvt_process(void*, void*, uint32_t, void*, uint32_t*) { return 0; }
''',
    "impl/esp_aac_dec.h": r'''
#pragma once
struct esp_aac_dec_cfg_t { bool aac_plus_enable; };
#define ESP_AAC_DEC_CONFIG_DEFAULT() {}
inline void esp_aac_dec_register() {}
''',
    "impl/esp_mp3_dec.h": "#pragma once\ninline void esp_mp3_dec_register() {}\n",
    "impl/esp_ts_dec.h": r'''
#pragma once
struct esp_ts_dec_cfg_t { bool aac_plus_enable; };
inline void esp_ts_dec_register() {}
''',
    # Every 100 bytes of 'F' are a frame: 1152 mono samples at 44.1 kHz, or
    # 1024 at 48 kHz for AAC. Any other byte is a decode error.
    "esp_audio_simple_dec.h": r'''
#pragma once
#include <cstdint>
#include <cstring>
enum { ESP_AUDIO_ERR_OK, ESP_AUDIO_ERR_FAIL, ESP_AUDIO_ERR_BUFF_NOT_ENOUGH,
       ESP_AUDIO_ERR_DATA_LACK, ESP_AUDIO_ERR_CONTINUE };
enum { ESP_AUDIO_SIMPLE_DEC_TYPE_AAC, ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
       ESP_AUDIO_SIMPLE_DEC_TYPE_TS };
struct esp_audio_simple_dec_cfg_t { int dec_type; void* dec_cfg; int cfg_size; };
struct Decoder { int type; };
using esp_audio_simple_dec_handle_t = Decoder*;
struct esp_audio_simple_dec_raw_t { uint8_t* buffer; uint32_t len; bool eos; uint32_t consumed; };
struct esp_audio_simple_dec_out_t { uint8_t* buffer; uint32_t len, needed_size, decoded_size; };
struct esp_audio_simple_dec_info_t { uint32_t sample_rate; uint8_t channel, bits_per_sample; };
inline int esp_audio_simple_dec_open(esp_audio_simple_dec_cfg_t* cfg, Decoder** d) {
    *d = new Decoder{cfg->dec_type};
    return ESP_AUDIO_ERR_OK;
}
inline void esp_audio_simple_dec_close(Decoder* d) { delete d; }
inline int esp_audio_simple_dec_process(Decoder* d, esp_audio_simple_dec_raw_t* raw,
                                        esp_audio_simple_dec_out_t* out) {
    if (raw->len > 0 && raw->buffer[0] != 'F') return ESP_AUDIO_ERR_FAIL;
    if (raw->len < 100) return ESP_AUDIO_ERR_DATA_LACK;
    raw->consumed = 100;
    out->decoded_size = d->type == ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 ? 2304 : 2048;
    memset(out->buffer, 0, out->decoded_size);
    return ESP_AUDIO_ERR_OK;
}
inline void esp_audio_simple_dec_get_info(Decoder* d, esp_audio_simple_dec_info_t* info) {
    *info = {d->type == ESP_AUDIO_SIMPLE_DEC_TYPE_MP3 ? 44100u : 48000u, 1, 16};
}
''',
    "audio_codec.h": r'''
#pragma once
struct AudioCodec {
    int output_sample_rate() { return 24000; }
    int output_channels() { return 1; }
};
''',
    "application.h": r'''
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>
enum DeviceState { kDeviceStateIdle, kDeviceStateListening, kDeviceStateSpeaking };
struct AudioService {
    std::atomic<int> frames{0};
    std::function<void()> on_push;
    bool PushPcmToPlaybackQueue(std::vector<int16_t>&&, int) {
        frames++;
        if (on_push) on_push();
        return true;
    }
    bool IsPlaybackIdle() { return true; }
    void ResetDecoder() {}
};
struct Application {
    std::atomic<DeviceState> state{kDeviceStateIdle};
    std::atomic<int> toggles{0};
    AudioService audio;
    static Application& GetInstance() { static auto app = new Application; return *app; }
    DeviceState GetDeviceState() { return state; }
    AudioService& GetAudioService() { return audio; }
    void Schedule(std::function<void()> f) { f(); }
    void ToggleChatState() { toggles++; state = kDeviceStateIdle; }
};
''',
    "board.h": r'''
#pragma once
#include <cstdint>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "audio_codec.h"
struct NetworkError { std::string ToString() const { return "error"; } };
template <typename T = void> using NetworkResult = std::expected<T, NetworkError>;
using Fields = std::map<std::string, std::string>;
struct Page {
    int status = 200;
    Fields headers;
    std::string body;
    bool endless = false;     // the body repeats for ever
    size_t break_at = 0;      // the first request fails after this many bytes
    bool ranges = true;
    int trickle_ms = 0;       // a byte each time
    std::function<void(Page&)> on_open;  // changes what the next request gets
};
struct Request { std::string url; Fields headers; };
struct Server {
    std::mutex mutex;
    std::map<std::string, Page> pages;
    std::vector<Request> requests;
    std::atomic<int> open{0};
    static Server& Get() { static auto server = new Server; return *server; }
    int Count(const std::string& url) {
        std::lock_guard<std::mutex> lock(mutex);
        return std::count_if(requests.begin(), requests.end(),
                             [&](const Request& r) { return r.url == url; });
    }
    std::vector<Request> Requests() { std::lock_guard<std::mutex> lock(mutex); return requests; }
};
// Like HttpClient: Open() forgets the request headers once they are sent.
struct Http {
    Fields headers;
    Page page;
    int status = 0;
    size_t offset = 0;
    bool opened = false, broken = false;
    ~Http() { Close(); }
    void SetTimeout(int) {}
    void SetKeepAlive(bool) {}
    void SetHeader(const std::string& k, const std::string& v) { headers[k] = v; }
    NetworkResult<> Open(const std::string&, const std::string& url) {
        Close();  // or a request on the same, kept connection
        auto& server = Server::Get();
        std::lock_guard<std::mutex> lock(server.mutex);
        server.requests.push_back({url, headers});
        page = server.pages[url];
        status = page.status;
        offset = 0;
        if (status == 200 && headers.count("Range") && page.ranges) {
            offset = std::stoul(headers["Range"].substr(6));
            status = 206;
        }
        if (page.on_open) page.on_open(server.pages[url]);
        broken = page.break_at > 0;
        server.pages[url].break_at = 0;
        headers.clear();
        opened = true;
        server.open++;
        return {};
    }
    void Close() { if (opened) { opened = false; Server::Get().open--; } }
    NetworkResult<int> GetStatusCode() { return status; }
    std::string GetResponseHeader(const std::string& k) { return page.headers[k]; }
    size_t GetBodyLength() { return page.endless ? 0 : page.body.size() - offset; }
    NetworkResult<int> Read(char* out, size_t size) {
        size_t end = broken ? page.break_at : page.body.size();
        if (offset >= end) {
            if (broken) return std::unexpected(NetworkError{});
            if (!page.endless) return 0;
            offset = 0;
        }
        if (page.trickle_ms > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(page.trickle_ms));
            size = 1;
        }
        size = std::min(size, end - offset);
        memcpy(out, page.body.data() + offset, size);
        offset += size;
        return static_cast<int>(size);
    }
};
struct Network { std::unique_ptr<Http> CreateHttp(int) { return std::make_unique<Http>(); } };
enum class PowerSaveLevel { LOW_POWER, PERFORMANCE };
struct Board {
    static Board& GetInstance() { static auto board = new Board; return *board; }
    Network network;
    AudioCodec codec;
    Network* GetNetwork() { return &network; }
    AudioCodec* GetAudioCodec() { return &codec; }
    void SetPowerSaveLevel(PowerSaveLevel) {}
};
''',
}

MAIN = r'''
#include "application.h"
#include "board.h"
// Before the define: libstdc++ headers do not compile under it.
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/ringbuf.h>
#include <array>
#define private public
#include "media_player.h"
#undef private
#include "hls_playlist.h"
#include "podcast_feed.h"
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)

std::mutex failed_mutex;
std::vector<std::string> failed;
std::atomic<uint32_t> last_position{0};

bool Eventually(const std::function<bool()>& done, int ms = 5000) {
    for (int i = 0; i < ms; i++) {
        if (done()) return true;
        vTaskDelay(1);
    }
    return false;
}
std::string Frames(int n) { return std::string(n * 100, 'F'); }
size_t Failures() { std::lock_guard<std::mutex> lock(failed_mutex); return failed.size(); }

int main(int argc, char** argv) {
    CHECK(argc == 2);
    std::string test = argv[1];
    auto& app = Application::GetInstance();
    auto& server = Server::Get();
    auto& player = MediaPlayer::GetInstance();
    player.Initialize({
        .can_play = [&]() { return app.GetDeviceState() == kDeviceStateIdle; },
        .on_change = []() {},
        .on_failed = [](const std::string& title) {
            std::lock_guard<std::mutex> lock(failed_mutex);
            failed.push_back(title);
        },
    });
    auto stopped = [&]() { return player.state() == MediaState::kStopped; };
    const Fields mp3 = {{"Content-Type", "audio/mpeg"}};
    const std::string song = "http://a/song.mp3";

    if (test == "position") {
        // Four minutes. Whole milliseconds a frame would end over a second short.
        for (bool aac : {false, true}) {
            const int frames = aac ? 11250 : 9188;
            server.pages[song] = {.headers = {{"Content-Type", aac ? "audio/aac" : "audio/mpeg"}},
                                  .body = Frames(frames)};
            app.audio.frames = 0;
            CHECK(player.Play({.url = song}));
            CHECK(Eventually([&]() { return app.audio.frames == frames; }));
            CHECK(Eventually(stopped));
            const int64_t expected = aac ? int64_t(frames) * 1024 * 1000 / 48000
                                         : int64_t(frames) * 1152 * 1000 / 44100;
            CHECK(std::abs(int64_t(player.position_ms_.load()) - expected) <= 1);
        }
        CHECK(Failures() == 0);
    } else if (test == "redirect_resume") {
        server.pages[song] = {.status = 302, .headers = {{"Location", "//b/file"}}};
        server.pages["http://b/file"] = {.headers = mp3, .body = Frames(2000), .break_at = 50000};
        CHECK(player.Play({.url = song}));
        CHECK(Eventually([&]() { return app.audio.frames > 0 && stopped(); }));
        CHECK(app.audio.frames == 2000);  // nothing lost or played twice
        auto requests = server.Requests();
        CHECK(requests.size() == 4);
        for (auto& r : requests) CHECK(r.headers["User-Agent"] == "AssistantCore/1.0");
        CHECK(requests[1].url == "http://b/file" && !requests[1].headers.count("Range"));
        CHECK(requests[3].url == "http://b/file");
        CHECK(requests[3].headers["Range"] == "bytes=50000-");
    } else if (test == "resume_without_range") {
        server.pages[song] = {.headers = mp3, .body = Frames(2000), .break_at = 50000,
                              .ranges = false};
        CHECK(player.Play({.url = song}));
        CHECK(Eventually([&]() { return app.audio.frames > 0 && stopped(); }));
        CHECK(app.audio.frames == 2000);
    } else if (test == "decode_error") {
        // Endless bytes that never decode: the connection must not stay open.
        server.pages[song] = {.headers = mp3, .body = std::string(5000, 'x'), .endless = true};
        CHECK(player.Play({.url = song, .title = "Noise", .live = true}));
        CHECK(Eventually([&]() { return Failures() == 1; }));
        CHECK(failed[0] == "Noise" && stopped());
        CHECK(Eventually([&]() { return server.open == 0; }));
        vTaskDelay(100);
        CHECK(server.Count(song) == 1);  // and it does not call again
    } else if (test == "refused" || test == "server_error" || test == "unsupported") {
        if (test == "refused") server.pages[song] = {.status = 404};
        if (test == "server_error") server.pages[song] = {.status = 503};
        if (test == "unsupported") {  // says it is a playlist, and is not
            server.pages[song] = {.headers = {{"Content-Type", "application/vnd.apple.mpegurl"}},
                                  .body = Frames(2000), .endless = true};
        }
        app.state = kDeviceStateSpeaking;  // "Playing it now"
        CHECK(player.Play({.url = song}));
        player.EndConversationAfterReply();
        CHECK(Eventually([&]() { return server.Count(song) > 0 && player.track_.url.empty(); }));
        vTaskDelay(100);
        CHECK(Failures() == 0 && app.toggles == 0);
        app.state = kDeviceStateListening;  // the reply has played: end, then tell
        CHECK(Eventually([&]() { return Failures() == 1; }));
        CHECK(failed[0] == "song.mp3" && stopped() && app.audio.frames == 0);
        CHECK(Eventually([&]() { return server.open == 0; }));
        CHECK(server.Count(song) == (test == "server_error" ? 6 : 1));
        CHECK(app.toggles == 1 && app.state == kDeviceStateIdle);
    } else if (test == "lyrics") {
        const std::string lrc = "http://a/song.lrc";
        server.pages[song] = {.headers = mp3, .body = Frames(2000), .endless = true};
        server.pages[lrc] = {.body = "[ti:x]\n[00:01.50]Một\r\n[00:03.00][00:05]Hai\n"};
        CHECK(player.Play({.url = song, .lyrics_url = lrc, .live = true}));
        CHECK(Eventually([&]() { return player.HasLyrics(); }));
        int index;
        std::string current, next;
        player.GetLyrics(1500, &index, &current, &next);
        CHECK(index == 0 && current == "Một" && next == "Hai");
        // A stream by mistake: given up at 64 KB, and the song still plays.
        server.pages[lrc] = {.body = Frames(100), .endless = true};
        CHECK(player.Play({.url = song, .lyrics_url = lrc, .live = true}));
        int before = app.audio.frames;
        CHECK(Eventually([&]() { return app.audio.frames > before + 100; }));
        CHECK(!player.HasLyrics());
    } else if (test == "stop_wins_over_rejoin") {
        MediaTrack track{.url = song, .live = true};
        server.pages[song] = {.headers = mp3, .body = Frames(2000), .endless = true};
        CHECK(player.Play(track));
        uint32_t session = player.session_;
        player.Stop();
        player.Restart(track, session);  // the decode task was about to rejoin
        CHECK(Eventually(stopped));
        vTaskDelay(100);
        CHECK(stopped() && !player.track_.live && player.track_.url.empty());
    } else if (test == "live_rejoin") {
        server.pages[song] = {.headers = mp3, .body = Frames(2000), .endless = true};
        CHECK(player.Play({.url = song, .live = true}));
        CHECK(Eventually([&]() { return app.audio.frames > 100; }));
        app.state = kDeviceStateListening;
        CHECK(Eventually([&]() { return player.state() == MediaState::kPaused; }));
        vTaskDelay(150);
        app.state = kDeviceStateIdle;
        CHECK(Eventually([&]() { return server.Count(song) == 2; }));
        CHECK(Eventually([&]() { return player.state() == MediaState::kPlaying; }));
        CHECK(server.open == 1 && Failures() == 0);
    } else if (test == "failure_after_song") {
        // The old song's last frame must not make a dead link look played.
        server.pages[song] = {.headers = mp3, .body = Frames(2000), .endless = true};
        server.pages["http://a/dead"] = {.status = 404};
        CHECK(player.Play({.url = song, .live = true}));
        CHECK(Eventually([&]() { return app.audio.frames > 100; }));
        std::atomic<bool> swapped{false};
        app.audio.on_push = [&]() {
            if (!swapped.exchange(true)) player.Play({.url = "http://a/dead"});
        };
        CHECK(Eventually([&]() { return Failures() == 1; }));
        CHECK(failed[0] == "dead" && player.position_ms_ == 0);
    } else if (test == "ends_the_conversation") {
        // Asked for in a conversation, over a dead link that is still reported.
        server.pages["http://a/dead"] = {.status = 404};
        server.pages[song] = {.headers = mp3, .body = Frames(2000)};
        app.state = kDeviceStateSpeaking;
        CHECK(player.Play({.url = "http://a/dead"}));
        player.EndConversationAfterReply();
        CHECK(Eventually([&]() { return server.Count("http://a/dead") == 1 && player.track_.url.empty(); }));
        CHECK(player.Play({.url = song}));
        player.EndConversationAfterReply();
        vTaskDelay(100);
        CHECK(app.toggles == 0 && app.audio.frames == 0);
        app.state = kDeviceStateListening;  // the reply has played
        CHECK(Eventually([&]() { return app.audio.frames == 2000 && stopped(); }));
        CHECK(app.toggles == 1 && Failures() == 0);  // the dead link is old news
    } else if (test == "hls_parser") {
        HlsPlaylist list;
        CHECK(ParseHlsPlaylist("\xEF\xBB\xBF#EXTM3U\r\n#EXT-X-STREAM-INF:BANDWIDTH=72000\r\n"
                               "lo.m3u8?a=1\r\n#EXT-X-STREAM-INF:BANDWIDTH=9\r\nhi.m3u8", &list));
        CHECK(list.variant == "lo.m3u8?a=1" && list.segments.empty());
        CHECK(ParseHlsPlaylist("#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXT-X-MEDIA-SEQUENCE:5000000000\n"
                               "#EXT-X-KEY:METHOD=NONE\n#EXTINF:1.984,\n\na.ts\n#EXTINF:2,x\nb.ts\n", &list));
        CHECK(list.sequence == 5000000000 && list.target_ms == 2000 && !list.ended);
        CHECK(list.segments == std::vector<std::string>({"a.ts", "b.ts"}));
        const std::string media = "#EXTM3U\n#EXT-X-TARGETDURATION:2\n";
        CHECK(ParseHlsPlaylist(media + "a.ts\n#EXT-X-ENDLIST", &list) && list.ended);
        CHECK(!ParseHlsPlaylist(media + "#EXT-X-KEY:METHOD=AES-128,URI=\"k\"\na.ts\n", &list));
        CHECK(!ParseHlsPlaylist(media + "#EXT-X-MAP:URI=\"init.mp4\"\na.m4s\n", &list));
        CHECK(!ParseHlsPlaylist("#EXTM3U\nhttp://a/song.mp3\n", &list));
        CHECK(!ParseHlsPlaylist("<html>", &list) && !ParseHlsPlaylist("", &list));
        CHECK(ResolveUrl("http://a/x/list.m3u8?u=/q/r", "s.ts?t=1") == "http://a/x/s.ts?t=1");
        CHECK(ResolveUrl("http://a/x/list.m3u8", "/s.ts") == "http://a/s.ts");
        CHECK(ResolveUrl("http://a?u=/q", "s.ts") == "http://a/s.ts");
    } else if (test.starts_with("hls")) {
        const std::string master = "http://a/vov.m3u8", dir = "http://cdn/live/";
        const Fields m3u8 = {{"Content-Type", "application/x-mpegURL"}};
        const Fields ts = {{"Content-Type", "video/MP2T"}};
        auto media = [](int first, int count, const std::string& query = "", bool ended = false) {
            std::string text = "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-MEDIA-SEQUENCE:" +
                               std::to_string(first) + "\n";
            for (int i = first; i < first + count; i++) {
                text += "#EXTINF:1.0,\n" + std::to_string(i) + ".ts" + query + "\n";
            }
            return text + (ended ? "#EXT-X-ENDLIST\n" : "");
        };
        auto segments = [&]() {
            std::string names;
            for (auto& r : server.Requests()) {
                auto name = HlsSegmentName(r.url);
                if (name.ends_with(".ts")) names += name.substr(dir.size(), name.size() - dir.size() - 3) + " ";
            }
            return names;
        };
        server.pages[master] = {.headers = m3u8, .body = "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=72000\n" + dir + "list.m3u8?s=1\n"};
        for (int i = 0; i < 40; i++) {
            for (auto q : {"", "?s=1", "?s=2"}) {
                server.pages[dir + std::to_string(i) + ".ts" + q] = {.headers = ts, .body = Frames(200)};
            }
        }
        auto& list = server.pages[dir + "list.m3u8?s=1"];
        list = {.headers = m3u8, .body = media(1, 5)};
        // The window moves on a segment with every request.
        int first = 1;
        auto moves = [&](Page& page) { page.body = media(++first, 5); };
        MediaTrack track{.url = master, .title = "VOV", .live = true};

        if (test == "hls_live") {
            list.on_open = moves;
            track.live = false;  // a pasted link: the playlist tells it is live
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return segments().starts_with("3 4 5 6 7 8 "); }));
            // The host plays faster than live: buffering between two segments.
            CHECK(!stopped() && player.GetStatus().live && app.audio.frames >= 1000);
            CHECK(server.Count(master) == 1 && server.open <= 1 && Failures() == 0);
            player.Stop();
            CHECK(Eventually([&]() { return server.open == 0 && stopped(); }));
        } else if (test == "hls_expired") {
            // The session in the link dies: a new one, numbered anew, goes on
            // after the last segment.
            list.on_open = [&](Page& page) { page = {.status = 403}; };
            server.pages[dir + "list.m3u8?s=2"] = {.headers = m3u8, .body = media(3, 5, "?s=2")};
            server.pages[master].on_open = [&](Page& page) {
                page.body = "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\n" + dir + "list.m3u8?s=2\n";
            };
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return segments() == "3 4 5 6 7 "; }));
            CHECK(server.Count(master) == 2 && !stopped());
        } else if (test == "hls_missing_segment") {
            // Gone from the server, and one that breaks off: neither plays twice.
            server.pages[dir + "4.ts"] = {.status = 404};
            server.pages[dir + "5.ts"].break_at = 5000;
            list.on_open = moves;
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return segments().starts_with("3 4 5 6 7 "); }));
            CHECK(server.Count(master) == 1);
        } else if (test == "hls_stalled") {
            // The playlist stops moving: asked again from the start, then given up.
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return stopped() && server.Count(master) > 1; }, 15000));
            CHECK(segments() == "3 4 5 " && app.audio.frames == 600);
            CHECK(server.Count(master) == 6 && server.open == 0 && Failures() == 0);
        } else if (test == "hls_ended") {
            list.body = media(1, 5, "", true);
            CHECK(player.Play({.url = master}));
            CHECK(Eventually([&]() { return app.audio.frames == 1000 && stopped(); }));
            CHECK(segments() == "1 2 3 4 5 " && !player.GetStatus().live && Failures() == 0);
        } else if (test == "hls_encrypted") {
            list.body = "#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\"\n1.ts\n";
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return Failures() == 1; }));
            CHECK(failed[0] == "VOV" && server.Requests().size() == 2);
        } else if (test == "hls_rejoin") {
            list.on_open = moves;
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames > 100; }));
            app.state = kDeviceStateListening;
            CHECK(Eventually([&]() { return player.state() == MediaState::kPaused; }));
            vTaskDelay(150);
            app.state = kDeviceStateIdle;
            CHECK(Eventually([&]() { return server.Count(master) == 2; }));
            CHECK(Eventually([&]() { return player.state() == MediaState::kPlaying; }));
        } else {
            CHECK(false);
        }
    } else if (test == "feed_parser") {
        CHECK(XmlText(" <![CDATA[ Tin &amp; b\u00e0n ]]>\n") == "Tin & b\u00e0n");
        CHECK(XmlText("&quot;A&quot; &#39;b&#x27; &#7841; &#128512; R&D; &;") ==
              "\"A\" 'b' \u1ea1 \U0001F600 R&D; &;");
        PodcastEpisode e;
        std::string text = "<rss><channel><title>Show</title><itunes:x/><item ><itunes:title>No</itunes:title>"
                           "<title>One</title><enclosure length='1' url='http://a/1.mp3?x=1&amp;y=2' type='audio/mpeg'/>"
                           "</item><item><title>Text</title></item><item><title>Film</title>"
                           "<enclosure url=\"http://a/v.mp4\" type=\"video/mp4\"/></item><item><title>Cut";
        CHECK(TakePodcastItem(&text, &e) && e.title == "One" && e.url == "http://a/1.mp3?x=1&y=2");
        CHECK(TakePodcastItem(&text, &e) && e.title == "Text" && e.url.empty());
        CHECK(TakePodcastItem(&text, &e) && e.title == "Film" && e.url.empty());
        CHECK(!TakePodcastItem(&text, &e) && text == "<item><title>Cut");
        CHECK(ParsePodcastDuration("00:26:54") == 1614 && ParsePodcastDuration("1:02:03") == 3723);
        CHECK(ParsePodcastDuration("11:16") == 676 && ParsePodcastDuration("95") == 95);
        CHECK(ParsePodcastDuration("") == 0 && ParsePodcastDuration("5 min") == 0);
        text = "<item><itunes:duration> 00:01:41 </itunes:duration><enclosure url='http://a/2.mp3'/></item>";
        CHECK(TakePodcastItem(&text, &e) && e.duration_s == 101 && e.url == "http://a/2.mp3");
        text = "</item><item><enclosure url=></item>";
        CHECK(TakePodcastItem(&text, &e) && e.url.empty() && TakePodcastItem(&text, &e) && e.url.empty());
    } else if (test.starts_with("feed")) {
        const std::string rss = "http://a/rss";
        auto items = [](int newest, int count) {
            std::string text = "<?xml version=\"1.0\"?><rss><channel><title>Show</title>";
            for (int i = newest; i > newest - count; i--) {
                auto n = std::to_string(i);
                text += "<item><title><![CDATA[Tin " + n + "]]></title><itunes:duration>02:0" + std::to_string(i % 10) + "</itunes:duration><enclosure url=\"http://a/" + n +
                        ".mp3\" type=\"audio/mpeg\"/></item>\n";
            }
            return text + "</channel></rss>";
        };
        for (int i = 1; i <= 12; i++) {
            server.pages["http://a/" + std::to_string(i) + ".mp3"] = {.headers = mp3, .body = Frames(600)};
        }
        auto& feed = server.pages[rss];
        feed = {.headers = {{"Content-Type", "application/rss+xml; charset=utf-8"}}, .body = items(9, 9)};
        auto played = [&]() {
            std::string names;
            for (auto& r : server.Requests()) if (r.url != rss) names += r.url.substr(9) + " ";
            return names;
        };
        MediaTrack track{.url = rss, .title = "Show"};

        if (test == "feed_newest") {
            feed.endless = true;  // 5 MB of older episodes: not read to the end
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames == 600 && stopped(); }));
            CHECK(played() == "9.mp3 " && server.Count(rss) == 1 && Failures() == 0);
            CHECK(player.GetStatus().title == "Tin 9" && player.GetStatus().duration_ms == 129000);
        } else if (test == "feed_older_and_resume") {
            feed.headers.clear();  // told by its first bytes
            server.pages["http://a/7.mp3"].break_at = 5000;  // goes on in the episode, not the feed
            track.episode = 2;
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames == 600 && stopped(); }));
            CHECK(played() == "7.mp3 7.mp3 " && server.Count(rss) == 1);
        } else if (test == "feed_goes_on") {
            // A newer item comes out meanwhile: none is played twice.
            feed.on_open = [&](Page& page) { page.body = items(10, 10); };
            track.follow = 2;
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames == 1800 && stopped(); }));
            CHECK(played() == "9.mp3 8.mp3 7.mp3 " && Failures() == 0);
        } else if (test == "feed_skip") {
            // What SkipMedia() does: count from the episode that plays.
            feed.on_open = [&](Page& page) { page.body = items(12, 12); };  // three newer ones by now
            auto skip = [&](int step) {
                auto t = player.GetTrack();
                CHECK(t.in_list && t.from_url.starts_with("http://a/") && t.episode == 0);
                t.episode += step;
                CHECK(player.Play(t));
            };
            auto on = [&](const char* title) {
                return Eventually([&]() { return player.GetStatus().title == title && app.audio.frames > 0; });
            };
            for (int i = 1; i <= 12; i++) server.pages["http://a/" + std::to_string(i) + ".mp3"].endless = true;
            CHECK(player.Play(track) && on("Tin 9") && player.GetStatus().source == "Show");
            skip(1); CHECK(on("Tin 8"));
            skip(2); CHECK(on("Tin 6"));
            skip(-1); CHECK(on("Tin 7"));
            skip(-3); CHECK(on("Tin 10"));
            skip(-9); CHECK(on("Tin 12"));  // no newer one than the newest
            skip(-1); CHECK(Eventually([&]() { return server.Count("http://a/12.mp3") == 2; }));
            skip(0); CHECK(Eventually([&]() { return server.Count("http://a/12.mp3") == 3; }));
            skip(50); CHECK(Eventually(stopped));
            vTaskDelay(100);
            CHECK(Failures() == 0 && player.GetTrack().url.empty());
        } else if (test == "feed_runs_out") {
            feed.body = items(2, 2);
            track.follow = 9;
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames == 1200 && server.Count(rss) == 3 && stopped(); }));
            vTaskDelay(100);
            CHECK(played() == "2.mp3 1.mp3 " && Failures() == 0);
        } else if (test == "feed_without_episode") {
            track.episode = 20;
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return Failures() == 1; }));
            CHECK(failed[0] == "Show" && played().empty() && server.Count(rss) == 1);
        } else if (test == "feed_broken_off") {
            feed.break_at = 60;  // the first time only
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames == 600 && stopped(); }));
            CHECK(played() == "9.mp3 " && server.Count(rss) == 2);
        } else if (test == "feed_empty_once") {
            feed.body.clear();
            feed.on_open = [&](Page& page) { page.body = items(9, 9); };
            CHECK(player.Play(track));
            CHECK(Eventually([&]() { return app.audio.frames == 600 && stopped(); }));
            CHECK(played() == "9.mp3 " && server.Count(rss) == 2 && Failures() == 0);
        } else {
            CHECK(false);
        }
    } else if (test == "user_pause") {
        CHECK(!player.SetPaused(true));  // nothing on
        server.pages[song] = {.headers = mp3, .body = Frames(600), .endless = true};
        CHECK(player.Play({.url = song}));
        CHECK(Eventually([&]() { return player.state() == MediaState::kPlaying; }));
        auto quiet = [&]() {
            if (!Eventually([&]() { return player.state() == MediaState::kPaused; })) return false;
            vTaskDelay(50);
            const int frames = app.audio.frames;
            vTaskDelay(100);
            return app.audio.frames == frames;
        };
        CHECK(player.SetPaused(true) && quiet());
        CHECK(player.GetStatus().user_paused && player.IsActive() && !player.NeedsPower());
        app.state = kDeviceStateListening;  // a conversation does not end it
        vTaskDelay(50);
        app.state = kDeviceStateIdle;
        CHECK(quiet());
        const auto position = player.position_ms_.load();
        CHECK(player.SetPaused(false));
        CHECK(Eventually([&]() { return player.position_ms_.load() > position; }));
        CHECK(player.state() == MediaState::kPlaying && player.NeedsPower());
        CHECK(Eventually([&]() { return server.Count(song) == 2; }));
        CHECK(server.Requests()[1].headers.count("Range"));  // from where it was
        CHECK(player.SetPaused(true) && quiet());
        CHECK(player.SetPaused(false));
        // Paused by voice: the conversation had paused it already.
        CHECK(Eventually([&]() { return player.state() == MediaState::kPlaying; }));
        app.state = kDeviceStateListening;
        CHECK(Eventually([&]() { return player.state() == MediaState::kPaused; }));
        for (auto& bar : player.spectrum_) bar.store(200);
        CHECK(player.SetPaused(true));
        CHECK(Eventually([&]() { return player.spectrum_[0] == 0 && player.spectrum_[15] == 0; }));
        app.state = kDeviceStateIdle;
        CHECK(quiet());
        CHECK(player.Play({.url = song}));  // a new track plays
        CHECK(Eventually([&]() { return player.state() == MediaState::kPlaying; }));
        CHECK(player.SetPaused(true));
        CHECK(Eventually(stopped, 10000));  // forgotten: kUserPauseUs is short here
        CHECK(!player.GetStatus().user_paused && Failures() == 0);
    } else if (test == "paused_connection") {
        // A paused track holds no connection: unread, it would take the Wi-Fi
        // buffers from the conversation. Then it goes on without a gap.
        const std::string list = "http://h/all.m3u8";
        const std::string segment = "http://h/1.aac";
        server.pages[list] = {.headers = {{"Content-Type", "application/vnd.apple.mpegurl"}},
                              .body = "#EXTM3U\n#EXT-X-TARGETDURATION:9\n#EXTINF:9,\n1.aac\n#EXT-X-ENDLIST\n"};
        for (bool hls : {false, true}) {
            for (bool ranges : {true, false}) {
                const std::string url = hls ? segment : song;
                server.pages[url] = {
                    .headers = {{"Content-Type", hls ? "audio/aac" : "audio/mpeg"}},
                    .body = Frames(6000),
                    .ranges = ranges};
                app.audio.frames = 0;
                const int before = server.Count(url);
                app.state = kDeviceStateSpeaking;  // the assistant starts it
                CHECK(player.Play({.url = hls ? list : song}));
                CHECK(Eventually([&]() { return server.Count(url) == before + 1; }));
                CHECK(Eventually([&]() { return server.open == 0; }));
                vTaskDelay(300);
                CHECK(server.open == 0 && server.Count(url) == before + 1);
                CHECK(app.audio.frames == 0);
                app.state = kDeviceStateIdle;
                CHECK(Eventually([&]() { return app.audio.frames > 100; }));
                app.state = kDeviceStateListening;  // the wake word
                CHECK(Eventually([&]() { return server.open == 0; }));
                app.state = kDeviceStateIdle;
                CHECK(Eventually(stopped, 10000));
                // The one being played when the wake word came may be dropped.
                CHECK(app.audio.frames >= 5999 && app.audio.frames <= 6000);
                CHECK(Failures() == 0);
            }
        }
    } else if (test == "slow_lyrics") {
        const std::string lrc = "http://a/song.lrc";
        server.pages[song] = {.headers = mp3, .body = Frames(2000)};
        server.pages[lrc] = {.body = std::string(50000, 'x'), .trickle_ms = 20};
        CHECK(player.Play({.url = song, .lyrics_url = lrc}));
        CHECK(Eventually([&]() { return app.audio.frames == 2000; }, 2000));
    } else {
        CHECK(false);
    }
    _Exit(0);
}
'''


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class MediaPlayerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        directory = pathlib.Path(tmp.name)
        for name, text in HEADERS.items():
            path = directory / name
            path.parent.mkdir(exist_ok=True)
            path.write_text(text)
        source = (PLAYER / "media_player.cc").read_text()
        # Shorter waits, same logic.
        for name, value in (("int kRetryDelayMs", "20"), ("int kLyricsTimeoutMs", "300"),
                            ("int64_t kLiveRejoinUs", "50 * 1000"),
                            ("int64_t kHlsStallUs", "0"), ("int64_t kUserPauseUs", "1500 * 1000")):
            source, count = re.subn(rf"(constexpr {re.escape(name)} = )[^;]+;", rf"\g<1>{value};",
                                    source)
            assert count == 1, name
        # Next to the test's headers, or "board.h" would be the firmware's.
        (directory / "media_player.cc").write_text(source)
        (directory / "media_player.h").write_text((PLAYER / "media_player.h").read_text())
        for name in ("hls_playlist.h", "podcast_feed.h"):
            (directory / name).write_text((PLAYER / name).read_text())
        (directory / "main.cc").write_text(MAIN)
        cls.binary = str(directory / "test")
        build = subprocess.run(
            ["c++", "-std=c++23", "-g", "-fsanitize=address,undefined",
             "-fno-sanitize-recover=undefined", "-pthread", f"-I{directory}",
             str(directory / "media_player.cc"), str(directory / "main.cc"), "-o", cls.binary],
            capture_output=True, text=True)
        assert build.returncode == 0, build.stderr

    def run_case(self, name):
        result = subprocess.run([self.binary, name], capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_position_does_not_drift(self):
        self.run_case("position")

    def test_resumes_behind_a_redirect(self):
        self.run_case("redirect_resume")

    def test_resumes_without_range_support(self):
        self.run_case("resume_without_range")

    def test_drops_the_connection_after_a_decode_error(self):
        self.run_case("decode_error")

    def test_reports_a_dead_link_once(self):
        self.run_case("refused")

    def test_retries_a_server_error(self):
        self.run_case("server_error")

    def test_reports_a_playlist(self):
        self.run_case("unsupported")

    def test_lyrics_are_bounded(self):
        self.run_case("lyrics")

    def test_stop_wins_over_a_live_rejoin(self):
        self.run_case("stop_wins_over_rejoin")

    def test_live_rejoins_after_a_conversation(self):
        self.run_case("live_rejoin")

    def test_ends_the_conversation_for_the_track(self):
        self.run_case("ends_the_conversation")

    def test_slow_lyrics_do_not_hold_the_song(self):
        self.run_case("slow_lyrics")

    def test_reports_a_dead_link_after_a_song(self):
        self.run_case("failure_after_song")

    def test_reads_hls_playlists(self):
        self.run_case("hls_parser")

    def test_follows_live_hls(self):
        self.run_case("hls_live")

    def test_renews_an_expired_hls_link(self):
        self.run_case("hls_expired")

    def test_goes_past_a_missing_hls_segment(self):
        self.run_case("hls_missing_segment")

    def test_gives_up_on_a_stalled_hls_playlist(self):
        self.run_case("hls_stalled")

    def test_plays_a_whole_hls_programme(self):
        self.run_case("hls_ended")

    def test_reports_encrypted_hls(self):
        self.run_case("hls_encrypted")

    def test_live_hls_rejoins_after_a_conversation(self):
        self.run_case("hls_rejoin")

    def test_reads_podcast_feeds(self):
        self.run_case("feed_parser")

    def test_plays_the_newest_episode(self):
        self.run_case("feed_newest")

    def test_resumes_an_older_episode(self):
        self.run_case("feed_older_and_resume")

    def test_goes_on_with_older_episodes(self):
        self.run_case("feed_goes_on")

    def test_skips_between_episodes(self):
        self.run_case("feed_skip")

    def test_holds_no_connection_while_paused(self):
        self.run_case("paused_connection")

    def test_pauses_for_the_user(self):
        self.run_case("user_pause")

    def test_stops_quietly_after_the_last_episode(self):
        self.run_case("feed_runs_out")

    def test_reports_a_missing_episode(self):
        self.run_case("feed_without_episode")

    def test_asks_again_for_an_empty_feed(self):
        self.run_case("feed_empty_once")

    def test_asks_again_for_a_broken_off_feed(self):
        self.run_case("feed_broken_off")


if __name__ == "__main__":
    unittest.main()
