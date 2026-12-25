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

class Http;
struct PodcastEpisode;

// One stream to play: a song file or a live radio station.
struct MediaTrack {
    // http(s): MP3, AAC (ADTS), an HLS playlist of them, or a podcast's RSS feed.
    std::string url;
    std::string title;       // shown on the screen
    std::string lyrics_url;  // an LRC file, optional
    int duration_s = 0;      // if known
    bool live = false;       // radio: no end, rejoined live after a pause
    bool in_list = false;    // a station or an episode: there are others to skip to
    // Of a feed, which lists the newest first. The title becomes the episode's.
    int episode = 0;         // 0 is the newest; counted from from_url if that is set
    int follow = 0;          // how many older ones to go on with
    std::string from_url;    // the player's own: an episode, by its audio link
};

enum class MediaState {
    kStopped,
    kBuffering,  // waiting for data before the first sound, or after running dry
    kPlaying,
    kPaused,     // by the user, or while the device is busy with a conversation
};

inline const char* MediaStateName(MediaState state) {
    static const char* const kNames[] = {"stopped", "buffering", "playing", "paused"};
    return kNames[static_cast<int>(state)];
}

// Streams MP3 and AAC from HTTP, HLS included, and plays it through AudioService, with a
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
// buffered meanwhile. A pause by the user stays until they end it, or stops
// the track after half an hour.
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
        std::string source;  // the podcast an episode is from
        bool live = false;
        uint32_t position_ms = 0;  // what the speaker is playing now
        uint32_t duration_ms = 0;  // 0 if not known
        bool user_paused = false;  // stays paused after a conversation
        bool in_list = false;      // there are others to skip to
    };

    static MediaPlayer& GetInstance();
    MediaPlayer(const MediaPlayer&) = delete;
    MediaPlayer& operator=(const MediaPlayer&) = delete;

    void Initialize(Config config);

    // Replaces the current track. False for a URL that is not http(s).
    bool Play(MediaTrack track);
    void Stop();
    // The user's pause. False if nothing is on.
    bool SetPaused(bool paused);
    // What is on now, with an empty url for nothing.
    MediaTrack GetTrack() const;
    // Changes with every Play and Stop, so slow work can tell that the user
    // went on to something else.
    uint32_t session() const { return session_.load(); }
    // For a track asked for in a conversation: ends the conversation once the
    // assistant's reply has played, so the track can start.
    void EndConversationAfterReply();

    MediaState state() const { return state_.load(); }
    bool IsActive() const { return state_.load() != MediaState::kStopped; }
    // On and not paused by the user: the board must stay awake for it.
    bool NeedsPower() const { return IsActive() && !user_paused_.load(); }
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
    // kTs is MPEG-TS, the container of HLS segments, with MP3 or AAC inside.
    // kPlaylist and kFeed are only answers of CodecFrom...(): they never
    // reach codec_. kFeedEnd: the feed has no older episode to go on with.
    enum class Codec { kUnknown, kMp3, kAac, kTs, kPlaylist, kFeed, kFeedEnd, kUnsupported };
    struct LyricLine {
        uint32_t time_ms;
        std::string text;
    };

    MediaPlayer() = default;
    static const char* CodecName(Codec codec);
    static Codec CodecFromType(const std::string& content_type);
    static Codec CodecFromBytes(const char* data, size_t size);

    Config config_;
    RingbufHandle_t ring_ = nullptr;
    TaskHandle_t source_task_ = nullptr;
    TaskHandle_t decode_task_ = nullptr;

    mutable std::mutex mutex_;
    MediaTrack track_;                // the session's track, under mutex_
    std::vector<LyricLine> lyrics_;   // under mutex_
    std::string title_;               // under mutex_
    uint32_t duration_ms_ = 0;        // under mutex_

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
    std::atomic<bool> user_paused_{false};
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
    bool MayPlay() const {
        return !user_paused_.load() && (!config_.can_play || config_.can_play());
    }
    bool SourceWanted(uint32_t session) const {
        return session_.load() == session && decode_done_.load() != session;
    }

    void Stream(const MediaTrack& track, uint32_t session);
    // Plays the playlist open in http: source is the link that led to it, url
    // its address, text what was already read of it.
    void StreamHls(const std::string& source, uint32_t session, Http& http, std::string url,
                   std::string text, char* buffer);
    // Finds the track's episode in the feed open in http, reading no further
    // than that. False if the connection failed; an empty url if the feed does
    // not have it.
    bool ReadFeed(Http& http, uint32_t session, const MediaTrack& track, std::string text,
                  PodcastEpisode* episode);
    // False if the segment did not come whole.
    bool StreamSegment(Http& http, std::string url, uint32_t session, char* buffer,
                       size_t* received, int* status);
    // Follows redirects: url becomes the address that answered. True for 2xx.
    bool OpenUrl(Http& http, std::string& url, size_t offset, int* status);
    bool ReadText(Http& http, uint32_t session, size_t max_bytes, int timeout_ms,
                  std::string* text);
    void SetCodec(uint32_t session, Codec codec);
    // While paused with enough buffered, closes the connection and waits. False
    // then: ask for the rest again.
    bool PushToRing(Http& http, const char* data, size_t size, uint32_t session);
    void WaitSource(uint32_t session, int64_t until_us);
    void FetchLyrics(const std::string& url, uint32_t session);
    // False if the track ended without a sound.
    bool PlaySession(const MediaTrack& track, uint32_t session);
    void FlushRing();
    size_t RingFill() const;
    void SetState(MediaState state);
    void ClearSpectrum();
    void CheckEndConversation();
    bool WaitFor(uint32_t session, const std::function<bool()>& done, int timeout_ms);
};

#endif  // MEDIA_PLAYER_H
