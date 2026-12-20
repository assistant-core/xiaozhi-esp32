#include "media_tools.h"

#include <algorithm>
#include <cctype>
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

// Voice of Vietnam's public streams. The device plays them straight
// from VOV; nothing passes through or is stored on our servers.
//
// Off until the device can connect: stream.vovmedia.vn answers our TLS
// ClientHello with a fatal internal_error alert (checked 2026-12-20). Without
// the tool the assistant cannot promise a station that never plays.
constexpr bool kRadioEnabled = false;
constexpr Station kStations[] = {
    {"VOV1", "VOV1 Thời sự", "https://stream.vovmedia.vn/vov-1"},
    {"VOV2", "VOV2 Văn hóa - Đời sống", "https://stream.vovmedia.vn/vov-2"},
    {"VOV3", "VOV3 Âm nhạc", "https://stream.vovmedia.vn/vov-3"},
    {"VOV5", "VOV5 Đối ngoại", "https://stream.vovmedia.vn/vov5"},
    {"VOVGT_HN", "VOV Giao thông Hà Nội", "https://stream.vovmedia.vn/vovgt-hn"},
    {"VOVGT_HCM", "VOV Giao thông TP.HCM", "https://stream.vovmedia.vn/vovgt-hcm"},
    {"VOV_MEKONG", "VOV Mekong FM", "https://stream.vovmedia.vn/vovmekong"},
    {"VOV4_MIENTRUNG", "VOV4 Miền Trung", "https://stream.vovmedia.vn/vov4mt"},
    {"VOV4_TAYBAC", "VOV4 Tây Bắc", "https://stream.vovmedia.vn/vov4tb"},
    {"VOV4_DONGBAC", "VOV4 Đông Bắc", "https://stream.vovmedia.vn/vov4db"},
    {"VOV4_TAYNGUYEN", "VOV4 Tây Nguyên", "https://stream.vovmedia.vn/vov4tn"},
    {"VOV4_DBSCL", "VOV4 Đồng bằng sông Cửu Long", "https://stream.vovmedia.vn/vov4dbscl"},
    {"VOV4_HCM", "VOV4 TP.HCM", "https://stream.vovmedia.vn/vov4hcm"},
    {"VOV_ENGLISH", "VOV English 24/7", "https://stream.vovmedia.vn/vov247"},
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

const Station* FindStation(const std::string& wanted) {
    std::string key = Normalize(wanted);
    for (const auto& station : kStations) {
        if (Normalize(station.key) == key) {
            return &station;
        }
    }
    return nullptr;
}

std::string StationList() {
    std::string list;
    for (const auto& station : kStations) {
        list += "\n- ";
        list += station.key;
        list += ": ";
        list += station.name;
    }
    return list;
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

    if (kRadioEnabled) {
        mcp.AddTool(
            "self.radio.play",
            "Play a Vietnamese radio station (Voice of Vietnam, live) on the device speaker. "
            "Stations:" + StationList() +
                "\nSaying the wake word pauses the radio for a conversation; it rejoins live afterwards.",
            PropertyList({Property("station", kPropertyTypeString)}),
            [](const PropertyList& properties) -> ReturnValue {
                auto station = FindStation(properties["station"].value<std::string>());
                if (station == nullptr) {
                    return std::string("Unknown station. Stations:") + StationList();
                }
                MediaTrack track;
                track.url = station->url;
                track.title = station->name;
                track.live = true;
                return Start(std::move(track));
            });
    }

    mcp.AddTool(
        "self.music.play_url",
        "Play an audio stream from a URL on the device speaker: an MP3 or AAC file or a "
        "live stream over HTTP(S). Pass lyrics_url, an LRC file, to show the synced lyrics. "
        "A conversation pauses the music; it goes on afterwards.",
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

    mcp.AddTool("self.music.stop", "Stop the music or radio playing on the device.",
                PropertyList(), [](const PropertyList&) -> ReturnValue {
                    MediaPlayer::GetInstance().Stop();
                    return true;
                });

    mcp.AddTool("self.music.get_status",
                "What the device is playing: the title, whether it is live radio, and the "
                "state (stopped, buffering, playing, or paused for this conversation).",
                PropertyList(), [](const PropertyList&) -> ReturnValue {
                    auto status = MediaPlayer::GetInstance().GetStatus();
                    auto json = cJSON_CreateObject();
                    cJSON_AddStringToObject(json, "state", MediaStateName(status.state));
                    if (status.state != MediaState::kStopped) {
                        cJSON_AddStringToObject(json, "title", status.title.c_str());
                        cJSON_AddBoolToObject(json, "live", status.live);
                        cJSON_AddNumberToObject(json, "position_s", status.position_ms / 1000);
                    }
                    return json;
                });
}
