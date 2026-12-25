#ifndef ZING_MUSIC_H
#define ZING_MUSIC_H

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Zing MP3 has no public API: this is the one its own web page uses, and it
// can change any day. False leaves the tool out of the firmware.
inline constexpr bool kZingEnabled = true;

struct ZingSong {
    std::string id;
    std::string title;
    std::string artist;
    int duration_s = 0;
    bool free = false;  // the others are for VIP accounts, and are left alone
    bool has_lyrics = false;
    // Of the song to play.
    std::string url;
    std::string lyrics_url;
};

// The song, or for the assistant why there is none.
using ZingResult = std::expected<ZingSong, std::string>;

// Finds a song by name on Zing MP3, from the device itself: nothing passes
// through our servers.
class ZingMusic {
public:
    using Done = std::function<void(ZingResult)>;

    static ZingMusic& GetInstance();
    ZingMusic(const ZingMusic&) = delete;
    ZingMusic& operator=(const ZingMusic&) = delete;

    // Returns at once; done is called from the search's own task, within about
    // 25 s. artist may be empty. False if another search is still running. The
    // main task.
    bool Find(std::string title, std::string artist, Done done);

private:
    ZingMusic() = default;
    static void TaskEntry(void* arg);

    TaskHandle_t task_ = nullptr;
    std::atomic<bool> busy_{false};
    // Written before the task is woken, and by nobody else while busy_.
    std::string title_;
    std::string artist_;
    Done done_;
};

// The parts below are here for the tests.
namespace zing {

using Params = std::vector<std::pair<std::string, std::string>>;

// params include ctime and version.
std::string Signature(std::string_view path, const Params& params);
bool Gunzip(std::string_view data, std::string* out);
// The raw text of a member of the object, empty if it has none. Members of
// objects inside it do not count.
std::string_view JsonMember(std::string_view object, std::string_view name);
std::vector<ZingSong> ParseSearch(std::string_view body);
// The song that was asked for, or what to say instead: never another song.
ZingResult Pick(const std::vector<ZingSong>& songs, const std::string& title,
                const std::string& artist);

}  // namespace zing

#endif  // ZING_MUSIC_H
