#pragma once
#include <cstdint>
#include <string>

enum class MediaState { kStopped, kBuffering, kPlaying, kPaused };

struct MediaPlayer {
    static constexpr int kSpectrumBars = 16;
    struct Status {
        MediaState state = MediaState::kStopped;
        std::string title;
        std::string source;
        bool live = false;
        uint32_t position_ms = 0;
        uint32_t duration_ms = 0;
        bool user_paused = false;
        bool in_list = false;
    };
    static MediaPlayer& GetInstance() {
        static MediaPlayer player;
        return player;
    }
    Status status;
    std::string lyric, next_lyric;
    bool IsActive() { return status.state != MediaState::kStopped; }
    void SetSpectrumEnabled(bool) {}
    Status GetStatus() { return status; }
    void GetSpectrum(uint8_t* bars) {
        for (int i = 0; i < kSpectrumBars; i++) bars[i] = status.user_paused ? 0 : 255 - 14 * i;
    }
    bool HasLyrics() { return !lyric.empty(); }
    void GetLyrics(uint32_t, int* index, std::string* current, std::string* next) {
        *index = 0;
        *current = lyric;
        *next = next_lyric;
    }
};
