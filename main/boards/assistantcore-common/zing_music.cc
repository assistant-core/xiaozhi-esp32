// The signing, the cookie and the endpoints are from vietanhdev/bap (MIT),
// firmware/src/assistant/assistant_zing.cc, checked against the live site on
// 2026-12-25.
#include "zing_music.h"

#include "board.h"
#include "url_encode.h"
#include "vietnamese_text.h"

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <miniz.h>
#include <psa/crypto.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>

#define TAG "Zing"

namespace {

// Public constants of the web page. If Zing answers -104 (bad signature), look
// for the new ones in the page's main.min.js.
constexpr const char* kHost = "https://zingmp3.vn";
constexpr const char* kVersion = "1.22.4";
constexpr const char* kApiKey = "X5BM3w8N7MKozC0B85o4KMlzLZKhV00y";
constexpr std::string_view kSecret = "acOrvUS15XRW2o9JksiK1KgQ6Vbds8ZW";
constexpr const char* kUserAgent =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 "
    "Safari/537.36";

constexpr int kErrorNoCookie = -201;
constexpr int kErrorVip = -1150;
constexpr int kErrorNetwork = 1;  // ours

constexpr std::string_view kCookieName = "zmp3_rqid=";
constexpr int64_t kCookieUs = 30LL * 60 * 1000000;

// The server waits 30 s for the tool. Connecting has no timeout that we can
// set, so leave room: it takes 3 to 10 s in a conversation.
constexpr int64_t kDeadlineUs = 20LL * 1000000;
constexpr int64_t kLyricsNeedUs = 3LL * 1000000;
constexpr int kStepTimeoutMs = 5000;
constexpr size_t kMaxBodyBytes = 64 * 1024;
constexpr size_t kMaxTextBytes = 256 * 1024;
constexpr uint32_t kTaskStack = 8 * 1024;
// Below the Opus task (2): at 3, a handshake cost the conversation 3 s of the
// microphone.
constexpr UBaseType_t kTaskPriority = 1;
constexpr const char* kSearchCount = "20";
constexpr size_t kMaxOffers = 3;

struct JsonDeleter {
    void operator()(cJSON* json) const { cJSON_Delete(json); }
};
struct CapsDeleter {
    void operator()(void* data) const { heap_caps_free(data); }
};

size_t SkipSpaces(std::string_view text, size_t at) {
    while (at < text.size() && strchr(" \t\r\n", text[at]) != nullptr) {
        at++;
    }
    return at;
}

// The place after the string that starts at at, or npos if it does not end.
size_t SkipString(std::string_view text, size_t at) {
    for (at++; at < text.size(); at++) {
        if (text[at] == '\\') {
            at++;
        } else if (text[at] == '"') {
            return at + 1;
        }
    }
    return std::string_view::npos;
}

// The place after the value that starts at at, or npos if it does not end.
size_t SkipValue(std::string_view text, size_t at) {
    int depth = 0;
    while (at < text.size()) {
        const char c = text[at];
        if (c == '"') {
            at = SkipString(text, at);
            if (at == std::string_view::npos || depth == 0) {
                return at;
            }
            continue;
        }
        if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            if (depth == 0) {
                return at;  // the end of what a number or a word is in
            }
            if (--depth == 0) {
                return at + 1;
            }
        } else if (c == ',' && depth == 0) {
            return at;
        }
        at++;
    }
    return std::string_view::npos;
}

std::string JsonText(std::string_view value) {
    std::unique_ptr<cJSON, JsonDeleter> json(cJSON_ParseWithLength(value.data(), value.size()));
    return cJSON_IsString(json.get()) ? json->valuestring : "";
}

int JsonInt(std::string_view value, int fallback) {
    std::unique_ptr<cJSON, JsonDeleter> json(cJSON_ParseWithLength(value.data(), value.size()));
    return cJSON_IsNumber(json.get()) ? json->valueint : fallback;
}

// "See Tình (Cukak Remix)" without what is in brackets.
std::string_view WithoutBrackets(std::string_view title) {
    const size_t bracket = title.find_first_of("([");
    return bracket == std::string_view::npos || bracket == 0 ? title : title.substr(0, bracket);
}

bool SameFolded(std::string_view a, std::string_view b) {
    const std::string folded = FoldVietnamese(a);
    return !folded.empty() && folded == FoldVietnamese(b);
}

// 3: the same title, 2: but for accents, 1: but for what is in brackets.
int TitleMatch(std::string_view title, std::string_view wanted) {
    const std::string letters = LowerLetters(wanted);
    if (!letters.empty() && LowerLetters(title) == letters) {
        return 3;
    }
    if (SameFolded(title, wanted)) {
        return 2;
    }
    return SameFolded(WithoutBrackets(title), WithoutBrackets(wanted)) ? 1 : 0;
}

// Either may name more people than the other: "Hoàng Dũng, GDucky".
bool ArtistMatches(std::string_view artists, std::string_view wanted) {
    const std::string all = LowerLetters(artists);
    const std::string letters = LowerLetters(wanted);
    if (letters.empty() || all.find(letters) != std::string::npos) {
        return true;
    }
    const std::string folded = FoldVietnamese(wanted);
    if (folded.empty()) {
        return false;
    }
    if (FoldVietnamese(artists).find(folded) != std::string::npos) {
        return true;
    }
    while (!artists.empty()) {
        const size_t comma = artists.find(',');
        const std::string one = FoldVietnamese(artists.substr(0, comma));
        if (one.size() >= 3 && folded.find(one) != std::string::npos) {
            return true;
        }
        artists = comma == std::string_view::npos ? "" : artists.substr(comma + 1);
    }
    return false;
}

// A TLS handshake keeps the CPU busy for 2.5 s, and the song's link leads to a
// second host. Zing's file servers answer without TLS too.
std::string WithoutTls(std::string url) {
    if (url.starts_with("https://")) {
        url.erase(4, 1);
    }
    return url;
}

std::string Quoted(const std::string& title, const std::string& artist) {
    return "\"" + title + "\"" + (artist.empty() ? "" : " by " + artist);
}

std::string VipMessage(const ZingSong& song) {
    return "Not played: " + Quoted(song.title, song.artist) +
           " is only for VIP accounts on Zing MP3.";
}

// One search: its connection, kept for all of its requests, and its deadline.
class Client {
public:
    Client() : http_(Board::GetInstance().GetNetwork()->CreateHttp(0)) {
        http_->SetKeepAlive(true);
    }
    ~Client() { http_->Close(); }

    int64_t TimeLeftUs() const { return deadline_us_ - esp_timer_get_time(); }

    // The answer's data as raw JSON. Else the error: Zing's, or kErrorNetwork.
    std::expected<std::string, int> Call(const char* path, const zing::Params& params) {
        for (bool renewed = false;; renewed = true) {
            if (!HaveCookie() && !FetchCookie()) {
                return std::unexpected(kErrorNetwork);
            }
            std::string body;
            if (!Get(Url(path, params), &body)) {
                return std::unexpected(kErrorNetwork);
            }
            const int error = JsonInt(zing::JsonMember(body, "err"), kErrorNetwork);
            if (error == 0) {
                return std::string(zing::JsonMember(body, "data"));
            }
            ESP_LOGW(TAG, "%s: error %d", path, error);
            if (error != kErrorNoCookie || renewed) {
                return std::unexpected(error);
            }
            Cookie().clear();
        }
    }

private:
    std::unique_ptr<Http> http_;
    const int64_t deadline_us_ = esp_timer_get_time() + kDeadlineUs;

    // Kept between searches, by the one task that searches.
    static std::string& Cookie() {
        static std::string cookie;
        return cookie;
    }
    static int64_t& CookieTime() {
        static int64_t time_us = 0;
        return time_us;
    }
    static bool HaveCookie() {
        return !Cookie().empty() && esp_timer_get_time() - CookieTime() < kCookieUs;
    }

    static std::string Url(const char* path, zing::Params params) {
        params.emplace_back("ctime", std::to_string(static_cast<long long>(time(nullptr))));
        params.emplace_back("version", kVersion);
        std::string url = std::string(kHost) + path + "?";
        for (const auto& [name, value] : params) {
            url += name + "=" + UrlEncode(value) + "&";
        }
        return url + "sig=" + zing::Signature(path, params) + "&apiKey=" + kApiKey;
    }

    // The page gives every visitor the cookie that the API then asks for.
    bool FetchCookie() {
        Cookie().clear();
        std::string page;
        if (!Get(std::string(kHost) + "/", &page)) {
            return false;
        }
        const std::string header = http_->GetResponseHeader("Set-Cookie");
        if (!header.starts_with(kCookieName)) {
            ESP_LOGW(TAG, "No cookie from the page");
            return false;
        }
        Cookie() = header.substr(0, header.find(';'));
        CookieTime() = esp_timer_get_time();
        return true;
    }

    // Once more if the connection failed: the server may have closed a kept one.
    bool Get(const std::string& url, std::string* body) {
        for (int tries = 0; tries < 2 && TimeLeftUs() > 0; tries++) {
            if (GetOnce(url, body)) {
                return true;
            }
            http_->Close();
        }
        return false;
    }

    bool GetOnce(const std::string& url, std::string* body) {
        http_->SetTimeout(
            std::min<int>(kStepTimeoutMs, std::max<int64_t>(1, TimeLeftUs() / 1000)));
        // Open() drops the headers once sent.
        http_->SetHeader("User-Agent", kUserAgent);
        http_->SetHeader("Accept", "*/*");
        http_->SetHeader("Accept-Encoding", "gzip");  // it sends nothing else
        http_->SetHeader("Referer", std::string(kHost) + "/");
        if (!Cookie().empty()) {
            http_->SetHeader("Cookie", Cookie());
        }
        if (auto opened = http_->Open("GET", url); !opened) {
            ESP_LOGW(TAG, "Open failed: %s", opened.error().ToString().c_str());
            return false;
        }
        const auto status = http_->GetStatusCode();
        if (!status || *status != 200) {
            ESP_LOGW(TAG, "HTTP %d", status ? *status : 0);
            return false;
        }
        // To the end, or the connection could not be used again.
        std::string data;
        std::string chunk(2048, '\0');
        while (true) {
            const auto n = http_->Read(chunk.data(), chunk.size());
            if (!n || *n < 0 || data.size() + *n > kMaxBodyBytes || TimeLeftUs() <= 0) {
                ESP_LOGW(TAG, "Answer broken off after %u bytes",
                         static_cast<unsigned>(data.size()));
                return false;
            }
            if (*n == 0) {
                break;
            }
            data.append(chunk, 0, *n);
        }
        if (!data.starts_with("\x1F\x8B")) {
            *body = std::move(data);
            return true;
        }
        return zing::Gunzip(data, body);
    }
};

ZingResult Search(const std::string& title, const std::string& artist) {
    Client client;
    auto failed = [](int error) -> ZingResult {
        if (error == kErrorNetwork) {
            return std::unexpected("Not played: Zing MP3 did not answer. Try again later.");
        }
        return std::unexpected("Not played: Zing MP3 refused the request (error " +
                               std::to_string(error) + ").");
    };

    const std::string query = artist.empty() ? title : title + " " + artist;
    auto found = client.Call("/api/v2/search", {{"q", query},
                                                {"type", "song"},
                                                {"page", "1"},
                                                {"count", kSearchCount}});
    if (!found) {
        return failed(found.error());
    }
    auto song = zing::Pick(zing::ParseSearch(*found), title, artist);
    if (!song) {
        return song;
    }

    auto links = client.Call("/api/v2/song/get/streaming", {{"id", song->id}});
    if (!links && links.error() != kErrorVip) {
        return failed(links.error());
    }
    song->url = links ? WithoutTls(JsonText(zing::JsonMember(*links, "128"))) : "";
    if (!song->url.starts_with("http")) {  // or "VIP"
        return std::unexpected(VipMessage(*song));
    }

    if (client.TimeLeftUs() <= 0) {  // the server may have given up on the tool
        return failed(kErrorNetwork);
    }

    // The song plays without its lyrics too.
    if (song->has_lyrics && client.TimeLeftUs() > kLyricsNeedUs) {
        if (auto lyrics = client.Call("/api/v2/lyric/get/lyric", {{"id", song->id}})) {
            song->lyrics_url = WithoutTls(JsonText(zing::JsonMember(*lyrics, "file")));
        }
    }
    return song;
}

}  // namespace

namespace zing {

std::string Signature(std::string_view path, const Params& params) {
    static constexpr std::array<std::string_view, 6> kSigned = {"count", "ctime", "id",
                                                                "page",  "type",  "version"};
    std::string text;
    for (std::string_view name : kSigned) {
        for (const auto& [key, value] : params) {
            if (key == name && !value.empty()) {
                text += key + "=" + UrlEncode(value);
            }
        }
    }
    auto hex = [](const uint8_t* data, size_t size) {
        static constexpr char kHex[] = "0123456789abcdef";
        std::string out;
        for (size_t i = 0; i < size; i++) {
            out += kHex[data[i] >> 4];
            out += kHex[data[i] & 0x0F];
        }
        return out;
    };

    uint8_t digest[64];
    size_t size = 0;
    psa_status_t status = psa_crypto_init();
    if (status == PSA_SUCCESS) {
        status = psa_hash_compute(PSA_ALG_SHA_256, reinterpret_cast<const uint8_t*>(text.data()),
                                  text.size(), digest, sizeof(digest), &size);
    }
    const std::string message = std::string(path) + hex(digest, size);

    psa_key_id_t key = 0;
    if (status == PSA_SUCCESS) {
        psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
        psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_SIGN_MESSAGE);
        psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(PSA_ALG_SHA_512));
        status = psa_import_key(&attributes, reinterpret_cast<const uint8_t*>(kSecret.data()),
                                kSecret.size(), &key);
        psa_reset_key_attributes(&attributes);
    }
    if (status == PSA_SUCCESS) {
        status = psa_mac_compute(key, PSA_ALG_HMAC(PSA_ALG_SHA_512),
                                 reinterpret_cast<const uint8_t*>(message.data()), message.size(),
                                 digest, sizeof(digest), &size);
        psa_destroy_key(key);
    }
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "Signing failed: %d", static_cast<int>(status));
        return "";
    }
    return hex(digest, size);
}

bool Gunzip(std::string_view data, std::string* out) {
    const auto byte = [&](size_t at) { return static_cast<uint8_t>(data[at]); };
    constexpr size_t kHeader = 10, kTrailer = 8;
    if (data.size() < kHeader + kTrailer || byte(0) != 0x1F || byte(1) != 0x8B || byte(2) != 8) {
        return false;
    }
    const uint8_t flags = byte(3);
    size_t at = kHeader;
    if (flags & 0x04) {  // extra field
        at += 2 + byte(at) + (byte(at + 1) << 8);
    }
    for (uint8_t text_flag : {0x08, 0x10}) {  // file name, comment
        if (flags & text_flag) {
            const size_t end = data.find('\0', at);
            if (end == std::string_view::npos) {
                return false;
            }
            at = end + 1;
        }
    }
    if (flags & 0x02) {  // header checksum
        at += 2;
    }
    if (at + kTrailer > data.size()) {
        return false;
    }
    const size_t end = data.size() - 4;
    const size_t size = byte(end) | byte(end + 1) << 8 | byte(end + 2) << 16 |
                        static_cast<size_t>(byte(end + 3)) << 24;
    if (size == 0 || size > kMaxTextBytes) {
        return false;
    }

    std::unique_ptr<tinfl_decompressor, CapsDeleter> inflator(static_cast<tinfl_decompressor*>(
        heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM)));  // 11 KB
    if (inflator == nullptr) {
        return false;
    }
    tinfl_init(inflator.get());
    out->assign(size, '\0');
    auto* target = reinterpret_cast<mz_uint8*>(out->data());
    size_t in_size = data.size() - kTrailer - at;
    size_t out_size = size;
    const tinfl_status status =
        tinfl_decompress(inflator.get(), reinterpret_cast<const mz_uint8*>(data.data()) + at,
                         &in_size, target, target, &out_size,
                         TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    return status == TINFL_STATUS_DONE && out_size == size;
}

// Parsed whole, an answer of 25 KB would be a thousand small cJSON nodes, all in
// the scarce internal RAM: so only the members we need are looked up in the text.
std::string_view JsonMember(std::string_view object, std::string_view name) {
    size_t at = SkipSpaces(object, 0);
    if (at >= object.size() || object[at] != '{') {
        return {};
    }
    at++;
    while (true) {
        at = SkipSpaces(object, at);
        if (at >= object.size() || object[at] != '"') {
            return {};
        }
        const size_t key_end = SkipString(object, at);
        if (key_end == std::string_view::npos) {
            return {};
        }
        const std::string_view key = object.substr(at + 1, key_end - at - 2);
        at = SkipSpaces(object, key_end);
        if (at >= object.size() || object[at] != ':') {
            return {};
        }
        at = SkipSpaces(object, at + 1);
        const size_t end = SkipValue(object, at);
        if (end == std::string_view::npos) {
            return {};
        }
        if (key == name) {
            return object.substr(at, end - at);
        }
        at = SkipSpaces(object, end);
        if (at >= object.size() || object[at] != ',') {
            return {};
        }
        at++;
    }
}

std::vector<ZingSong> ParseSearch(std::string_view data) {
    std::vector<ZingSong> songs;
    const std::string_view items = JsonMember(data, "items");  // none without a result
    size_t at = 1;
    while (at < items.size()) {
        at = SkipSpaces(items, at);
        const size_t end = SkipValue(items, at);
        if (end == std::string_view::npos || end == at) {
            break;
        }
        const std::string_view item = items.substr(at, end - at);
        ZingSong song;
        song.id = JsonText(JsonMember(item, "encodeId"));
        song.title = JsonText(JsonMember(item, "title"));
        song.artist = JsonText(JsonMember(item, "artistsNames"));
        song.duration_s = std::max(0, JsonInt(JsonMember(item, "duration"), 0));
        song.free = JsonInt(JsonMember(item, "streamingStatus"), 0) == 1;
        song.has_lyrics = JsonMember(item, "hasLyric") == "true";
        if (!song.id.empty() && !song.title.empty()) {
            songs.push_back(std::move(song));
        }
        at = SkipSpaces(items, end);
        if (at >= items.size() || items[at] != ',') {
            break;
        }
        at++;
    }
    return songs;
}

ZingResult Pick(const std::vector<ZingSong>& songs, const std::string& title,
                const std::string& artist) {
    // The first of the closest titles is the one that Zing ranks highest.
    int best = 0;
    const ZingSong* first = nullptr;
    auto find = [&](auto artist_matches) {
        for (const auto& song : songs) {
            const int match = TitleMatch(song.title, title);
            if (match > best && artist_matches(song.artist)) {
                best = match;
                first = &song;
            }
        }
    };
    find([&](const std::string& artists) { return ArtistMatches(artists, artist); });
    if (first == nullptr) {
        // Zing does not say who "Nhiều nghệ sĩ" (various artists) are.
        find([](const std::string& artists) {
            return FoldVietnamese(artists) == "nhieunghesi";
        });
        if (first != nullptr && first->free) {
            return *first;
        }
    }
    if (first != nullptr) {
        // The same song may be there twice, once of them free.
        for (const auto& song : songs) {
            if (song.free && TitleMatch(song.title, title) == best &&
                ArtistMatches(song.artist, artist) && ArtistMatches(song.artist, first->artist)) {
                return song;
            }
        }
    }

    std::string offers;
    size_t count = 0;
    std::vector<std::string> offered;
    auto offer = [&](bool same_title) {
        for (const auto& song : songs) {
            if (count == kMaxOffers) {
                return;
            }
            if (!song.free || (TitleMatch(song.title, title) > 0) != same_title) {
                continue;
            }
            std::string text = Quoted(song.title, song.artist);
            if (std::find(offered.begin(), offered.end(), text) != offered.end()) {
                continue;
            }
            offers += (count++ == 0 ? "" : "; ") + text;
            offered.push_back(std::move(text));
        }
    };
    offer(true);
    if (first == nullptr) {
        offer(false);
    }
    std::string message = first != nullptr
                              ? VipMessage(*first)
                              : "Not played: Zing MP3 has no " + Quoted(title, artist) + ".";
    if (first == nullptr && !songs.empty() && !songs[0].free) {
        // The title was often only misheard: "Si tình" for "See Tình".
        message += " The closest is " + Quoted(songs[0].title, songs[0].artist) +
                   ", only for VIP accounts.";
    }
    if (offers.empty()) {
        message += first != nullptr ? " It has no free version." : " Nothing close to it either.";
    } else {
        message += " Free there: " + offers + ". Offer these and wait for the user's choice.";
    }
    return std::unexpected(message);
}

}  // namespace zing

ZingMusic& ZingMusic::GetInstance() {
    static ZingMusic instance;
    return instance;
}

bool ZingMusic::Find(std::string title, std::string artist, Done done) {
    if (busy_.load()) {
        return false;
    }
    // Kept for the next search. Its stack is in PSRAM: it does not touch flash.
    if (task_ == nullptr &&
        xTaskCreatePinnedToCoreWithCaps(TaskEntry, "zing", kTaskStack, this, kTaskPriority, &task_,
                                        0, MALLOC_CAP_SPIRAM) != pdTRUE) {
        task_ = nullptr;
        return false;
    }
    title_ = std::move(title);
    artist_ = std::move(artist);
    done_ = std::move(done);
    busy_.store(true);
    xTaskNotifyGive(task_);
    return true;
}

void ZingMusic::TaskEntry(void* arg) {
    auto& self = *static_cast<ZingMusic*>(arg);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const int64_t started_us = esp_timer_get_time();
        auto result = Search(self.title_, self.artist_);
        ESP_LOGI(TAG, "%s / %s: %s, %d ms, internal RAM free %u, lowest %u", self.title_.c_str(),
                 self.artist_.c_str(), result ? result->id.c_str() : result.error().c_str(),
                 static_cast<int>((esp_timer_get_time() - started_us) / 1000),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
        Done done = std::move(self.done_);
        self.done_ = nullptr;
        self.busy_.store(false);
        done(std::move(result));
    }
}
