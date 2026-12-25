#include "media_tools.h"

#include <algorithm>
#include <iterator>
#include <string>
#include <vector>

#include "application.h"
#include "mcp_server.h"
#include "media_player.h"
#include "zing_music.h"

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

// What the assistant reads of an entry, after its key.
const char* AboutOf(const Station& station) { return station.name; }
const char* AboutOf(const Podcast& podcast) { return podcast.about; }

// A required parameter that picks an entry of a list by its key.
template <typename T, size_t N>
Property ChoiceOf(const char* name, const T (&list)[N], std::string description) {
    std::vector<std::string> keys;
    for (const auto& entry : list) {
        keys.push_back(entry.key);
        description += "\n- ";
        description += entry.key;
        description += ": ";
        description += AboutOf(entry);
    }
    return Property(name, kPropertyTypeString)
        .SetDescription(description)
        .SetEnum(std::move(keys));
}

// The entry chosen with ChoiceOf, whose enum lets no other key through.
template <typename T, size_t N>
const T& Chosen(const T (&list)[N], const Property& choice) {
    const auto& key = choice.value<std::string>();
    return *std::find_if(std::begin(list), std::end(list),
                         [&key](const T& entry) { return key == entry.key; });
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

// The track starts once the device is idle: in a conversation, that is after
// the assistant's reply.
ToolResult Start(MediaTrack track) {
    std::string title = track.title;
    if (!MediaPlayer::GetInstance().Play(std::move(track))) {
        return std::unexpected("Not played: the URL must start with http:// or https://.");
    }
    if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
        MediaPlayer::GetInstance().EndConversationAfterReply();
        return "Starting \"" + title +
               "\" once this conversation ends. The device ends it after your reply: keep "
               "the reply short.";
    }
    return "Playing \"" + title + "\".";
}

// The search takes seconds, and the main task must not wait for it: the tool
// answers once the song is found, or with what there is instead.
void PlayFromZing(const PropertyList& properties, ToolReply reply) {
    const uint32_t session = MediaPlayer::GetInstance().session();
    const bool talking = !Application::GetInstance().CanEnterSleepMode();
    auto done = [reply, session, talking](ZingResult found) {
        Application::GetInstance().Schedule([reply, session, talking, found = std::move(found)]() {
            if (!found) {
                reply(found.error());
                return;
            }
            // Meanwhile the user may have stopped the music, put on something
            // else or ended the conversation: a song must not start then.
            if (MediaPlayer::GetInstance().session() != session ||
                (talking && Application::GetInstance().CanEnterSleepMode())) {
                reply("Not played: the user went on to something else during the search.");
                return;
            }
            MediaTrack track;
            track.url = found->url;
            track.title = found->title + " - " + found->artist;
            track.lyrics_url = found->lyrics_url;
            track.duration_s = found->duration_s;
            reply(Start(std::move(track)));
        });
    };
    if (!ZingMusic::GetInstance().Find(properties["title"].value<std::string>(),
                                       properties["artist"].value<std::string>(),
                                       std::move(done))) {
        reply("Not played: another search is still running.");
    }
}

ToolResult Control(const std::string& action) {
    auto& player = MediaPlayer::GetInstance();
    const bool playing = !player.GetTrack().url.empty();
    if (action == "stop") {
        player.Stop();  // even with nothing on: it also calls off a song search
        return std::string(playing ? "Stopped." : "Nothing was playing.");
    }
    if (!playing) {
        return std::string("Nothing is playing.");
    }
    if (action == "pause") {
        player.SetPaused(true);
        return std::string("Paused. It stays paused after this conversation.");
    }
    if (action == "resume") {
        player.SetPaused(false);
        if (Application::GetInstance().GetDeviceState() != kDeviceStateIdle) {
            player.EndConversationAfterReply();
        }
        return std::string("It goes on once this conversation ends. Keep the reply short.");
    }
    auto track = SkippedTrack(action == "next" ? 1 : -1);
    if (track.url.empty()) {
        return std::string("This is a single song or link: there is nothing to skip to.");
    }
    return Start(std::move(track));
}

ToolResult Status() {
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
}

}  // namespace

void RegisterMediaTools() {
    auto& mcp = McpServer::GetInstance();

    if (kZingEnabled) {
        mcp.AddAsyncTool(
            "self.media.play_song",
            "Play a song by its title on the device, from Zing MP3, with synced lyrics if it has "
            "them. Use it whenever the user names a song; for a kind of music without a title use "
            "self.media.play_radio. The search takes a few seconds. If the song is not there or "
            "not free, the result says so and may list others: ask the user which one, then call "
            "this again with that title and artist.",
            PropertyList({
                Property("title", kPropertyTypeString)
                    .SetDescription("The title as it is officially written, with Vietnamese "
                                    "accents, such as \"Diễm Xưa\". Correct what speech "
                                    "recognition may have misheard."),
                Property("artist", kPropertyTypeString, std::string(""))
                    .SetDescription("The singer, only if the user named one. Default: empty, any "
                                    "singer."),
            }),
            PlayFromZing);
    }

    mcp.AddTool("self.media.play_radio",
                "Play a live radio station on the device: Voice of Vietnam (VOV) news, talk and "
                "traffic, Hà Nội radio, or a music station. Also for a kind of music without a "
                "song title: pick the station that fits. For recorded news bulletins, talk or "
                "stories use self.media.play_podcast.",
                PropertyList({ChoiceOf("station", kStations, "The station to play:")}),
                [](const PropertyList& properties) -> ToolResult {
                    return Start(StationTrack(Chosen(kStations, properties["station"])));
                });

    mcp.AddTool("self.media.play_podcast",
                "Play an episode of a Vietnamese podcast on the device: recorded news bulletins, "
                "talk or stories. For a live broadcast use self.media.play_radio. The episode's "
                "own title is in self.media.get_status once it plays.",
                PropertyList({
                    ChoiceOf("show", kPodcasts, "The podcast to play:"),
                    Property("episode", kPropertyTypeInteger, 1, 1, 50)
                        .SetDescription("1 is the newest episode, 2 the one before it, and so on. "
                                        "Default: 1."),
                }),
                [](const PropertyList& properties) -> ToolResult {
                    const auto& show = Chosen(kPodcasts, properties["show"]);
                    MediaTrack track;
                    track.url = show.url;
                    track.title = show.name;
                    track.episode = properties["episode"].value<int>() - 1;
                    track.follow = show.follow;
                    track.in_list = true;
                    return Start(std::move(track));
                });

    mcp.AddTool("self.media.play_url",
                "Play an audio link on the device: an MP3 or AAC file, a live stream, HLS (.m3u8) "
                "included, or the newest episode of a podcast's RSS feed. Only for a link the user "
                "or a tool gave you, never one you made up.",
                PropertyList({
                    Property("url", kPropertyTypeString)
                        .SetDescription("The full http:// or https:// link."),
                    Property("title", kPropertyTypeString, std::string(""))
                        .SetDescription("What the screen shows as its title. Default: empty."),
                    Property("lyrics_url", kPropertyTypeString, std::string(""))
                        .SetDescription("A link to its synced lyrics, an LRC file. Default: empty, "
                                        "no lyrics."),
                }),
                [](const PropertyList& properties) -> ToolResult {
                    MediaTrack track;
                    track.url = properties["url"].value<std::string>();
                    track.title = properties["title"].value<std::string>();
                    track.lyrics_url = properties["lyrics_url"].value<std::string>();
                    return Start(std::move(track));
                });

    mcp.AddTool("self.media.control",
                "Pause, resume, skip or stop the song, radio or podcast on the device.",
                PropertyList({
                    Property("action", kPropertyTypeString)
                        .SetDescription("pause keeps the place, also after this conversation, "
                                        "until resume. next and previous go to another radio "
                                        "station or podcast episode, next being the older "
                                        "episode. stop ends it.")
                        .SetEnum({"pause", "resume", "next", "previous", "stop"}),
                }),
                [](const PropertyList& properties) -> ToolResult {
                    return Control(properties["action"].value<std::string>());
                });

    mcp.AddTool("self.media.get_status",
                "Read what the device is playing: the title, the state (stopped, buffering, "
                "playing or paused), the position, and whether it is live radio. A conversation "
                "pauses it by itself and it goes on afterwards, unless user_paused is true.",
                PropertyList(), [](const PropertyList&) -> ToolResult { return Status(); });
}

bool SkipMedia(int step) {
    auto track = SkippedTrack(step);
    return !track.url.empty() && MediaPlayer::GetInstance().Play(std::move(track));
}
