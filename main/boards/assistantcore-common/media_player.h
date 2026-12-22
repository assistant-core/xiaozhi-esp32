#ifndef MEDIA_PLAYER_H
#define MEDIA_PLAYER_H

#include <freertos/FreeRTOS.h>
#include <freertos/ringbuf.h>
#include <freertos/task.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

// One stream to play: a song file or a live radio station.
struct MediaTrack {
    std::string url;         // http(s), MP3 or AAC (ADTS)
    std::string title;       // shown on the screen
    std::string lyrics_url;  // an LRC file, optional
    bool live = false;       // radio: no end, rejoined live after a pause
};

enum class MediaState {
    kStopped,
    kBuffering,  // waiting for data before the first sound, or after running dry
    kPlaying,
    kPaused,     // the device is busy with a conversation
};

inline const char* MediaStateName(MediaState state) {
    static const char* const kNames[] = {"stopped", "buffering", "playing", "paused"};
    return kNames[static_cast<int>(state)];
}

// Streams MP3 and AAC from HTTP and plays it through AudioService, with a
// spectrum and synced lyrics for the screen.
//
// Two tasks live for the whole run: the source task reads HTTP into a PSRAM
// ring buffer, and the decode task decodes, downmixes to mono, resamples to
// the codec's rate and queues the PCM in AudioService. Play and Stop only
// bump a session number, so they return at once from any task.
//
// The player uses the speaker only while Config::can_play says so (the
// device is idle). A conversation pauses it, and it goes on when the
// conversation ends; a radio stream rejoins live instead of playing what it
// buffered meanwhile.
class MediaPlayer {
public:
    static constexpr int kSpectrumBars = 16;

    struct Config {
        // True while the player may use the speaker.
        std::function<bool()> can_play;
        // A track started, paused, resumed or ended. From the player's tasks.
        std::function<void()> on_change;
        // A track ended without a sound: a dead link, or not MP3 or AAC. From
        // the decode task, once can_play is true again.
        std::function<void(const std::string& title)> on_failed;
    };

    struct Status {
        MediaState state = MediaState::kStopped;
        std::string title;
        bool live = false;
        uint32_t position_ms = 0;  // what the speaker is playing now
    };

    static MediaPlayer& GetInstance();
    MediaPlayer(const MediaPlayer&) = delete;
    MediaPlayer& operator=(const MediaPlayer&) = delete;

    void Initialize(Config config);

    // Replaces the current track. False for a URL that is not http(s).
    bool Play(MediaTrack track);
    void Stop();
    // For a track asked for in a conversation: ends the conversation once the
    // assistant's reply has played, so the track can start.
    void EndConversationAfterReply();

    MediaState state() const { return state_.load(); }
    bool IsActive() const { return state_.load() != MediaState::kStopped; }
    Status GetStatus() const;

    // The lyric line at the speaker's position and the line after it. index
    // is -1 before the first line or when the track has no lyrics.
    void GetLyrics(uint32_t position_ms, int* index, std::string* current,
                   std::string* next) const;
    bool HasLyrics() const;

    // The spectrum is computed only while enabled (the screen shows it).
    void SetSpectrumEnabled(bool enabled) { spectrum_enabled_.store(enabled); }
    // Bar heights, 0 to 255, low to high frequencies.
    void GetSpectrum(uint8_t bars[kSpectrumBars]) const;

private:
    enum class Codec { kUnknown, kMp3, kAac, kUnsupported };
    struct LyricLine {
        uint32_t time_ms;
        std::string text;
    };

    MediaPlayer() = default;
    static const char* CodecName(Codec codec);

    Config config_;
    RingbufHandle_t ring_ = nullptr;
    TaskHandle_t source_task_ = nullptr;
    TaskHandle_t decode_task_ = nullptr;

    mutable std::mutex mutex_;
    MediaTrack track_;                // the session's track, under mutex_
    std::vector<LyricLine> lyrics_;   // under mutex_
    std::string title_;               // under mutex_

    // Every Play or Stop starts a session. The source task acknowledges a new
    // session once it stopped writing the old one, the decode task then
    // empties the ring buffer and says so, and only then does the source
    // write the new stream.
    std::atomic<uint32_t> session_{0};
    std::atomic<uint32_t> source_ack_{0};
    std::atomic<uint32_t> flushed_{0};
    std::atomic<uint32_t> source_done_{0};
    // The decode task is done with this session, at the end or on an error:
    // the source must drop the connection instead of waiting for room in the
    // ring buffer.
    std::atomic<uint32_t> decode_done_{0};
    std::atomic<uint32_t> codec_session_{0};
    std::atomic<Codec> codec_{Codec::kUnknown};

    std::atomic<MediaState> state_{MediaState::kStopped};
    std::atomic<bool> live_{false};
    std::atomic<uint32_t> position_ms_{0};

    std::atomic<bool> end_after_reply_{false};
    bool saw_speaking_ = false;     // decode task only
    int64_t end_armed_us_ = 0;      // decode task only

    std::atomic<bool> spectrum_enabled_{false};
    std::array<std::atomic<uint8_t>, kSpectrumBars> spectrum_{};

    static void SourceEntry(void* arg);
    static void DecodeEntry(void* arg);
    void SourceLoop();
    void DecodeLoop();

    // Starts track if session is still the current one: never over a Play or
    // Stop that came in meanwhile.
    void Restart(const MediaTrack& track, uint32_t session);
    void StartLocked(MediaTrack track);
    bool SourceWanted(uint32_t session) const {
        return session_.load() == session && decode_done_.load() != session;
    }

    void Stream(const MediaTrack& track, uint32_t session);
    void FetchLyrics(const std::string& url, uint32_t session);
    // False if the track ended without a sound.
    bool PlaySession(const MediaTrack& track, uint32_t session);
    void FlushRing();
    size_t RingFill() const;
    void SetState(MediaState state);
    void CheckEndConversation();
    bool WaitFor(uint32_t session, const std::function<bool()>& done, int timeout_ms);
};

#endif  // MEDIA_PLAYER_H
