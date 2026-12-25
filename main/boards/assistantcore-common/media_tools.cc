#include "media_tools.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string>

#include "application.h"
#include "mcp_server.h"
#include "media_player.h"

namespace {

struct Station {
    const char* key;
    const char* name;
    const char* url;
};

// The device plays the public streams straight from the broadcasters; nothing
// passes through or is stored on our servers. The VOV links are the ones VOV's
// own pages play (vovlive.vn, vovgiaothong.vn), all checked 2026-12-25.
// stream.vovmedia.vn, used before, fails its own TLS handshake.
constexpr Station kStations[] = {
    {"VOV1", "VOV1 Thời sự", "https://audio-lss.vov.vn/live/vov1.m3u8"},
    {"VOV2", "VOV2 Văn hóa - Đời sống", "https://audio-lss.vov.vn/live/vov2.m3u8"},
    {"VOV3", "VOV3 Âm nhạc", "https://audio-lss.vov.vn/live/vov3.m3u8"},
    {"VOV4", "VOV4 Dân tộc", "https://audio-lss.vov.vn/live/vov4.m3u8"},
    {"VOV5", "VOV5 Đối ngoại", "https://audio-lss.vov.vn/live/vov5.m3u8"},
    {"VOV_SONATA", "VOV Sonata FM 89", "https://audio-lss.vov.vn/live/sonata.m3u8"},
    {"VOVGT_HN", "VOV Giao thông Hà Nội", "https://play.vovgiaothong.vn/live/gthn3/playlist.m3u8"},
    {"VOVGT_HCM", "VOV Giao thông TP.HCM",
     "https://play.vovgiaothong.vn/live/gthcm3/playlist.m3u8"},
    {"VOVGT_MEKONG", "VOV Giao thông Mekong",
     "https://play.vovgiaothong.vn/live/mekong3/playlist.m3u8"},
    {"VOVGT_DUYENHAI", "VOV Giao thông Duyên Hải",
     "https://play.vovgiaothong.vn/live/duyenhai2/playlist.m3u8"},
    {"HANOI_FM90", "Đài Hà Nội FM 90", "http://14.162.146.90:8000/HANOI90"},
    {"HANOI_FM96", "Đài Hà Nội FM 96", "http://222.252.21.96:8000/HANOI96"},
    {"NHAC_TRU_TINH", "Cherry Radio - Nhạc trữ tình",
     "https://a11.asurahosting.com:6750/radio.mp3"},
    {"M_RADIO", "M Radio Việt Nam - Nhạc giải trí", "https://stream.zeno.fm/4q7y9hvkp2zuv"},
    {"KC_MIXED", "KC Radio - Nhạc quốc tế tổng hợp", "https://kcradio.asia/stream/mixed"},
    {"KC_80S_90S", "KC Radio - Nhạc quốc tế 80s 90s", "https://kcradio.asia/stream/80s90s"},
    {"HANOI_COMMUNITY", "Hà Nội Community Radio - Nhạc độc lập",
     "https://ha-noi-community-radio.radiocult.fm/stream"},
};

// Podcasts by RSS feed, read by the device as well. All of these had new
// episodes in the days before 2026-12-25, but for the bedtime stories, whose
// last ones are from September and October.
struct Podcast {
    const char* key;
    const char* name;   // on the player's top line: at most 164 px wide
    const char* about;  // for the assistant
    const char* url;
    int follow = 0;  // short items: how many to go on with
};
constexpr Podcast kPodcasts[] = {
    {"VNE_DIEMTIN", "VnE Điểm tin", "VnExpress Điểm tin 6h, 21h hằng ngày",
     "https://vnexpress.net/rss/podcast/diem-tin.rss"},
    {"VNE_HOMNAY", "VnE Hôm nay", "VnExpress Hôm nay, một chủ đề thời sự",
     "https://vnexpress.net/rss/podcast/vnexpress-hom-nay.rss"},
    {"VNE_HOPDEN", "VnE Hộp đen", "VnExpress Hộp đen, chuyện vụ án",
     "https://vnexpress.net/rss/podcast/hop-den.rss"},
    {"VNE_TAICHINH", "VnE Tài chính", "VnExpress Tài chính cá nhân",
     "https://vnexpress.net/rss/podcast/tai-chinh-ca-nhan.rss"},
    {"VOV_THOISU", "VOV Thời sự", "Thời sự VOV 6h, 12h, 18h",
     "https://anchor.fm/s/86ec8d4/podcast/rss"},
    {"VOV_TINNHANH", "VOV Tin nhanh", "10 tin ngắn mới nhất",
     "https://anchor.fm/s/86f0c04/podcast/rss", 9},
    {"VOV_KINHTE", "VOV Kinh tế", "kinh tế, tài chính",
     "https://anchor.fm/s/84e912c/podcast/rss"},
    {"VOV_BANLUAN", "VOV Bàn luận", "Sự kiện và bàn luận",
     "https://anchor.fm/s/8535a2c/podcast/rss"},
    {"VOV_KHOAHOC", "VOV Khoa học", "khoa học, công nghệ",
     "https://anchor.fm/s/89fc894/podcast/rss"},
    {"VOVGT_GOCNHIN", "VOV Góc nhìn", "Sự việc & Góc nhìn, bình luận đô thị",
     "https://anchor.fm/s/23ae4638/podcast/rss"},
    {"VOVGT_SONG", "VOV Sống ++", "Sống ++, phố phường, đời sống",
     "https://anchor.fm/s/3022a5a8/podcast/rss"},
    {"VOV2_DOISONG", "Podcast VOV2", "gia đình, sức khỏe",
     "https://vovmedia.vn/podcasts/podcast-vov2/feed.xml"},
    {"VOV_COTICH", "Truyện cổ tích", "truyện cổ tích cho bé",
     "https://vovmedia.vn/podcasts/ke-chuyen-va-hat-ru/feed.xml"},
    {"VOV_TRUYENDEM", "VOV Đêm khuya", "Đọc truyện đêm khuya",
     "https://anchor.fm/s/1177db9b0/podcast/rss"},
    {"VOV_HATGIONG", "VOV Hạt giống", "Hạt giống tâm hồn, chuyện ngắn ý nghĩa",
     "https://vovmedia.vn/podcasts/hat-giong-tam-hon/feed.xml"},
};

std::string Normalize(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (isalnum(static_cast<unsigned char>(c))) {
            out += static_cast<char>(toupper(static_cast<unsigned char>(c)));
        }
    }
    return out;
}

template <typename T, size_t N>
const T* Find(const T (&list)[N], const std::string& wanted) {
    std::string key = Normalize(wanted);
    for (const auto& entry : list) {
        if (Normalize(entry.key) == key) {
            return &entry;
        }
    }
    return nullptr;
}

// What the assistant reads of an entry, after its key.
constexpr const char* AboutOf(const Station& station) { return station.name; }
constexpr const char* AboutOf(const Podcast& podcast) { return podcast.about; }

// Voice models take 1024 characters of a tool's description and the server
// cuts the rest: a longer list would lose its last entries unseen.
constexpr size_t kMaxListChars = 1024 - 340;  // 340 for the text around it
template <typename T, size_t N>
consteval size_t ListChars(const T (&list)[N]) {
    size_t chars = 0;
    for (const auto& entry : list) {
        chars += 5;  // "\n- " and ": "
        for (const char* text : {entry.key, AboutOf(entry)}) {
            for (; *text != 0; text++) {
                chars += (*text & 0xC0) != 0x80;  // UTF-8: not a continuation byte
            }
        }
    }
    return chars;
}
static_assert(ListChars(kStations) <= kMaxListChars);
static_assert(ListChars(kPodcasts) <= kMaxListChars);

template <typename T, size_t N>
std::string ListOf(const T (&list)[N]) {
    std::string text;
    for (const auto& entry : list) {
        text += "\n- ";
        text += entry.key;
        text += ": ";
        text += AboutOf(entry);
    }
    return text;
}

MediaTrack StationTrack(const Station& station) {
    MediaTrack track;
    track.url = station.url;
    track.title = station.name;
    track.live = true;
    track.in_list = true;
    return track;
}

// What to play to skip step places, or an empty url.
MediaTrack SkippedTrack(int step) {
    MediaTrack track = MediaPlayer::GetInstance().GetTrack();
    if (!track.in_list) {
        return {};
    }
    if (track.live) {
        constexpr int kCount = std::size(kStations);
        for (int i = 0; i < kCount; i++) {
            if (track.url == kStations[i].url) {
                return StationTrack(kStations[(i + step + kCount) % kCount]);
            }
        }
        return {};
    }
    track.episode += step;
    if (track.from_url.empty()) {
        track.episode = std::max(0, track.episode);
    }
    if (track.follow > 0) {
        track.follow = std::max(0, track.follow - step);
    }
    return track;
}

// Firmware is built without C++ exceptions: errors go back as text.
// The track starts once the device is idle: in a conversation, that is
// after the assistant's reply.
std::string Start(MediaTrack track) {
    std::string title = track.title;
    if (!MediaPlayer::GetInstance().Play(std::move(track))) {
        return "Not played: the URL must start with http:// or https://.";
    }
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        MediaPlayer::GetInstance().EndConversationAfterReply();
        return "Starting \"" + title +
               "\" once this conversation ends. The device ends it after your reply: keep "
               "the reply short.";
    }
    return "Playing \"" + title + "\".";
}

}  // namespace

void RegisterMediaTools() {
    auto& mcp = McpServer::GetInstance();

    mcp.AddTool(
        "self.radio.play",
        "Play a live radio station on the device speaker: Voice of Vietnam (VOV) news, talk and "
        "traffic, or a music station. For music of a kind without a song title, pick the "
        "station that fits. Stations:" + ListOf(kStations) +
            "\nSaying the wake word pauses the radio for a conversation; it rejoins live "
            "afterwards.",
        PropertyList({Property("station", kPropertyTypeString)}),
        [](const PropertyList& properties) -> ReturnValue {
            auto station = Find(kStations, properties["station"].value<std::string>());
            if (station == nullptr) {
                return std::string("Unknown station. Stations:") + ListOf(kStations);
            }
            return Start(StationTrack(*station));
        });

    mcp.AddTool(
        "self.podcast.play",
        "Play an episode of a Vietnamese podcast on the device speaker: news bulletins, talk or "
        "stories, recorded. For a live broadcast use self.radio.play. Shows:" + ListOf(kPodcasts) +
            "\nepisode 1 is the newest, 2 the one before it. Its title shows on the screen and, "
            "once it plays, in self.music.get_status. A conversation pauses it; it goes on "
            "afterwards.",
        PropertyList({Property("show", kPropertyTypeString),
                      Property("episode", kPropertyTypeInteger, 1, 1, 50)}),
        [](const PropertyList& properties) -> ReturnValue {
            auto show = Find(kPodcasts, properties["show"].value<std::string>());
            if (show == nullptr) {
                return std::string("Unknown show. Shows:") + ListOf(kPodcasts);
            }
            MediaTrack track;
            track.url = show->url;
            track.title = show->name;
            track.episode = properties["episode"].value<int>() - 1;
            track.follow = show->follow;
            track.in_list = true;
            return Start(std::move(track));
        });

    mcp.AddTool(
        "self.music.play_url",
        "Play an audio stream from a URL on the device speaker: an MP3 or AAC file or a "
        "live stream over HTTP(S), HLS (.m3u8) included, or the newest episode of a podcast's RSS "
        "link. Pass lyrics_url, an LRC file, to show the synced lyrics. A conversation "
        "pauses the music; it goes on afterwards.",
        PropertyList({
            Property("url", kPropertyTypeString),
            Property("title", kPropertyTypeString, std::string("")),
            Property("lyrics_url", kPropertyTypeString, std::string("")),
        }),
        [](const PropertyList& properties) -> ReturnValue {
            MediaTrack track;
            track.url = properties["url"].value<std::string>();
            track.title = properties["title"].value<std::string>();
            track.lyrics_url = properties["lyrics_url"].value<std::string>();
            return Start(std::move(track));
        });

    mcp.AddTool(
        "self.music.control",
        "Control the music, radio or podcast on the device: pause keeps the place until resume; "
        "next and previous go to another radio station or podcast episode, next being the older "
        "episode. To end it use self.music.stop.",
        PropertyList({Property("action", kPropertyTypeString)}),
        [](const PropertyList& properties) -> ReturnValue {
            auto& player = MediaPlayer::GetInstance();
            const auto action = Normalize(properties["action"].value<std::string>());
            if (player.GetTrack().url.empty()) {
                return std::string("Nothing is playing.");
            }
            if (action == "PAUSE") {
                player.SetPaused(true);
                return std::string("Paused. It stays paused after this conversation.");
            }
            if (action == "RESUME") {
                player.SetPaused(false);
                if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
                    player.EndConversationAfterReply();
                }
                return std::string("It goes on once this conversation ends. Keep the reply short.");
            }
            if (action != "NEXT" && action != "PREVIOUS") {
                return std::string("Unknown action: use pause, resume, next or previous.");
            }
            auto track = SkippedTrack(action == "NEXT" ? 1 : -1);
            if (track.url.empty()) {
                return std::string("This is a single link: there is nothing to skip to.");
            }
            return Start(std::move(track));
        });

    mcp.AddTool("self.music.stop", "Stop the music, radio or podcast playing on the device.",
                PropertyList(), [](const PropertyList&) -> ReturnValue {
                    MediaPlayer::GetInstance().Stop();
                    return true;
                });

    mcp.AddTool("self.music.get_status",
                "What the device is playing: the title, whether it is live radio, and the "
                "state (stopped, buffering, playing or paused). A conversation pauses it; it goes "
                "on afterwards unless user_paused.",
                PropertyList(), [](const PropertyList&) -> ReturnValue {
                    auto status = MediaPlayer::GetInstance().GetStatus();
                    auto json = cJSON_CreateObject();
                    cJSON_AddStringToObject(json, "state", MediaStateName(status.state));
                    if (status.state != MediaState::kStopped) {
                        cJSON_AddStringToObject(json, "title", status.title.c_str());
                        if (!status.source.empty()) {
                            cJSON_AddStringToObject(json, "show", status.source.c_str());
                        }
                        if (status.duration_ms != 0) {
                            cJSON_AddNumberToObject(json, "duration_s", status.duration_ms / 1000);
                        }
                        cJSON_AddBoolToObject(json, "live", status.live);
                        cJSON_AddBoolToObject(json, "user_paused", status.user_paused);
                        cJSON_AddNumberToObject(json, "position_s", status.position_ms / 1000);
                    }
                    return json;
                });
}

bool SkipMedia(int step) {
    auto track = SkippedTrack(step);
    return !track.url.empty() && MediaPlayer::GetInstance().Play(std::move(track));
}
