"""The self.media.* tools on the host: what the model reads, and what each call does.

Needs cJSON and mbedTLS headers; MCP_CJSON_CFLAGS and MCP_CJSON_LIBS as in test_mcp_server.py.
"""
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
SHARED = ROOT / "main/boards/assistantcore-common"

# media_tools.cc with the real mcp_server.h; the player, the app and Zing are fakes.
STUBS = r'''
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>
#include <string>
#include "mcp_server.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)

enum DeviceState { kDeviceStateIdle, kDeviceStateListening };
struct Application {
    DeviceState state = kDeviceStateIdle;
    std::deque<std::function<void()>> jobs;
    static Application& GetInstance() { static Application a; return a; }
    DeviceState GetDeviceState() { return state; }
    bool CanEnterSleepMode() { return state == kDeviceStateIdle; }
    void Schedule(std::function<void()> job) { jobs.push_back(std::move(job)); }
    void Drain() { while (!jobs.empty()) { auto job = std::move(jobs.front()); jobs.pop_front(); job(); } }
};

struct MediaTrack { std::string url, title, lyrics_url; int duration_s = 0; bool live = false, in_list = false;
                    int episode = 0, follow = 0; std::string from_url; };
enum class MediaState { kStopped, kPlaying };
inline const char* MediaStateName(MediaState s) { return s == MediaState::kStopped ? "stopped" : "playing"; }
struct MediaPlayer {
    struct Status { MediaState state; std::string title, source; bool live = false, user_paused = false;
                    uint32_t position_ms = 0, duration_ms = 0; };
    MediaTrack track; bool paused = false, ends = false; uint32_t number = 0;
    static MediaPlayer& GetInstance() { static MediaPlayer p; return p; }
    bool Play(MediaTrack t) { if (!t.url.starts_with("http")) return false; track = t; number++; return true; }
    void Stop() { track = {}; number++; }
    bool SetPaused(bool p) { paused = p; return true; }
    MediaTrack GetTrack() const { return track; }
    uint32_t session() const { return number; }
    void EndConversationAfterReply() { ends = true; }
    Status GetStatus() const { return {track.url.empty() ? MediaState::kStopped : MediaState::kPlaying,
                                       track.title, "", track.live, paused, 61000, 0}; }
};

constexpr bool kZingEnabled = true;
struct ZingSong { std::string title, artist, url, lyrics_url; int duration_s = 0; };
using ZingResult = std::expected<ZingSong, std::string>;
struct ZingMusic {
    std::function<void(ZingResult)> done; std::string title, artist;
    static ZingMusic& GetInstance() { static ZingMusic z; return z; }
    bool Find(std::string t, std::string a, std::function<void(ZingResult)> d) {
        if (done) return false;
        title = t; artist = a; done = std::move(d); return true; }
    void Answer(ZingResult r) { auto d = std::move(done); done = nullptr; d(std::move(r)); }
};

std::vector<std::unique_ptr<McpTool>> tools;
void McpServer::AddTool(const std::string& n, const std::string& d, const PropertyList& p, ToolCallback c) {
    tools.push_back(std::make_unique<McpTool>(n, d, p, std::move(c))); }
void McpServer::AddAsyncTool(const std::string& n, const std::string& d, const PropertyList& p,
                             AsyncToolCallback c) {
    tools.push_back(std::make_unique<McpTool>(n, d, p, std::move(c))); }
McpServer::McpServer() {}
McpServer::~McpServer() {}
'''

MAIN = r'''
using Args = std::map<std::string, std::variant<int, std::string>>;
std::string answer;
// As McpServer::DoToolCall does it. "!" in front of an error.
std::string Call(const std::string& name, Args args = {}) {
    auto& tool = **std::find_if(tools.begin(), tools.end(), [&](auto& t) { return t->name() == name; });
    PropertyList list = tool.properties();
    for (auto& p : list) {
        if (!args.count(p.name())) continue;
        auto set = std::visit([&p](auto& v) { return p.set_value(v); }, args[p.name()]);
        if (!set) return "!" + set.error();
    }
    auto text = [](std::expected<std::string, std::string> r) {
        if (!r) return "!" + r.error();
        CJsonUniquePtr json(cJSON_Parse(r->c_str()));
        return std::string(cJSON_GetObjectItem(cJSON_GetArrayItem(
            cJSON_GetObjectItem(json.get(), "content"), 0), "text")->valuestring);
    };
    answer.clear();
    if (tool.is_async()) {
        tool.CallAsync(list, [text](ToolResult r) { answer = text(McpTool::Serialize(std::move(r), {})); });
        return answer;
    }
    return text(tool.Call(list));
}
bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

int main() {
    auto& app = Application::GetInstance();
    auto& player = MediaPlayer::GetInstance();
    auto& zing = ZingMusic::GetInstance();
    RegisterMediaTools();
    for (auto& tool : tools) puts(tool->to_json().c_str());

    // Nothing on yet.
    CHECK(Call("self.media.control", {{"action", "pause"}}) == "Nothing is playing.");
    CHECK(Call("self.media.control", {{"action", "stop"}}) == "Nothing was playing.");
    CHECK(Call("self.media.get_status") == "{\"state\":\"stopped\"}");
    CHECK(!SkipMedia(1));

    // Stations, and round the end of the list.
    CHECK(Call("self.media.play_radio", {{"station", "VOV1"}}) == "Playing \"VOV1 Thời sự\".");
    CHECK(player.track.live && player.track.in_list);
    CHECK(Call("self.media.control", {{"action", "previous"}}) ==
          "Playing \"Hà Nội Community Radio - Nhạc độc lập\".");
    CHECK(SkipMedia(1) && player.track.title == "VOV1 Thời sự");
    CHECK(Has(Call("self.media.play_radio", {{"station", "VOV9"}}), "!Property 'station': must be one of VOV1, "));
    CHECK(player.track.title == "VOV1 Thời sự");

    // Episodes: next is the older one, and the newest has none before it.
    CHECK(Call("self.media.play_podcast", {{"show", "VOV_TINNHANH"}, {"episode", 2}}) ==
          "Playing \"VOV Tin nhanh\".");
    CHECK(player.track.episode == 1 && player.track.follow == 9 && !player.track.live);
    Call("self.media.control", {{"action", "next"}});
    CHECK(player.track.episode == 2 && player.track.follow == 8);
    Call("self.media.play_podcast", {{"show", "VNE_HOPDEN"}});
    Call("self.media.control", {{"action", "previous"}});
    CHECK(player.track.episode == 0);

    // A link has nothing to skip to, and must be one.
    CHECK(Call("self.media.play_url", {{"url", "http://x/a.mp3"}, {"title", "A"}}) == "Playing \"A\".");
    CHECK(Has(Call("self.media.control", {{"action", "next"}}), "nothing to skip to"));
    CHECK(Call("self.media.play_url", {{"url", "file:///a"}}).starts_with("!Not played"));
    CHECK(player.track.title == "A");

    // In a conversation: after the reply.
    app.state = kDeviceStateListening;
    CHECK(Has(Call("self.media.control", {{"action", "pause"}}), "stays paused") && player.paused && !player.ends);
    CHECK(Has(Call("self.media.control", {{"action", "resume"}}), "once this conversation ends"));
    CHECK(!player.paused && player.ends);
    CHECK(Has(Call("self.media.play_radio", {{"station", "VOV3"}}), "once this conversation ends"));

    // A song: found, not found, and called off by a stop even with nothing on.
    const ZingSong song{"Diễm Xưa", "Khánh Ly", "http://z/1", "http://z/1.lrc", 300};
    CHECK(Call("self.media.play_song", {{"title", "Diễm Xưa"}, {"artist", "Khánh Ly"}}).empty());
    CHECK(zing.title == "Diễm Xưa" && zing.artist == "Khánh Ly");
    zing.Answer(song); app.Drain();
    CHECK(Has(answer, "Starting \"Diễm Xưa - Khánh Ly\"") && player.track.duration_s == 300);
    CHECK(Has(Call("self.media.control", {{"action", "next"}}), "nothing to skip to"));
    Call("self.media.play_song", {{"title", "B"}});
    CHECK(Has(Call("self.media.play_song", {{"title", "C"}}), "another search"));
    zing.Answer(std::unexpected("Not played: only for VIP accounts.")); app.Drain();
    CHECK(answer == "Not played: only for VIP accounts.");  // an answer, not a failure
    CHECK(Call("self.media.control", {{"action", "stop"}}) == "Stopped.");
    Call("self.media.play_song", {{"title", "D"}});
    CHECK(Call("self.media.control", {{"action", "stop"}}) == "Nothing was playing.");
    zing.Answer(song); app.Drain();
    CHECK(player.track.url.empty());
}
'''


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class MediaToolsTest(unittest.TestCase):
    def test_tools(self):
        flags = shlex.split(os.environ.get("MCP_CJSON_CFLAGS", "-I/usr/include/cjson"))
        libs = shlex.split(os.environ.get("MCP_CJSON_LIBS", "-lcjson -lmbedcrypto"))
        with tempfile.TemporaryDirectory() as directory:
            build = pathlib.Path(directory)
            (build / "esp_system.h").write_text(
                "#pragma once\n#include <cstdlib>\n"
                "[[noreturn]] inline void esp_system_abort(const char*) { std::abort(); }\n")
            code = "\n".join(line for line in (SHARED / "media_tools.cc").read_text().splitlines()
                             if not line.startswith('#include "'))
            (build / "test.cc").write_text("\n".join(
                ("#include <map>", STUBS, "void RegisterMediaTools(); bool SkipMedia(int step);",
                 code, MAIN)))
            probe = subprocess.run(["c++", "-std=c++23", *flags, "-fsyntax-only", "-x", "c++", "-"],
                                   input="#include <cJSON.h>\n#include <mbedtls/base64.h>\n",
                                   text=True, capture_output=True)
            if probe.returncode:
                self.skipTest("requires cJSON and mbedTLS headers: " + probe.stderr)
            compiled = subprocess.run(
                ["c++", "-std=c++23", "-fsanitize=address,undefined", *flags, f"-I{build}",
                 f"-I{ROOT / 'main'}", str(build / "test.cc"), *libs, "-o", str(build / "test")],
                capture_output=True, text=True)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            run = subprocess.run([str(build / "test")], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)

        tools = [json.loads(line) for line in run.stdout.splitlines()]
        self.assertEqual([tool["name"].removeprefix("self.media.") for tool in tools],
                         ["play_song", "play_radio", "play_podcast", "play_url", "control",
                          "get_status"])
        for tool in tools:
            with self.subTest(tool=tool["name"]):
                # Voice models read no more of it; the server cuts the rest.
                self.assertLessEqual(len(tool["description"]), 1024)
                for name, schema in tool["inputSchema"]["properties"].items():
                    self.assertIn("description", schema, name)
                    if "default" in schema:  # strict mode and Gemini drop the default itself
                        self.assertIn("Default: ", schema["description"], name)
                    for value in schema.get("enum", []):
                        self.assertIn(value, schema["description"], name)
                # One tool must fit a page of tools/list.
                self.assertLess(len(json.dumps(tool, ensure_ascii=False).encode()), 7000)


if __name__ == "__main__":
    unittest.main()
