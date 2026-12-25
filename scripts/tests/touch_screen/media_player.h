#pragma once
#include <cstdint>
#include <string>

enum class MediaState { kStopped, kBuffering, kPlaying };

struct MediaPlayer {
    static constexpr int kSpectrumBars = 16;
    struct Status {
        MediaState state = MediaState::kStopped;
        std::string title;
        bool live = false;
        uint32_t position_ms = 0;
    };
    static MediaPlayer& GetInstance() {
        static MediaPlayer player;
        return player;
    }
    bool IsActive() { return false; }
    void SetSpectrumEnabled(bool) {}
    Status GetStatus() { return {}; }
    void GetSpectrum(uint8_t*) {}
    bool HasLyrics() { return false; }
    void GetLyrics(uint32_t, int*, std::string*, std::string*) {}
};
