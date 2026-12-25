#include "media_player.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>

#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "dl_rfft.h"
#include "esp_ae_rate_cvt.h"
#include "esp_audio_simple_dec.h"
#include "hls_playlist.h"
#include "impl/esp_aac_dec.h"
#include "impl/esp_mp3_dec.h"
#include "impl/esp_ts_dec.h"
#include "podcast_feed.h"

#define TAG "MediaPlayer"

namespace {

constexpr size_t kRingBytes = 192 * 1024;      // ~12 s of 128 kbit/s
constexpr size_t kPrebufferBytes = 32 * 1024;  // before the first sound
constexpr size_t kRebufferBytes = 16 * 1024;   // after running dry
// While paused, enough to go on with while the connection is made again.
constexpr size_t kHoldBytes = 96 * 1024;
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
constexpr size_t kMaxPlaylistBytes = 64 * 1024;
constexpr int kPlaylistTimeoutMs = 10000;
// VOV's feeds are over 5 MB, but the newest episodes come first.
constexpr size_t kMaxFeedBytes = 512 * 1024;
constexpr size_t kMaxFeedItemBytes = 64 * 1024;
constexpr int kFeedTimeoutMs = 20000;
// A track the user paused and forgot would keep the clock off the screen.
constexpr int64_t kUserPauseUs = 30LL * 60 * 1000000;
// A live HLS playlist holds only the last few segments. Start this far back:
// closer to live, the buffer would run dry between two segments.
constexpr size_t kHlsStartSegments = 3;
constexpr int64_t kHlsStallUs = 10 * 1000 * 1000;  // no new segment: ask from the start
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
        case Codec::kTs: return "MPEG-TS";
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
    // MP3 and AAC only, bare or in MPEG-TS (radio over HLS): the default set
    // (FLAC, Vorbis, M4A...) would add half a megabyte to the app. Registering
    // twice is harmless.
    esp_mp3_dec_register();
    esp_aac_dec_register();
    esp_ts_dec_register();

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
        user_paused_.store(false);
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
    duration_ms_ = track_.duration_s * 1000;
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
        user_paused_.store(false);
        session_.fetch_add(1);
    }
    end_after_reply_.store(false);
    xTaskNotifyGive(source_task_);
    xTaskNotifyGive(decode_task_);
}

bool MediaPlayer::SetPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (track_.url.empty()) {
            return false;
        }
        user_paused_.store(paused);
    }
    xTaskNotifyGive(decode_task_);
    return true;
}

MediaTrack MediaPlayer::GetTrack() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return track_;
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
    status.user_paused = user_paused_.load();
    std::lock_guard<std::mutex> lock(mutex_);
    status.title = title_;
    status.in_list = track_.in_list;
    status.duration_ms = duration_ms_;
    if (track_.title != title_) {
        status.source = track_.title;
    }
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

void MediaPlayer::ClearSpectrum() {
    for (auto& bar : spectrum_) {
        bar.store(0, std::memory_order_relaxed);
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
    } else if (state == MediaState::kStopped || user_paused_.load()) {
        ClearSpectrum();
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

bool MediaPlayer::OpenUrl(Http& http, std::string& url, size_t offset, int* status) {
    for (int redirects = 0; redirects <= kMaxRedirects; redirects++) {
        // Open() drops the headers once sent, so every hop sets them again.
        http.SetHeader("User-Agent", "AssistantCore/1.0");
        http.SetHeader("Accept", "*/*");
        http.SetHeader("Accept-Encoding", "identity");
        if (offset > 0) {
            char range[40];
            snprintf(range, sizeof(range), "bytes=%u-", static_cast<unsigned>(offset));
            http.SetHeader("Range", range);
        }
        *status = 0;
        auto result = http.Open("GET", url);
        if (!result) {
            ESP_LOGW(TAG, "Open failed: %s", result.error().ToString().c_str());
            return false;
        }
        auto code = http.GetStatusCode();
        *status = code ? *code : 0;
        if (*status < 300 || *status >= 400) {
            break;
        }
        std::string location = http.GetResponseHeader("Location");
        http.Close();
        if (location.empty()) {
            return false;
        }
        url = ResolveUrl(url, location);
        ESP_LOGI(TAG, "Redirect %d to %s", *status, url.c_str());
    }
    if (*status >= 200 && *status < 300) {
        return true;
    }
    if (*status != 0) {
        ESP_LOGW(TAG, "HTTP %d for %s", *status, url.c_str());
    }
    return false;
}

bool MediaPlayer::ReadText(Http& http, uint32_t session, size_t max_bytes, int timeout_ms,
                           std::string* text) {
    // Not ReadAll(): a link to a stream instead of a text would never end.
    std::string chunk(1024, '\0');
    const int64_t deadline = esp_timer_get_time() + int64_t(timeout_ms) * 1000;
    while (true) {
        auto n = http.Read(chunk.data(), chunk.size());
        if (!n || *n < 0 || text->size() + *n > max_bytes || esp_timer_get_time() > deadline ||
            session_.load() != session) {
            return false;
        }
        if (*n == 0) {
            return true;
        }
        text->append(chunk.data(), *n);
    }
}

void MediaPlayer::SetCodec(uint32_t session, Codec codec) {
    codec_.store(codec);
    codec_session_.store(session);
    xTaskNotifyGive(decode_task_);
}

MediaPlayer::Codec MediaPlayer::CodecFromType(const std::string& content_type) {
    std::string type = Lower(content_type);
    auto has = [&type](const char* text) { return type.find(text) != std::string::npos; };
    if (has("mpegurl")) {
        return Codec::kPlaylist;
    }
    if (has("xml")) {
        return Codec::kFeed;
    }
    if (has("scpls")) {
        return Codec::kUnsupported;  // a PLS playlist, not audio
    }
    if (has("mp2t")) {
        return Codec::kTs;
    }
    if (has("aac") || has("mp4a")) {
        return Codec::kAac;
    }
    if (has("mpeg") || has("mp3")) {
        return Codec::kMp3;
    }
    return Codec::kUnknown;
}

MediaPlayer::Codec MediaPlayer::CodecFromBytes(const char* data, size_t size) {
    auto b = reinterpret_cast<const uint8_t*>(data);
    if (size >= 4 && memcmp(b, "#EXT", 4) == 0) {
        return Codec::kPlaylist;
    }
    if (size >= 5 && (memcmp(b, "<?xml", 5) == 0 || memcmp(b, "<rss ", 5) == 0)) {
        return Codec::kFeed;
    }
    if (size >= 3 && memcmp(b, "ID3", 3) == 0) {
        return Codec::kMp3;
    }
    if (size >= 2 && b[0] == 0xFF && (b[1] & 0xF6) == 0xF0) {
        return Codec::kAac;  // ADTS
    }
    if (size >= 2 && b[0] == 0xFF && (b[1] & 0xE0) == 0xE0) {
        return Codec::kMp3;
    }
    // A packet every 188 bytes. One sync byte alone is just the letter G.
    if (size >= 189 && b[0] == 0x47 && b[188] == 0x47) {
        return Codec::kTs;
    }
    ESP_LOGW(TAG, "Not MP3 or AAC: %02x %02x %02x %02x", size > 0 ? b[0] : 0, size > 1 ? b[1] : 0,
             size > 2 ? b[2] : 0, size > 3 ? b[3] : 0);
    return Codec::kUnsupported;  // an HTML page...
}

bool MediaPlayer::PushToRing(Http& http, const char* data, size_t size, uint32_t session) {
    // A connection nobody reads fills most of the few Wi-Fi receive buffers:
    // the conversation that paused the track would lose its audio, and then
    // its MQTT connection.
    bool closed = false;
    auto close_if_paused = [&]() {
        if (!closed && SourceWanted(session) && !MayPlay()) {
            ESP_LOGI(TAG, "Paused: closing the connection");
            http.Close();
            closed = true;
        }
    };
    // Blocks while the ring buffer is full: the decode task is paused or the
    // stream runs ahead of the speaker.
    while (SourceWanted(session) &&
           xRingbufferSend(ring_, data, size, pdMS_TO_TICKS(200)) != pdTRUE) {
        close_if_paused();
    }
    xTaskNotifyGive(decode_task_);
    if (kRingBytes - xRingbufferGetCurFreeSize(ring_) >= kHoldBytes) {
        close_if_paused();
    }
    while (closed && SourceWanted(session) && !MayPlay()) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return !closed;
}

void MediaPlayer::WaitSource(uint32_t session, int64_t until_us) {
    while (SourceWanted(session) && esp_timer_get_time() < until_us) {
        vTaskDelay(pdMS_TO_TICKS(50));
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
    std::string source = track.url;  // of a feed, the episode's once known
    // A feed or playlist is not audio yet: play what it leads to. True if the
    // stream is over, false to ask for source.
    auto follow = [&](Codec codec, Http& http, std::string url, std::string text) {
        if (codec == Codec::kPlaylist) {
            StreamHls(source, session, http, std::move(url), std::move(text), buffer.get());
            return true;
        }
        PodcastEpisode episode;
        if (!ReadFeed(http, session, track, std::move(text), &episode)) {
            WaitSource(session, esp_timer_get_time() + int64_t(kRetryDelayMs) * 1000);
            return ++failures > kMaxStreamFailures;
        }
        if (episode.url.empty() || source != track.url) {  // or a feed in a feed
            ESP_LOGW(TAG, "No such episode in %s", track.url.c_str());
            SetCodec(session, track.from_url.empty() ? Codec::kUnsupported : Codec::kFeedEnd);
            return true;
        }
        ESP_LOGI(TAG, "Episode %s: %s", episode.title.c_str(), episode.url.c_str());
        source = episode.url;
        std::lock_guard<std::mutex> lock(mutex_);
        if (session_.load() == session) {
            track_.in_list = true;
            track_.from_url = episode.url;
            track_.episode = 0;
            duration_ms_ = episode.duration_s * 1000;
            if (!episode.title.empty()) {
                title_ = episode.title;
            }
        }
        return false;
    };

    while (SourceWanted(session)) {
        auto http = network->CreateHttp(0);
        http->SetTimeout(kHttpTimeoutMs);
        // Rejoining a file where it broke off. Never on live radio, some
        // servers answer a Range with an error.
        bool ranged = !track.live && received > 0;
        std::string url = source;
        int status = 0;
        bool ended = false;
        if (OpenUrl(*http, url, ranged ? received : 0, &status)) {
            if (codec_session_.load() != session) {
                std::string type = http->GetResponseHeader("Content-Type");
                Codec codec = CodecFromType(type);
                ESP_LOGI(TAG, "HTTP %d, %s, %u bytes", status, type.c_str(),
                         static_cast<unsigned>(http->GetBodyLength()));
                if (codec == Codec::kPlaylist || codec == Codec::kFeed) {
                    const bool over = follow(codec, *http, std::move(url), "");
                    http->Close();
                    if (over) {
                        return;
                    }
                    continue;
                }
                if (codec != Codec::kUnknown) {
                    SetCodec(session, codec);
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

            bool followed = false;
            bool held = false;
            while (SourceWanted(session) && !held) {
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
                    Codec codec = CodecFromBytes(data, size);
                    if (codec == Codec::kPlaylist || codec == Codec::kFeed) {
                        if (follow(codec, *http, std::move(url), std::string(data, size))) {
                            http->Close();
                            return;
                        }
                        followed = true;
                        break;
                    }
                    SetCodec(session, codec);
                    if (codec == Codec::kUnsupported) {
                        http->Close();
                        return;
                    }
                }
                held = !PushToRing(*http, data, size, session);
                received += size;
                failures = 0;
            }
            if (followed || (held && (total == 0 || received < total))) {
                http->Close();
                continue;
            }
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
            ESP_LOGE(TAG, "Giving up on %s", source.c_str());
            return;
        }
        WaitSource(session, esp_timer_get_time() + int64_t(kRetryDelayMs) * 1000);
    }
}

void MediaPlayer::StreamHls(const std::string& source, uint32_t session, Http& http,
                            std::string url, std::string text, char* buffer) {
    // One connection for the playlist and its segments: with a segment every
    // 2 s, a TLS handshake for each would leave no time to play.
    http.SetKeepAlive(true);
    bool open = true;        // the first playlist's response, from Stream()
    std::string media_url;   // the playlist with the segments; empty: start from source
    uint64_t next_sequence = 0;
    bool same_playlist = false;  // next_sequence counts in the playlist at media_url
    std::string last_name;       // the last segment played
    int64_t last_segment_us = esp_timer_get_time();
    int failures = 0;

    while (SourceWanted(session)) {
        const int64_t asked_us = esp_timer_get_time();
        if (!open) {
            url = media_url.empty() ? source : media_url;
            text.clear();
            int status = 0;
            open = OpenUrl(http, url, 0, &status);
        }
        const bool loaded =
            open && ReadText(http, session, kMaxPlaylistBytes, kPlaylistTimeoutMs, &text);
        open = false;
        HlsPlaylist list;
        bool usable = ParseHlsPlaylist(text, &list) && loaded;
        if (!usable && codec_session_.load() != session &&
            (loaded || (text.size() >= 7 && text.compare(0, 7, "#EXTM3U") != 0))) {
            ESP_LOGW(TAG, "Not a playlist the player can use: %s", url.c_str());
            SetCodec(session, Codec::kUnsupported);
            return;
        }
        if (usable && !list.variant.empty()) {
            if (media_url.empty()) {
                media_url = ResolveUrl(url, list.variant);
                continue;
            }
            usable = false;  // a master inside a master
        }

        size_t next = 0;
        if (usable) {
            media_url = url;
            if (!list.ended) {
                // A link given as a plain URL may turn out to be a broadcast.
                std::lock_guard<std::mutex> lock(mutex_);
                if (session_.load() == session) {
                    live_.store(true);
                }
            }
            const size_t count = list.segments.size();
            const size_t start = list.ended ? 0 : count - std::min(count, kHlsStartSegments);
            if (same_playlist) {
                while (next < count && list.sequence + next < next_sequence) {
                    next++;
                }
            } else {
                // The first time, or asked again from the start: the server
                // may number the segments anew, but it keeps their names.
                next = start;
                for (size_t i = 0; i < count && !last_name.empty(); i++) {
                    if (HlsSegmentName(list.segments[i]) == last_name) {
                        next = i + 1;
                    }
                }
            }
            same_playlist = true;
        }

        const bool changed = next < list.segments.size();
        for (; usable && next < list.segments.size() && SourceWanted(session); next++) {
            const std::string& uri = list.segments[next];
            size_t received = 0;
            int status = 0;
            const bool complete = StreamSegment(http, ResolveUrl(media_url, uri), session,
                                                buffer, &received, &status);
            if (codec_session_.load() == session && codec_.load() == Codec::kUnsupported) {
                return;
            }
            if (received > 0) {
                last_segment_us = esp_timer_get_time();
                failures = 0;
            }
            // Ask again only for a segment that never started, and not if the
            // server no longer has it: part of one would play twice.
            if (!complete && received == 0 && (status < 400 || status >= 500)) {
                usable = false;
                break;
            }
            next_sequence = list.sequence + next + 1;
            last_name = HlsSegmentName(uri);
        }
        if (!SourceWanted(session)) {
            return;
        }
        if (usable && list.ended) {
            ESP_LOGI(TAG, "Playlist ended");
            return;
        }

        const int64_t now = esp_timer_get_time();
        if (usable && now - last_segment_us <= kHlsStallUs + int64_t(list.target_ms) * 1000) {
            // As the HLS standard asks: one segment later, or half of that if
            // the playlist was still the old one.
            const int64_t target_us = std::clamp<int64_t>(list.target_ms, 1000, 10000) * 1000;
            WaitSource(session, asked_us + (changed ? target_us : target_us / 2));
            continue;
        }
        // The link to the playlist may have expired: start again from the
        // one that led to it.
        if (++failures > kMaxStreamFailures) {
            ESP_LOGE(TAG, "Giving up on %s", source.c_str());
            return;
        }
        ESP_LOGW(TAG, "Asking for the playlist again");
        http.Close();
        media_url.clear();
        same_playlist = false;
        last_segment_us = now;
        if (failures > 1) {  // at once the first time: only seconds are buffered
            WaitSource(session, now + int64_t(kRetryDelayMs) * 1000);
        }
    }
}

bool MediaPlayer::StreamSegment(Http& http, std::string url, uint32_t session, char* buffer,
                                size_t* received, int* status) {
    if (!OpenUrl(http, url, 0, status)) {
        return false;
    }
    size_t skip = 0;  // sent again by a server that ignored the Range
    while (SourceWanted(session)) {
        auto n = http.Read(buffer, kHttpChunk);
        if (!n || *n < 0) {
            ESP_LOGW(TAG, "Segment broke off after %u bytes", static_cast<unsigned>(*received));
            return false;
        }
        if (*n == 0) {
            return true;
        }
        if (codec_session_.load() != session) {
            Codec codec = CodecFromType(http.GetResponseHeader("Content-Type"));
            if (codec == Codec::kUnknown) {
                codec = CodecFromBytes(buffer, *n);
            }
            SetCodec(session, codec == Codec::kPlaylist ? Codec::kUnsupported : codec);
            if (codec_.load() == Codec::kUnsupported) {
                return false;
            }
        }
        const size_t dropped = std::min<size_t>(skip, *n);
        skip -= dropped;
        if (dropped == static_cast<size_t>(*n)) {
            continue;
        }
        const bool open = PushToRing(http, buffer + dropped, *n - dropped, session);
        *received += *n - dropped;
        if (!open) {
            if (!SourceWanted(session) || !OpenUrl(http, url, *received, status)) {
                return false;
            }
            skip = *status == 200 ? *received : 0;
        }
    }
    return false;
}

bool MediaPlayer::ReadFeed(Http& http, uint32_t session, const MediaTrack& track, std::string text,
                           PodcastEpisode* episode) {
    std::string chunk(4096, '\0');
    const int64_t deadline = esp_timer_get_time() + int64_t(kFeedTimeoutMs) * 1000;
    size_t total = 0;
    int index = 0;
    bool counting = track.from_url.empty();
    std::deque<PodcastEpisode> newer;  // before from_url, as many as to go back
    while (true) {
        PodcastEpisode item;
        while (TakePodcastItem(&text, &item)) {
            if (item.url.empty()) {
                continue;
            }
            if (!counting && item.url == track.from_url) {
                counting = true;
                newer.push_back(std::move(item));  // the newest itself starts over
                item = std::move(newer.front());
            }
            if (counting) {
                if (index++ >= track.episode) {
                    *episode = std::move(item);
                    return true;
                }
            } else if (track.episode < 0) {
                newer.push_back(std::move(item));
                if (newer.size() > static_cast<size_t>(-track.episode)) {
                    newer.pop_front();
                }
            }
        }
        if (total > kMaxFeedBytes || text.size() > kMaxFeedItemBytes) {
            return true;
        }
        auto n = http.Read(chunk.data(), chunk.size());
        if (!n || *n < 0 || esp_timer_get_time() > deadline || !SourceWanted(session)) {
            ESP_LOGW(TAG, "Feed broke off after %u bytes", static_cast<unsigned>(total));
            return false;
        }
        if (*n == 0) {
            // VnExpress has sent an empty feed once: ask again for one that
            // does not come to its end.
            if (text.find("</rss>") != std::string::npos) {
                return true;
            }
            ESP_LOGW(TAG, "Feed is not whole: %u bytes", static_cast<unsigned>(total));
            return false;
        }
        text.append(chunk.data(), *n);
        total += *n;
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
    std::string text;
    if (!ReadText(*http, session, kMaxLyricsBytes, kLyricsTimeoutMs, &text)) {
        ESP_LOGW(TAG, "Lyrics dropped after %u bytes", static_cast<unsigned>(text.size()));
        http->Close();
        return;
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
        MediaTrack next;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            finished = session_.load() == session;
            if (finished) {
                if (!silent && track_.follow > 0) {
                    next = track_;
                    next.episode++;
                    next.follow--;
                }
                track_ = MediaTrack();
            }
        }
        if (!next.url.empty()) {
            ESP_LOGI(TAG, "Going on with the next episode of %s", next.title.c_str());
            Restart(next, session);
            continue;
        }
        if (finished) {
            ESP_LOGI(TAG, "%s %s", silent ? "Could not play" : "Finished", track.title.c_str());
            SetState(MediaState::kStopped);
            // In a conversation the next status would replace the message. One
            // that asked for the track still ends after its reply, in WaitFor().
            const bool feed_end =
                codec_session_.load() == session && codec_.load() == Codec::kFeedEnd;
            if (silent && !feed_end && config_.on_failed &&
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
    if (codec != Codec::kMp3 && codec != Codec::kAac && codec != Codec::kTs) {
        return false;
    }

    esp_aac_dec_cfg_t aac_cfg = ESP_AAC_DEC_CONFIG_DEFAULT();
    aac_cfg.aac_plus_enable = true;  // radio is often HE-AAC
    esp_ts_dec_cfg_t ts_cfg = {.aac_plus_enable = true};
    esp_audio_simple_dec_cfg_t dec_cfg = {};
    if (codec == Codec::kAac) {
        dec_cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
        dec_cfg.dec_cfg = &aac_cfg;
        dec_cfg.cfg_size = sizeof(aac_cfg);
    } else if (codec == Codec::kTs) {
        dec_cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_TS;
        dec_cfg.dec_cfg = &ts_cfg;
        dec_cfg.cfg_size = sizeof(ts_cfg);
    } else {
        dec_cfg.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    }
    esp_audio_simple_dec_handle_t decoder = nullptr;
    if (esp_audio_simple_dec_open(&dec_cfg, &decoder) != ESP_AUDIO_ERR_OK || decoder == nullptr) {
        ESP_LOGE(TAG, "Cannot open the decoder");
        return false;
    }

    // A live HLS stream comes a segment at a time. Going on with less than two
    // of them would run dry again at once.
    const size_t rebuffer = codec == Codec::kTs ? kPrebufferBytes : kRebufferBytes;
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
    int64_t user_paused_us = 0;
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
        // Paused by the user, or while the device is busy.
        if (!user_paused_.load()) {
            user_paused_us = 0;
        } else if (user_paused_us == 0) {
            user_paused_us = esp_timer_get_time();
        } else if (esp_timer_get_time() - user_paused_us > kUserPauseUs) {
            ESP_LOGI(TAG, "Paused for too long");
            Stop();
            continue;
        }
        if (!MayPlay()) {
            if (state_.load() != MediaState::kPaused) {
                SetState(MediaState::kPaused);
                paused_us = esp_timer_get_time();
            }
            if (user_paused_.load()) {
                ClearSpectrum();  // also when a conversation had paused it before
            }
            CheckEndConversation();
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }
        if (state_.load() == MediaState::kPaused) {
            if (live_.load() && esp_timer_get_time() - paused_us > kLiveRejoinUs) {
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
            if (RingFill() + input_len < rebuffer && !source_done) {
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
        while (session_.load() == session && MayPlay()) {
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
