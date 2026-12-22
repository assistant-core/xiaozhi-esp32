#include "media_player.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "dl_rfft.h"
#include "esp_ae_rate_cvt.h"
#include "esp_audio_simple_dec.h"
#include "impl/esp_aac_dec.h"
#include "impl/esp_mp3_dec.h"

#define TAG "MediaPlayer"

namespace {

constexpr size_t kRingBytes = 192 * 1024;      // ~12 s of 128 kbit/s
constexpr size_t kPrebufferBytes = 32 * 1024;  // before the first sound
constexpr size_t kRebufferBytes = 16 * 1024;   // after running dry
constexpr size_t kHttpChunk = 4096;
constexpr size_t kInputBytes = 8 * 1024;
constexpr uint32_t kTaskStack = 8 * 1024;
constexpr int kHttpTimeoutMs = 10000;
constexpr int kMaxRedirects = 5;
constexpr int kMaxStreamFailures = 5;
constexpr int kRetryDelayMs = 1500;
constexpr size_t kMaxSkipBytes = 4 * 1024 * 1024;  // to resume a file without Range
constexpr size_t kMaxLyricsBytes = 64 * 1024;
constexpr int kLyricsTimeoutMs = 3000;  // for each step and for the text: the music waits
constexpr int64_t kLiveRejoinUs = 2 * 1000 * 1000;
constexpr uint32_t kSpeakerLagMs = 120;  // playback queue and I2S DMA
constexpr int kFftPoints = 512;
constexpr int64_t kSpectrumPeriodUs = 66 * 1000;  // ~15 frames a second
constexpr int64_t kEndWithoutReplyUs = 8 * 1000 * 1000;
constexpr int64_t kEndGiveUpUs = 30 * 1000 * 1000;

bool StartsWith(const std::string& s, const char* prefix) {
    return s.compare(0, strlen(prefix), prefix) == 0;
}

std::string Lower(std::string s) {
    for (auto& c : s) {
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

// A Location header may be relative to the server.
std::string ResolveLocation(const std::string& base, const std::string& location) {
    if (StartsWith(location, "http://") || StartsWith(location, "https://")) {
        return location;
    }
    auto scheme_end = base.find("://");
    if (scheme_end == std::string::npos) {
        return location;
    }
    if (StartsWith(location, "//")) {
        return base.substr(0, scheme_end + 1) + location;  // same scheme, another host
    }
    auto host_end = base.find('/', scheme_end + 3);
    std::string origin = host_end == std::string::npos ? base : base.substr(0, host_end);
    if (!location.empty() && location[0] == '/') {
        return origin + location;
    }
    auto last_slash = base.rfind('/');
    if (last_slash == std::string::npos || last_slash < scheme_end + 3) {
        return origin + "/" + location;
    }
    return base.substr(0, last_slash + 1) + location;
}

// "[mm:ss.xx]", "[mm:ss:xx]" or "[mm:ss]" at text; returns the tag's length.
size_t ParseTimeTag(const char* text, uint32_t* ms) {
    if (text[0] != '[' || !isdigit(static_cast<unsigned char>(text[1]))) {
        return 0;
    }
    unsigned minutes = 0;
    unsigned seconds = 0;
    unsigned fraction = 0;
    int fraction_digits = 0;
    const char* p = text + 1;
    while (isdigit(static_cast<unsigned char>(*p))) {
        minutes = minutes * 10 + (*p++ - '0');
    }
    if (*p++ != ':' || !isdigit(static_cast<unsigned char>(*p))) {
        return 0;
    }
    while (isdigit(static_cast<unsigned char>(*p))) {
        seconds = seconds * 10 + (*p++ - '0');
    }
    if (*p == '.' || *p == ':') {
        p++;
        while (isdigit(static_cast<unsigned char>(*p))) {
            if (fraction_digits < 3) {
                fraction = fraction * 10 + (*p - '0');
                fraction_digits++;
            }
            p++;
        }
    }
    if (*p != ']') {
        return 0;
    }
    while (fraction_digits > 0 && fraction_digits < 3) {
        fraction *= 10;
        fraction_digits++;
    }
    *ms = (minutes * 60 + seconds) * 1000 + fraction;
    return p + 1 - text;
}

}  // namespace

const char* MediaPlayer::CodecName(Codec codec) {
    switch (codec) {
        case Codec::kMp3: return "MP3";
        case Codec::kAac: return "AAC";
        case Codec::kUnsupported: return "unsupported";
        default: return "unknown";
    }
}

MediaPlayer& MediaPlayer::GetInstance() {
    static MediaPlayer instance;
    return instance;
}

void MediaPlayer::Initialize(Config config) {
    if (ring_ != nullptr) {
        return;
    }
    config_ = std::move(config);
    ring_ = xRingbufferCreateWithCaps(kRingBytes, RINGBUF_TYPE_BYTEBUF, MALLOC_CAP_SPIRAM);
    if (ring_ == nullptr) {
        ESP_LOGE(TAG, "No PSRAM for the stream buffer");
        return;
    }
    // MP3 and AAC only: the default set (FLAC, Vorbis, M4A, TS...) would add
    // half a megabyte to the app. Registering twice is harmless.
    esp_mp3_dec_register();
    esp_aac_dec_register();

    // Stacks in PSRAM: neither task touches flash. Decoding is on core 1,
    // away from Wi-Fi.
    xTaskCreatePinnedToCoreWithCaps(SourceEntry, "media_src", kTaskStack, this, 4, &source_task_,
                                    0, MALLOC_CAP_SPIRAM);
    xTaskCreatePinnedToCoreWithCaps(DecodeEntry, "media_dec", kTaskStack, this, 5, &decode_task_,
                                    1, MALLOC_CAP_SPIRAM);
}

bool MediaPlayer::Play(MediaTrack track) {
    if (ring_ == nullptr ||
        !(StartsWith(track.url, "http://") || StartsWith(track.url, "https://"))) {
        return false;
    }
    if (track.title.empty()) {
        auto slash = track.url.rfind('/');
        track.title = slash == std::string::npos ? track.url : track.url.substr(slash + 1);
    }
    ESP_LOGI(TAG, "Play %s: %s", track.title.c_str(), track.url.c_str());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        StartLocked(std::move(track));
    }
    xTaskNotifyGive(source_task_);
    xTaskNotifyGive(decode_task_);
    return true;
}

void MediaPlayer::Restart(const MediaTrack& track, uint32_t session) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_.load() != session) {
            return;
        }
        StartLocked(track);
    }
    xTaskNotifyGive(source_task_);
    xTaskNotifyGive(decode_task_);
}

void MediaPlayer::StartLocked(MediaTrack track) {
    track_ = std::move(track);
    title_ = track_.title;
    lyrics_.clear();
    live_.store(track_.live);
    position_ms_.store(0);
    session_.fetch_add(1);
}

void MediaPlayer::Stop() {
    if (ring_ == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        track_ = MediaTrack();
        lyrics_.clear();
        session_.fetch_add(1);
    }
    end_after_reply_.store(false);
    xTaskNotifyGive(source_task_);
    xTaskNotifyGive(decode_task_);
}

void MediaPlayer::EndConversationAfterReply() {
    end_after_reply_.store(true);
    xTaskNotifyGive(decode_task_);
}

MediaPlayer::Status MediaPlayer::GetStatus() const {
    Status status;
    status.state = state_.load();
    status.live = live_.load();
    uint32_t position = position_ms_.load();
    status.position_ms = position > kSpeakerLagMs ? position - kSpeakerLagMs : 0;
    std::lock_guard<std::mutex> lock(mutex_);
    status.title = title_;
    return status;
}

bool MediaPlayer::HasLyrics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !lyrics_.empty();
}

void MediaPlayer::GetLyrics(uint32_t position_ms, int* index, std::string* current,
                            std::string* next) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::upper_bound(
        lyrics_.begin(), lyrics_.end(), position_ms,
        [](uint32_t ms, const LyricLine& line) { return ms < line.time_ms; });
    int i = static_cast<int>(it - lyrics_.begin()) - 1;
    *index = i;
    current->clear();
    next->clear();
    if (i >= 0) {
        *current = lyrics_[i].text;
    }
    // The next line that has words.
    for (size_t j = i + 1; j < lyrics_.size(); j++) {
        if (!lyrics_[j].text.empty()) {
            *next = lyrics_[j].text;
            break;
        }
    }
}

void MediaPlayer::GetSpectrum(uint8_t bars[kSpectrumBars]) const {
    for (int i = 0; i < kSpectrumBars; i++) {
        bars[i] = spectrum_[i].load(std::memory_order_relaxed);
    }
}

void MediaPlayer::SetState(MediaState state) {
    MediaState previous = state_.exchange(state);
    if (previous == state) {
        return;
    }
    ESP_LOGI(TAG, "State: %s", MediaStateName(state));
    const bool streaming = state == MediaState::kBuffering || state == MediaState::kPlaying;
    if (streaming && (previous == MediaState::kStopped || previous == MediaState::kPaused)) {
        // Modem sleep would starve the stream. A track starts, or one goes on
        // after a conversation, whose end set the low power level. Not after
        // a rebuffer: on the Assistant Core boards this also wakes the screen.
        Application::GetInstance().Schedule(
            []() { Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::PERFORMANCE); });
    } else if (state == MediaState::kStopped) {
        for (auto& bar : spectrum_) {
            bar.store(0, std::memory_order_relaxed);
        }
        Application::GetInstance().Schedule([]() {
            if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
                Board::GetInstance().SetPowerSaveLevel(PowerSaveLevel::LOW_POWER);
            }
        });
    }
    if (config_.on_change) {
        config_.on_change();
    }
}

bool MediaPlayer::WaitFor(uint32_t session, const std::function<bool()>& done, int timeout_ms) {
    int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    while (session_.load() == session) {
        if (done()) {
            return true;
        }
        if (timeout_ms >= 0 && esp_timer_get_time() > deadline) {
            return false;
        }
        CheckEndConversation();
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
    }
    return false;
}

size_t MediaPlayer::RingFill() const {
    return kRingBytes - xRingbufferGetCurFreeSize(ring_);
}

void MediaPlayer::FlushRing() {
    size_t size = 0;
    void* item;
    while ((item = xRingbufferReceiveUpTo(ring_, &size, 0, kRingBytes)) != nullptr) {
        vRingbufferReturnItem(ring_, item);
    }
}

// The conversation that asked for the track goes on in realtime mode until
// something closes it. Close it once the assistant's reply has played, or
// after a few seconds if no reply comes.
void MediaPlayer::CheckEndConversation() {
    if (!end_after_reply_.load()) {
        saw_speaking_ = false;
        end_armed_us_ = 0;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (end_armed_us_ == 0) {
        end_armed_us_ = now;
    }
    auto& app = Application::GetInstance();
    auto state = app.GetDeviceState();
    if (state == kDeviceStateSpeaking) {
        saw_speaking_ = true;
    }
    bool done = state == kDeviceStateIdle || now - end_armed_us_ > kEndGiveUpUs;
    if (!done && state == kDeviceStateListening &&
        (saw_speaking_ || now - end_armed_us_ > kEndWithoutReplyUs) &&
        app.GetAudioService().IsPlaybackIdle()) {
        ESP_LOGI(TAG, "Ending the conversation for the track");
        app.Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateListening) {
                app.ToggleChatState();
            }
        });
        done = true;
    }
    if (done) {
        end_after_reply_.store(false);
    }
}

void MediaPlayer::SourceEntry(void* arg) { static_cast<MediaPlayer*>(arg)->SourceLoop(); }

void MediaPlayer::DecodeEntry(void* arg) { static_cast<MediaPlayer*>(arg)->DecodeLoop(); }

void MediaPlayer::SourceLoop() {
    uint32_t session = 0;
    while (true) {
        while (session_.load() == session) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
        session = session_.load();
        MediaTrack track;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            track = track_;
        }
        source_ack_.store(session);
        xTaskNotifyGive(decode_task_);
        if (track.url.empty()) {
            continue;
        }
        // Write nothing until the decode task has emptied the ring buffer.
        while (session_.load() == session && flushed_.load() != session) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
        }
        if (session_.load() != session) {
            continue;
        }
        if (!track.lyrics_url.empty()) {
            FetchLyrics(track.lyrics_url, session);
        }
        Stream(track, session);
        if (session_.load() == session) {
            source_done_.store(session);
            xTaskNotifyGive(decode_task_);
        }
    }
}

void MediaPlayer::Stream(const MediaTrack& track, uint32_t session) {
    auto network = Board::GetInstance().GetNetwork();
    auto buffer = std::unique_ptr<char, decltype(&heap_caps_free)>(
        static_cast<char*>(heap_caps_malloc(kHttpChunk, MALLOC_CAP_SPIRAM)), heap_caps_free);
    if (!buffer) {
        return;
    }
    size_t received = 0;
    size_t total = 0;  // 0 when unknown or live
    int failures = 0;
    std::string url = track.url;

    while (SourceWanted(session)) {
        auto http = network->CreateHttp(0);
        http->SetTimeout(kHttpTimeoutMs);
        // Rejoining a file where it broke off. Never on live radio, some
        // servers answer a Range with an error.
        bool ranged = !track.live && received > 0;

        int status = 0;
        bool opened = false;
        for (int redirects = 0; redirects <= kMaxRedirects; redirects++) {
            // Open() drops the headers once sent, so every hop sets them again.
            http->SetHeader("User-Agent", "AssistantCore/1.0");
            http->SetHeader("Accept", "*/*");
            http->SetHeader("Accept-Encoding", "identity");
            if (ranged) {
                char range[40];
                snprintf(range, sizeof(range), "bytes=%u-", static_cast<unsigned>(received));
                http->SetHeader("Range", range);
            }
            auto result = http->Open("GET", url);
            if (!result) {
                ESP_LOGW(TAG, "Open failed: %s", result.error().ToString().c_str());
                break;
            }
            auto code = http->GetStatusCode();
            status = code ? *code : 0;
            if (status >= 300 && status < 400) {
                std::string location = http->GetResponseHeader("Location");
                http->Close();
                if (location.empty()) {
                    break;
                }
                url = ResolveLocation(url, location);
                ESP_LOGI(TAG, "Redirect %d to %s", status, url.c_str());
                continue;
            }
            opened = status >= 200 && status < 300;
            break;
        }

        bool ended = false;
        if (opened) {
            if (codec_session_.load() != session) {
                std::string type = Lower(http->GetResponseHeader("Content-Type"));
                Codec codec = Codec::kUnknown;
                if (type.find("mpegurl") != std::string::npos ||
                    type.find("scpls") != std::string::npos) {
                    codec = Codec::kUnsupported;  // a playlist, not audio
                } else if (type.find("aac") != std::string::npos ||
                           type.find("mp4a") != std::string::npos) {
                    codec = Codec::kAac;
                } else if (type.find("mpeg") != std::string::npos ||
                           type.find("mp3") != std::string::npos) {
                    codec = Codec::kMp3;
                }
                ESP_LOGI(TAG, "HTTP %d, %s, %u bytes", status, type.c_str(),
                         static_cast<unsigned>(http->GetBodyLength()));
                if (codec != Codec::kUnknown) {
                    codec_.store(codec);
                    codec_session_.store(session);
                }
                if (!track.live) {
                    total = http->GetBodyLength();
                }
            }
            // A server that ignored the Range sends the file again: skip
            // what was already played.
            size_t skip = (ranged && status == 200) ? received : 0;
            if (skip > kMaxSkipBytes) {
                ESP_LOGW(TAG, "Cannot resume at %u bytes", static_cast<unsigned>(received));
                http->Close();
                return;
            }

            while (SourceWanted(session)) {
                auto n = http->Read(buffer.get(), kHttpChunk);
                if (!n || *n < 0) {
                    ESP_LOGW(TAG, "Read failed after %u bytes", static_cast<unsigned>(received));
                    break;
                }
                if (*n == 0) {
                    ended = true;
                    break;
                }
                size_t size = *n;
                const char* data = buffer.get();
                if (skip > 0) {
                    size_t dropped = std::min(skip, size);
                    skip -= dropped;
                    data += dropped;
                    size -= dropped;
                    if (size == 0) {
                        continue;
                    }
                }
                if (codec_session_.load() != session) {
                    // No usable Content-Type: look at the first bytes.
                    auto b = reinterpret_cast<const uint8_t*>(data);
                    Codec codec = Codec::kUnknown;
                    if (size >= 3 && memcmp(b, "ID3", 3) == 0) {
                        codec = Codec::kMp3;
                    } else if (size >= 2 && b[0] == 0xFF && (b[1] & 0xF6) == 0xF0) {
                        codec = Codec::kAac;  // ADTS
                    } else if (size >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) {
                        codec = Codec::kMp3;
                    } else {
                        codec = Codec::kUnsupported;  // an HLS playlist, an HTML page...
                        ESP_LOGW(TAG, "Not MP3 or AAC: %02x %02x %02x %02x", b[0],
                                 size > 1 ? b[1] : 0, size > 2 ? b[2] : 0, size > 3 ? b[3] : 0);
                    }
                    codec_.store(codec);
                    codec_session_.store(session);
                    xTaskNotifyGive(decode_task_);
                    if (codec == Codec::kUnsupported) {
                        http->Close();
                        return;
                    }
                }
                // Blocks while the ring buffer is full: the decode task is
                // paused or the stream runs ahead of the speaker.
                while (SourceWanted(session) &&
                       xRingbufferSend(ring_, data, size, pdMS_TO_TICKS(200)) != pdTRUE) {
                }
                received += size;
                failures = 0;
                xTaskNotifyGive(decode_task_);
            }
        } else if (status != 0) {
            ESP_LOGW(TAG, "HTTP %d for %s", status, url.c_str());
        }
        http->Close();

        if (ended) {
            ESP_LOGI(TAG, "Stream ended after %u bytes", static_cast<unsigned>(received));
        }
        // A radio stream has no end: a server that closes it gets called again.
        if ((ended && !track.live) || !SourceWanted(session)) {
            return;
        }
        if (total > 0 && received >= total) {
            return;
        }
        if (codec_session_.load() == session && codec_.load() == Codec::kUnsupported) {
            return;
        }
        // The server refused the link for good: asking again changes nothing.
        const bool refused =
            received == 0 && status >= 400 && status < 500 && status != 408 && status != 429;
        if (refused || ++failures > kMaxStreamFailures) {
            ESP_LOGE(TAG, "Giving up on %s", track.url.c_str());
            return;
        }
        url = track.url;
        for (int waited = 0; waited < kRetryDelayMs && SourceWanted(session); waited += 50) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

void MediaPlayer::FetchLyrics(const std::string& url, uint32_t session) {
    auto http = Board::GetInstance().GetNetwork()->CreateHttp(0);
    http->SetTimeout(kLyricsTimeoutMs);
    http->SetHeader("Accept-Encoding", "identity");
    auto opened = http->Open("GET", url);
    auto code = opened ? http->GetStatusCode() : NetworkResult<int>(0);
    if (!opened || !code || *code != 200 || http->GetBodyLength() > kMaxLyricsBytes) {
        ESP_LOGW(TAG, "No lyrics from %s", url.c_str());
        http->Close();
        return;
    }
    // Not ReadAll(): a link to a stream instead of a text would never end.
    std::string text;
    std::string chunk(1024, '\0');
    const int64_t deadline = esp_timer_get_time() + int64_t(kLyricsTimeoutMs) * 1000;
    while (true) {
        auto n = http->Read(chunk.data(), chunk.size());
        if (!n || *n < 0 || text.size() + *n > kMaxLyricsBytes || esp_timer_get_time() > deadline ||
            session_.load() != session) {
            ESP_LOGW(TAG, "Lyrics dropped after %u bytes", static_cast<unsigned>(text.size()));
            http->Close();
            return;
        }
        if (*n == 0) {
            break;
        }
        text.append(chunk.data(), *n);
    }
    http->Close();

    std::vector<LyricLine> lines;
    int offset_ms = 0;
    size_t start = 0;
    if (StartsWith(text, "\xEF\xBB\xBF")) {
        start = 3;  // UTF-8 BOM
    }
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        if (StartsWith(line, "[offset:")) {
            offset_ms = atoi(line.c_str() + 8);
            continue;
        }
        // A line may carry several time tags for the same words.
        std::vector<uint32_t> times;
        size_t pos = 0;
        uint32_t ms;
        size_t tag;
        while ((tag = ParseTimeTag(line.c_str() + pos, &ms)) > 0) {
            times.push_back(ms);
            pos += tag;
        }
        if (times.empty()) {
            continue;  // [ti:], [ar:] and other headers
        }
        while (pos < line.size() && line[pos] == ' ') {
            pos++;
        }
        for (auto t : times) {
            lines.push_back({t, line.substr(pos)});
        }
    }
    // A positive offset shows the words earlier.
    for (auto& line : lines) {
        int64_t t = int64_t(line.time_ms) - offset_ms;
        line.time_ms = t < 0 ? 0 : static_cast<uint32_t>(t);
    }
    std::stable_sort(lines.begin(), lines.end(),
                     [](const LyricLine& a, const LyricLine& b) { return a.time_ms < b.time_ms; });
    ESP_LOGI(TAG, "Lyrics: %u lines", static_cast<unsigned>(lines.size()));
    std::lock_guard<std::mutex> lock(mutex_);
    if (session_.load() == session) {
        lyrics_ = std::move(lines);
    }
}

void MediaPlayer::DecodeLoop() {
    uint32_t session = 0;
    while (true) {
        while (session_.load() == session) {
            CheckEndConversation();
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(end_after_reply_.load() ? 100 : 1000));
        }
        session = session_.load();
        MediaTrack track;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            track = track_;
        }
        if (track.url.empty() && state_.load() != MediaState::kStopped &&
            Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
            // Stopped while playing: drop the PCM already queued.
            Application::GetInstance().GetAudioService().ResetDecoder();
        }
        // The source has stopped writing the old stream: empty the buffer.
        WaitFor(session, [this, session]() { return source_ack_.load() == session; }, -1);
        if (session_.load() != session) {
            continue;
        }
        FlushRing();
        flushed_.store(session);
        xTaskNotifyGive(source_task_);
        if (track.url.empty()) {
            SetState(MediaState::kStopped);
            continue;
        }
        // Again: the last frame of the old track may have set it after Play().
        position_ms_.store(0);
        SetState(MediaState::kBuffering);
        const bool silent = !PlaySession(track, session);
        decode_done_.store(session);
        bool finished = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finished = session_.load() == session;
            if (finished) {
                track_ = MediaTrack();
            }
        }
        if (finished) {
            ESP_LOGI(TAG, "%s %s", silent ? "Could not play" : "Finished", track.title.c_str());
            SetState(MediaState::kStopped);
            // In a conversation the next status would replace the message. One
            // that asked for the track still ends after its reply, in WaitFor().
            if (silent && config_.on_failed &&
                WaitFor(
                    session, [this]() { return !config_.can_play || config_.can_play(); }, -1)) {
                config_.on_failed(track.title);
            }
        }
    }
}

bool MediaPlayer::PlaySession(const MediaTrack& track, uint32_t session) {
    auto& app = Application::GetInstance();
    auto& audio = app.GetAudioService();
    auto codec_out = Board::GetInstance().GetAudioCodec();
    const int out_rate = codec_out->output_sample_rate();
    const int out_channels = codec_out->output_channels();

    // Enough data to start, and the stream's format.
    WaitFor(session, [this, session]() {
        return (codec_session_.load() == session && RingFill() >= kPrebufferBytes) ||
               source_done_.load() == session;
    }, -1);
    if (session_.load() != session) {
        return false;
    }
    Codec codec = codec_session_.load() == session ? codec_.load() : Codec::kUnknown;
    ESP_LOGI(TAG, "Decoding %s, %u bytes buffered", CodecName(codec),
             static_cast<unsigned>(RingFill()));
    if (codec != Codec::kMp3 && codec != Codec::kAac) {
        return false;
    }

    esp_aac_dec_cfg_t aac_cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
    aac_cfg.aac_plus_enable = true;  // radio is often HE-AAC
    esp_audio_simple_dec_cfg_t dec_cfg = {};
    if (codec == Codec::kAac) {
        dec_cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
        dec_cfg.dec_cfg = &aac_cfg;
        dec_cfg.cfg_size = sizeof(aac_cfg);
    } else {
        dec_cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    }
    esp_audio_simple_dec_handle_t decoder = nullptr;
    if (esp_audio_simple_dec_open(&dec_cfg, &decoder) != ESP_AUDIO_ERR_OK || decoder == nullptr) {
        ESP_LOGE(TAG, "Cannot open the decoder");
        return false;
    }

    auto input = static_cast<uint8_t*>(heap_caps_malloc(kInputBytes, MALLOC_CAP_SPIRAM));
    std::vector<uint8_t> pcm(4608);
    std::vector<int16_t> mono;
    auto fft_data = static_cast<float*>(
        heap_caps_aligned_alloc(16, kFftPoints * sizeof(float), MALLOC_CAP_INTERNAL));
    dl_fft_f32_t* fft = dl_rfft_f32_init(kFftPoints, MALLOC_CAP_INTERNAL);
    std::vector<float> window(kFftPoints);
    for (int i = 0; i < kFftPoints; i++) {
        window[i] = 0.5f - 0.5f * cosf(2.0f * float(M_PI) * i / (kFftPoints - 1));
    }
    std::vector<int16_t> history(kFftPoints, 0);  // the last mono samples, a ring
    size_t history_pos = 0;
    int64_t last_spectrum_us = 0;
    float levels[kSpectrumBars] = {};

    esp_ae_rate_cvt_handle_t resampler = nullptr;
    int in_rate = 0;
    size_t input_len = 0;
    size_t id3_skip = 0;
    bool checked_id3 = codec != Codec::kMp3;
    int errors = 0;
    int64_t paused_us = 0;
    bool starved = false;
    // Time played, to the sample: whole milliseconds per frame would lose up
    // to a second a minute, and the lyrics with it.
    uint64_t rate_samples = 0;  // at in_rate
    uint32_t rate_base_ms = 0;  // played before the stream changed to in_rate
    uint32_t position_ms = 0;
    bool played = false;
    auto run_dry = [&]() {
        if (!starved && state_.load() == MediaState::kPlaying) {
            ESP_LOGW(TAG, "Buffer ran dry at %u ms", static_cast<unsigned>(position_ms));
            starved = true;
            SetState(MediaState::kBuffering);
        }
    };

    while (session_.load() == session && input != nullptr) {
        // Paused while the device is busy.
        if (config_.can_play && !config_.can_play()) {
            if (state_.load() != MediaState::kPaused) {
                SetState(MediaState::kPaused);
                paused_us = esp_timer_get_time();
            }
            CheckEndConversation();
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }
        if (state_.load() == MediaState::kPaused) {
            if (track.live && esp_timer_get_time() - paused_us > kLiveRejoinUs) {
                // Rejoin the broadcast instead of playing the old buffer.
                ESP_LOGI(TAG, "Rejoining %s live", track.title.c_str());
                Restart(track, session);
                break;
            }
            SetState(starved ? MediaState::kBuffering : MediaState::kPlaying);
        }

        // Top up the input from the ring buffer. Wait only when there is
        // nothing to decode.
        while (input_len < kInputBytes) {
            size_t got = 0;
            auto item = static_cast<uint8_t*>(xRingbufferReceiveUpTo(
                ring_, &got, input_len == 0 ? pdMS_TO_TICKS(100) : 0, kInputBytes - input_len));
            if (item == nullptr) {
                break;
            }
            memcpy(input + input_len, item, got);
            input_len += got;
            vRingbufferReturnItem(ring_, item);
        }
        bool source_done = source_done_.load() == session;
        if (!checked_id3 && input_len >= 10) {
            // An ID3v2 tag can hold cover art far larger than the input
            // buffer: skip it here instead of giving it to the decoder.
            checked_id3 = true;
            if (memcmp(input, "ID3", 3) == 0) {
                id3_skip = 10 + ((input[6] & 0x7F) << 21 | (input[7] & 0x7F) << 14 |
                                 (input[8] & 0x7F) << 7 | (input[9] & 0x7F));
                if (input[5] & 0x10) {
                    id3_skip += 10;  // footer
                }
                ESP_LOGI(TAG, "Skipping a %u-byte ID3 tag", static_cast<unsigned>(id3_skip));
            }
        }
        if (id3_skip > 0) {
            size_t drop = std::min(id3_skip, input_len);
            memmove(input, input + drop, input_len - drop);
            input_len -= drop;
            id3_skip -= drop;
            if (input_len == 0 && source_done) {
                break;
            }
            continue;
        }
        if (input_len == 0) {
            if (source_done && RingFill() == 0) {
                break;  // the end of the file
            }
            run_dry();
            continue;
        }
        if (starved) {
            if (RingFill() + input_len < kRebufferBytes && !source_done) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
                continue;
            }
            starved = false;
        }

        esp_audio_simple_dec_raw_t raw = {};
        raw.buffer = input;
        raw.len = input_len;
        raw.eos = source_done && RingFill() == 0;
        esp_audio_simple_dec_out_t out = {};
        out.buffer = pcm.data();
        out.len = pcm.size();
        auto ret = esp_audio_simple_dec_process(decoder, &raw, &out);
        if (ret == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            pcm.resize(out.needed_size);
            continue;
        }
        if (raw.consumed > 0) {
            input_len -= std::min<size_t>(raw.consumed, input_len);
            memmove(input, input + raw.consumed, input_len);
        }
        if (ret == ESP_AUDIO_ERR_DATA_LACK || ret == ESP_AUDIO_ERR_CONTINUE) {
            if (raw.eos) {
                break;
            }
            if (ret == ESP_AUDIO_ERR_DATA_LACK && input_len == kInputBytes) {
                input_len = 0;  // a full buffer that never makes a frame
            }
            if (raw.consumed == 0) {
                if (!source_done && RingFill() == 0) {
                    run_dry();  // in the middle of a frame
                }
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
            }
            continue;
        }
        if (ret != ESP_AUDIO_ERR_OK) {
            // Resync on the next byte.
            if (input_len > 0 && raw.consumed == 0) {
                memmove(input, input + 1, --input_len);
            }
            if (++errors > 5000) {
                ESP_LOGE(TAG, "Too many decode errors");
                break;
            }
            continue;
        }
        errors = 0;
        if (out.decoded_size == 0) {
            continue;
        }

        esp_audio_simple_dec_info_t info = {};
        esp_audio_simple_dec_get_info(decoder, &info);
        int channels = std::max<int>(1, info.channel);
        if (info.sample_rate == 0 || info.bits_per_sample != 16) {
            continue;
        }
        if (static_cast<int>(info.sample_rate) != in_rate) {
            in_rate = info.sample_rate;
            rate_base_ms = position_ms;
            rate_samples = 0;
            ESP_LOGI(TAG, "%s: %d Hz, %d ch", CodecName(codec), in_rate, channels);
            if (resampler != nullptr) {
                esp_ae_rate_cvt_close(resampler);
                resampler = nullptr;
            }
            if (in_rate != out_rate) {
                esp_ae_rate_cvt_cfg_t cfg = {
                    .src_rate = static_cast<uint32_t>(in_rate),
                    .dest_rate = static_cast<uint32_t>(out_rate),
                    .channel = 1,
                    .bits_per_sample = ESP_AUDIO_BIT16,
                    .complexity = 2,
                    .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED,
                };
                if (esp_ae_rate_cvt_open(&cfg, &resampler) != ESP_AE_ERR_OK) {
                    ESP_LOGE(TAG, "Cannot resample %d to %d Hz", in_rate, out_rate);
                    break;
                }
            }
        }

        // Downmix to mono: the boards have one speaker.
        auto samples = reinterpret_cast<const int16_t*>(pcm.data());
        size_t frames = out.decoded_size / 2 / channels;
        mono.resize(frames);
        for (size_t i = 0; i < frames; i++) {
            int32_t sum = 0;
            for (int c = 0; c < channels; c++) {
                sum += samples[i * channels + c];
            }
            mono[i] = static_cast<int16_t>(sum / channels);
        }
        rate_samples += frames;
        position_ms = rate_base_ms + static_cast<uint32_t>(rate_samples * 1000 / in_rate);

        // Spectrum from the last kFftPoints samples, while the screen shows it.
        if (spectrum_enabled_.load() && fft != nullptr && fft_data != nullptr) {
            for (size_t i = 0; i < frames; i++) {
                history[history_pos] = mono[i];
                history_pos = (history_pos + 1) % kFftPoints;
            }
            int64_t now = esp_timer_get_time();
            if (now - last_spectrum_us >= kSpectrumPeriodUs) {
                last_spectrum_us = now;
                for (int i = 0; i < kFftPoints; i++) {
                    fft_data[i] = history[(history_pos + i) % kFftPoints] / 32768.0f * window[i];
                }
                dl_rfft_f32_run(fft, fft_data);
                // Bands spaced evenly in log frequency, 60 Hz to 12 kHz.
                const float bin_hz = float(in_rate) / kFftPoints;
                const float top = std::min(12000.0f, in_rate / 2.0f);
                for (int b = 0; b < kSpectrumBars; b++) {
                    float lo = 60.0f * powf(top / 60.0f, float(b) / kSpectrumBars);
                    float hi = 60.0f * powf(top / 60.0f, float(b + 1) / kSpectrumBars);
                    int k0 = std::max(1, int(lo / bin_hz));
                    int k1 = std::min(kFftPoints / 2 - 1, std::max(k0, int(hi / bin_hz)));
                    float peak = 0;
                    for (int k = k0; k <= k1; k++) {
                        float re = fft_data[2 * k];
                        float im = fft_data[2 * k + 1];
                        peak = std::max(peak, re * re + im * im);
                    }
                    // A full-scale sine peaks near 42 dB here. Show 54 dB
                    // below that, tilted up 1.5 dB a band, as music has less
                    // energy up high.
                    float db = 10.0f * log10f(peak + 1e-12f) + 1.5f * b;
                    float level = std::clamp((db + 12.0f) / 54.0f, 0.0f, 1.0f);
                    levels[b] = std::max(level, levels[b] * 0.8f);  // fast rise, slow fall
                    spectrum_[b].store(static_cast<uint8_t>(levels[b] * 255), std::memory_order_relaxed);
                }
            }
        }

        std::vector<int16_t> pcm_out;
        if (resampler != nullptr) {
            uint32_t max_out = 0;
            esp_ae_rate_cvt_get_max_out_sample_num(resampler, frames, &max_out);
            pcm_out.resize(max_out);
            uint32_t produced = max_out;
            esp_ae_rate_cvt_process(resampler, (esp_ae_sample_t)mono.data(), frames,
                                    (esp_ae_sample_t)pcm_out.data(), &produced);
            pcm_out.resize(produced);
        } else {
            pcm_out = mono;
        }
        if (out_channels == 2) {
            std::vector<int16_t> stereo(pcm_out.size() * 2);
            for (size_t i = 0; i < pcm_out.size(); i++) {
                stereo[2 * i] = stereo[2 * i + 1] = pcm_out[i];
            }
            pcm_out.swap(stereo);
        }
        // Waits while the playback queue is full: this paces the decoder to
        // the speaker.
        while (session_.load() == session && (!config_.can_play || config_.can_play())) {
            if (audio.PushPcmToPlaybackQueue(std::move(pcm_out), 200)) {
                played = true;
                break;
            }
        }
        position_ms_.store(position_ms);
        if (state_.load() == MediaState::kBuffering && !starved) {
            SetState(MediaState::kPlaying);
        }
    }

    if (resampler != nullptr) {
        esp_ae_rate_cvt_close(resampler);
    }
    if (fft != nullptr) {
        dl_rfft_f32_deinit(fft);
    }
    heap_caps_free(fft_data);
    heap_caps_free(input);
    esp_audio_simple_dec_close(decoder);
    return played;
}
