"""Run the real Zing MP3 search on the host, against a scripted server.

Needs mbedTLS 3 and zlib headers; MCP_CJSON_CFLAGS and MCP_CJSON_LIBS as in test_mcp_server.py.
"""
import gzip
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
import unittest

from test_media_player import HEADERS as PLAYER_HEADERS

ROOT = pathlib.Path(__file__).resolve().parents[2]
SHARED = ROOT / "main/boards/assistantcore-common"
CJSON = ROOT / "managed_components/espressif__cjson/cJSON"

HEADERS = {
    **{name: PLAYER_HEADERS[name] for name in ("freertos/FreeRTOS.h", "freertos/task.h",
                                               "esp_timer.h")},
    "esp_heap_caps.h": PLAYER_HEADERS["esp_heap_caps.h"] + r'''
inline size_t heap_caps_get_free_size(int) { return 0; }
inline size_t heap_caps_get_minimum_free_size(int) { return 0; }
''',
    "esp_log.h": PLAYER_HEADERS["esp_log.h"],
    # The ROM's inflate, by zlib.
    "miniz.h": r'''
#pragma once
#include <zlib.h>
using mz_uint8 = unsigned char;
struct tinfl_decompressor { char state[11000]; };
enum tinfl_status { TINFL_STATUS_FAILED = -1, TINFL_STATUS_DONE = 0 };
constexpr int TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF = 4;
#define tinfl_init(r) ((r)->state[0] = 0)
inline tinfl_status tinfl_decompress(tinfl_decompressor*, const mz_uint8* in, size_t* in_size,
                                     mz_uint8*, mz_uint8* out, size_t* out_size, int) {
    z_stream z = {};
    inflateInit2(&z, -15);
    z.next_in = const_cast<mz_uint8*>(in); z.avail_in = *in_size;
    z.next_out = out; z.avail_out = *out_size;
    const int status = inflate(&z, Z_FINISH);
    *out_size = z.total_out;
    inflateEnd(&z);
    return status == Z_STREAM_END ? TINFL_STATUS_DONE : TINFL_STATUS_FAILED;
}
''',
    "board.h": r'''
#pragma once
#include <algorithm>
#include <cstring>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
struct NetworkError { std::string ToString() const { return "error"; } };
template <typename T = void> using NetworkResult = std::expected<T, NetworkError>;
using Fields = std::map<std::string, std::string>;
struct Answer { int status = 200; std::string body; std::string cookie; bool broken = false; };
struct Request { std::string url; Fields headers; };
inline std::function<Answer(const Request&)> serve;
inline std::vector<Request> requests;
struct Http {
    Fields headers;
    Answer answer;
    size_t offset = 0;
    void SetTimeout(int) {}
    void SetKeepAlive(bool) {}
    void SetHeader(const std::string& k, const std::string& v) { headers[k] = v; }
    NetworkResult<> Open(const std::string&, const std::string& url) {
        requests.push_back({url, headers});
        headers.clear();
        offset = 0;
        answer = serve(requests.back());
        if (answer.status == 0) return std::unexpected(NetworkError());
        return {};
    }
    NetworkResult<int> GetStatusCode() { return answer.status; }
    std::string GetResponseHeader(const std::string&) { return answer.cookie; }
    NetworkResult<int> Read(char* buffer, size_t size) {
        if (answer.broken && offset > 0) return std::unexpected(NetworkError());
        const size_t n = std::min({size, answer.body.size() - offset, size_t(700)});
        memcpy(buffer, answer.body.data() + offset, n);
        offset += n;
        return n;
    }
    void Close() {}
};
struct Network { std::unique_ptr<Http> CreateHttp(int) { return std::make_unique<Http>(); } };
struct Board {
    static Board& GetInstance() { static Board board; return board; }
    Network* GetNetwork() { static Network network; return &network; }
};
''',
}

MAIN = r'''
#include "board.h"
#include "vietnamese_text.h"
#include "zing_music.h"
#include <cstdio>
#include <cstdlib>
#include <future>
#include <iostream>
#include <iterator>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
bool Has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
'''

PARTS = r'''
int main() {
    // The same request signed in the browser, with a signature that Zing accepts.
    CHECK(zing::Signature("/api/v2/search", {{"q", "not signed"}, {"type", "song"}, {"page", "1"},
        {"count", "10"}, {"ctime", "1700000000"}, {"version", "1.22.4"}}) ==
        "643770c618a84f12441880d8a27f2c119edb74fef6cec0aa094bf2266da4fd60"
        "ca8fa993376d31d20edd925350f335cf0415761105dbdc3cbe933101d9c576c2");

    CHECK(LowerLetters("Diễm XƯA, Đ Ũ Ơ ẤỲ-1") == "diễmxưađũơấỳ1" && LowerLetters("夜曲!") == "夜曲");
    CHECK(FoldVietnamese("Diễm XƯA, Đ Ũ Ơ ẤỲ-1") == "diemxuaduoay1" && FoldVietnamese("夜曲").empty());

    const std::string json = R"( {"a":{"title":"inner","x":[1,{"title":"}\"]"}]},"n" : -12 ,"s":"q\\",
        "title":"outer","t":true,"e":{},"z":null})";
    CHECK(zing::JsonMember(json, "title") == "\"outer\"" && zing::JsonMember(json, "n") == "-12 ");
    CHECK(zing::JsonMember(json, "e") == "{}" && zing::JsonMember(json, "z") == "null");
    CHECK(zing::JsonMember(json, "x").empty() && zing::JsonMember("[1]", "x").empty());
    // Cut anywhere, it gives the whole value or nothing.
    for (size_t size = 0; size < json.size(); size++) {
        const std::string cut = json.substr(0, size);  // its own block, for the sanitizer
        const auto title = zing::JsonMember(cut, "title");
        CHECK(title.empty() || title == "\"outer\"");
        zing::ParseSearch("{\"items\":[" + cut);
    }

    std::string zipped((std::istreambuf_iterator<char>(std::cin)), {}), text;
    CHECK(zing::Gunzip(zipped, &text) && text.size() == 60000 && text.starts_with("abc"));
    for (size_t size = 0; size < zipped.size(); size++) {
        CHECK(!zing::Gunzip(std::string(zipped, 0, size), &text));
    }
    for (int flags = 0; flags < 256; flags++) {  // header fields that run past the end
        std::string bad = zipped;
        bad[3] = static_cast<char>(flags);
        bad[10] = bad[11] = '\xFF';
        zing::Gunzip(bad, &text);
    }
}
'''

PICK = r'''
// Answers of 2026-12-25, in Zing's order.
std::vector<ZingSong> List(std::initializer_list<std::array<const char*, 3>> rows) {
    std::vector<ZingSong> songs;
    for (const auto& row : rows) {
        ZingSong song;
        song.id = "id" + std::to_string(songs.size());
        song.title = row[0]; song.artist = row[1]; song.free = *row[2] == '1';
        songs.push_back(song);
    }
    return songs;
}
int main() {
    const auto diem_xua = List({
        {"Diễm Xưa (Em Là Bà Nội Của Anh OST)", "Miu Lê", "1"}, {"Diễm Xưa", "Khánh Ly", "1"},
        {"Diễm Xưa", "Hồng Nhung", "1"}, {"Diễm Xưa", "Đam San", "1"}, {"Điểm Xưa", "Ai Đó", "1"}});
    CHECK(zing::Pick(diem_xua, "diễm xưa", "")->id == "id1");
    CHECK(zing::Pick(diem_xua, "Diem xua", "")->id == "id1");
    CHECK(zing::Pick(diem_xua, "Điểm Xưa", "")->id == "id4");
    CHECK(zing::Pick(diem_xua, "Diễm Xưa", "hong nhung")->id == "id2");
    CHECK(zing::Pick(diem_xua, "Diễm Xưa", "Miu Lê")->id == "id0");  // the only one of theirs
    auto other = zing::Pick(diem_xua, "Diễm Xưa", "Tuấn Ngọc");
    CHECK(!other && Has(other.error(), "has no \"Diễm Xưa\" by Tuấn Ngọc") &&
          Has(other.error(), "by Miu Lê; \"Diễm Xưa\" by Khánh Ly; \"Diễm Xưa\" by Hồng Nhung."));

    const auto see_tinh = List({
        {"See Tình", "Hoàng Thùy Linh", "2"}, {"See Tình (Cukak Remix)", "Hoàng Thùy Linh", "2"},
        {"See Tình (feat. Hitkend House Lab)", "ZAYU, Hitkend House Lab", "1"},
        {"Ai Là Kẻ See Tình", "Nhiều nghệ sĩ", "1"}});
    // The song itself is for VIPs: a remix is offered, never played unasked.
    for (const char* artist : {"", "Hoàng Thùy Linh"}) {
        auto vip = zing::Pick(see_tinh, "See Tình", artist);
        CHECK(!vip && Has(vip.error(), "\"See Tình\" by Hoàng Thùy Linh is only for VIP"));
        CHECK(Has(vip.error(), "ZAYU") && !Has(vip.error(), "Ai Là Kẻ"));
    }
    auto misheard = zing::Pick(see_tinh, "Si tình", "Hoàng Thùy Linh");
    CHECK(!misheard && Has(misheard.error(), "has no \"Si tình\"") &&
          Has(misheard.error(), "closest is \"See Tình\" by Hoàng Thùy Linh, only for VIP"));
    CHECK(zing::Pick(see_tinh, "See Tình (feat. Hitkend House Lab)", "ZAYU")->id == "id2");
    // A free cover of a song for VIPs is another version too; a free copy of it is not.
    const auto mixed = List({{"X", "A", "2"}, {"X", "B", "1"}, {"Y", "A", "2"}, {"Y", "A, C", "1"}});
    CHECK(!zing::Pick(mixed, "X", "") && zing::Pick(mixed, "X", "B")->id == "id1");
    CHECK(zing::Pick(mixed, "Y", "")->id == "id3");

    const auto tuong_lai = List({{"Chúng Ta Của Hiện Tại", "Sơn Tùng M-TP", "1"}});
    auto missing = zing::Pick(tuong_lai, "Chúng Ta Của Tương Lai", "Sơn Tùng M-TP");
    CHECK(!missing && Has(missing.error(), "Zing MP3 has no \"Chúng Ta Của Tương Lai\"") &&
          Has(missing.error(), "Free there: \"Chúng Ta Của Hiện Tại\""));
    CHECK(zing::Pick(tuong_lai, "chung ta cua hien tai", "Sơn Tùng MTP")->id == "id0");

    const auto bac_bling = List({{"Bắc Bling (Bắc Ninh)", "Nhiều nghệ sĩ", "1"},
                                 {"Bắc Bling (Cover)", "Bé Tú Anh", "1"}});
    CHECK(zing::Pick(bac_bling, "Bắc Bling", "Hòa Minzy")->id == "id0");
    // Only if nothing names the artist, and never as a free copy of a song for VIPs.
    CHECK(zing::Pick(List({{"X", "Nhiều nghệ sĩ", "1"}, {"X", "A", "1"}}), "X", "A")->id == "id1");
    for (const char* artist : {"", "A"}) {
        auto various = zing::Pick(List({{"X", "A", "2"}, {"X", "Nhiều nghệ sĩ", "1"}}), "X", artist);
        CHECK(!various && Has(various.error(), "\"X\" by A is only for VIP") &&
              Has(various.error(), "\"X\" by Nhiều nghệ sĩ"));
    }
    CHECK(zing::Pick(List({{"夜曲", "周杰倫", "1"}}), "夜曲", "周杰倫")->id == "id0");
    CHECK(!zing::Pick(List({{"夜曲", "周杰倫", "1"}}), "晴天", ""));
    CHECK(!zing::Pick(List({{"...", "?", "1"}}), "!!!", ""));
    CHECK(Has(zing::Pick({}, "abc", "").error(), "Nothing close"));
}
'''

SEARCH = r'''
std::string Item(const char* id, const char* title, int status, bool lyric = true) {
    return std::string(R"({"album":{"title":"Not this","encodeId":"ALBUM"},"encodeId":")") + id +
           R"(","title":")" + title + R"(","artistsNames":"Kh\u00e1nh Ly","duration":307,)" +
           R"("streamingStatus":)" + std::to_string(status) + (lyric ? R"(,"hasLyric":true})" : "}");
}
std::string Ok(const std::string& data) { return R"({"err":0,"msg":"Success","data":)" + data + "}"; }
ZingResult Find(const char* title) {
    requests.clear();
    std::promise<ZingResult> result;
    CHECK(ZingMusic::GetInstance().Find(title, "", [&](ZingResult r) { result.set_value(r); }));
    return result.get_future().get();
}
std::string cookie = "zmp3_rqid=one; Path=/";
std::string wanted_cookie = "zmp3_rqid=one";
std::string streaming = Ok(R"({"128":"https://cdn/a?x=1","320":"VIP"})");
std::string lyric = Ok(R"({"file":"https:\/\/cdn\/a.lrc","sentences":[]})");
std::string search = Ok("{\"items\":[" + Item("S1", "Diễm \\\"Xưa\\\"", 1) + "," +
                        Item("S2", "VIP", 2) + "," + Item("S3", "Wordless", 1, false) + "]}");
int drops = 0;
Answer Serve(const Request& request) {
    if (drops > 0) { drops--; return {.status = drops % 2 ? 0 : 200, .body = "{", .broken = true}; }
    CHECK(request.headers.at("User-Agent").starts_with("Mozilla") && request.headers.count("Referer"));
    if (request.url == "https://zingmp3.vn/") {
        CHECK(!request.headers.count("Cookie"));
        return {.body = std::string(3000, 'x'), .cookie = cookie};
    }
    CHECK(Has(request.url, "&version=1.22.4&sig=") && Has(request.url, "&apiKey="));
    if (!request.headers.count("Cookie") || request.headers.at("Cookie") != wanted_cookie) {
        return {.body = R"({"err":-201,"msg":"no"})"};
    }
    if (Has(request.url, "/search?")) return {.body = search};
    if (Has(request.url, "/streaming?id=S")) return {.body = streaming};
    if (Has(request.url, "/lyric?id=S")) return {.body = lyric};
    return {.status = 404};
}
int main() {
    serve = Serve;
    auto song = Find("Diễm \"Xưa\"");
    CHECK(song && song->id == "S1" && song->artist == "Khánh Ly" && song->duration_s == 307);
    CHECK(song->url == "http://cdn/a?x=1" && song->lyrics_url == "http://cdn/a.lrc");
    CHECK(requests.size() == 4 && Has(requests[1].url, "q=Di%E1%BB%85m%20%22X%C6%B0a%22&type=song"));
    // The cookie is kept, and renewed once when Zing no longer takes it.
    CHECK(Find("Wordless")->lyrics_url.empty() && requests.size() == 2);
    cookie = "zmp3_rqid=two"; wanted_cookie = "zmp3_rqid=two";
    CHECK(Find("Wordless") && requests.size() == 4);
    wanted_cookie = "zmp3_rqid=never";
    CHECK(Has(Find("Wordless").error(), "error -201") && requests.size() == 3);
    cookie = "other=1";
    CHECK(Has(Find("Wordless").error(), "did not answer"));
    cookie = wanted_cookie = "zmp3_rqid=three";
    // A lost connection is tried once more; a dead one is not for ever.
    CHECK(Find("Wordless"));
    drops = 1;
    CHECK(Find("Wordless") && requests.size() == 3);
    drops = 100;
    CHECK(Has(Find("Wordless").error(), "did not answer") && requests.size() == 2);
    drops = 0;
    // Songs for VIPs: by the list, by the link, by the error.
    CHECK(Has(Find("VIP").error(), "only for VIP") && requests.size() == 1);
    streaming = Ok(R"({"128":"VIP"})");
    CHECK(Has(Find("Wordless").error(), "only for VIP"));
    streaming = R"({"err":-1150,"msg":"VIP"})";
    CHECK(Has(Find("Wordless").error(), "only for VIP"));
    streaming = Ok(R"({"128":"https://cdn/b"})");
    // The lyrics do not decide whether the song plays.
    lyric = R"({"err":-1,"msg":"no"})";
    CHECK(Find("Diễm \"Xưa\"")->lyrics_url.empty());
    search = Ok(R"({"correctKeyword":null})");
    CHECK(Has(Find("Wordless").error(), "Nothing close"));
    search = "<html>";
    CHECK(Has(Find("Wordless").error(), "did not answer"));
    search = R"({"err":-104})";
    CHECK(Has(Find("Wordless").error(), "error -104"));

    // One search at a time.
    std::promise<void> go, done;
    auto gone = go.get_future().share();
    serve = [&](const Request&) -> Answer { gone.wait(); return {.status = 500}; };
    CHECK(ZingMusic::GetInstance().Find("a", "", [&](ZingResult r) { CHECK(!r); done.set_value(); }));
    CHECK(!ZingMusic::GetInstance().Find("b", "", [](ZingResult) { abort(); }));
    go.set_value();
    done.get_future().wait();
    std::_Exit(0);
}
'''


@unittest.skipUnless(shutil.which("c++") and shutil.which("cc"), "requires a host C/C++ compiler")
@unittest.skipUnless((CJSON / "cJSON.c").is_file(), "requires the cJSON component: build once first")
class ZingMusicTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.flags = shlex.split(os.environ.get("MCP_CJSON_CFLAGS", ""))
        cls.libs = [flag for flag in shlex.split(os.environ.get("MCP_CJSON_LIBS", "-lmbedcrypto"))
                    if flag != "-lcjson"] + ["-lz"]
        probe = subprocess.run(["c++", "-x", "c++", "-", *cls.flags, *cls.libs, "-o", "/dev/null"],
                               input="#include <psa/crypto.h>\n#include <zlib.h>\n"
                                     "int main() { return psa_crypto_init(); }",
                               capture_output=True, text=True)
        if probe.returncode:
            raise unittest.SkipTest("requires mbedTLS 3 and zlib development headers")

    def run_cpp(self, main, stdin=b""):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory)
            for name, text in HEADERS.items():
                (path / name).parent.mkdir(exist_ok=True)
                (path / name).write_text(text)
            names = ("zing_music.h", "zing_music.cc", "vietnamese_text.h", "vietnamese_text.cc",
                     "url_encode.h")
            for name in names:
                shutil.copy(SHARED / name, path)
            (path / "test.cc").write_text(MAIN + main)
            sanitize = "-fsanitize=address,undefined"
            for command in (["cc", sanitize, "-c", str(CJSON / "cJSON.c"), "-o", str(path / "cjson.o")],
                            ["c++", "-std=c++23", "-Wall", sanitize, f"-I{path}", f"-I{CJSON}",
                             *self.flags, *(str(path / name) for name in names if name.endswith(".cc")),
                             str(path / "test.cc"), str(path / "cjson.o"), *self.libs,
                             "-o", str(path / "test")]):
                build = subprocess.run(command, capture_output=True, text=True)
                self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(path / "test")], input=stdin, capture_output=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr.decode())

    def test_signs_and_reads_answers(self):
        self.run_cpp(PARTS, gzip.compress(b"abc" * 20000))

    def test_picks_the_song_that_was_asked_for(self):
        self.run_cpp(PICK)

    def test_searches(self):
        self.run_cpp(SEARCH)


if __name__ == "__main__":
    unittest.main()
