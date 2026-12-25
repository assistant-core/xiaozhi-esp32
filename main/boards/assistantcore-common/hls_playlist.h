#ifndef HLS_PLAYLIST_H
#define HLS_PLAYLIST_H

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

// One HLS playlist (.m3u8): a master, which only names another playlist, or a
// media playlist with the segments to play. URIs are as written, often
// relative to the playlist.
struct HlsPlaylist {
    std::string variant;  // master only: the first variant, the one to start with
    uint64_t sequence = 0;       // number of the first segment
    uint32_t target_ms = 0;      // the longest segment
    std::vector<std::string> segments;
    bool ended = false;          // the whole programme: nothing will be added
};

// The segment's name without its query, which changes with every session.
inline std::string HlsSegmentName(const std::string& uri) {
    return uri.substr(0, uri.find('?'));
}

// A Location header or a playlist entry may be relative to the URL it came from.
inline std::string ResolveUrl(std::string base, const std::string& link) {
    if (link.compare(0, 7, "http://") == 0 || link.compare(0, 8, "https://") == 0) {
        return link;
    }
    base.resize(std::min(base.size(), base.find('?')));  // a query may hold slashes
    auto scheme_end = base.find("://");
    if (scheme_end == std::string::npos) {
        return link;
    }
    if (link.compare(0, 2, "//") == 0) {
        return base.substr(0, scheme_end + 1) + link;  // same scheme, another host
    }
    auto host_end = base.find('/', scheme_end + 3);
    std::string origin = host_end == std::string::npos ? base : base.substr(0, host_end);
    if (!link.empty() && link[0] == '/') {
        return origin + link;
    }
    auto last_slash = base.rfind('/');
    if (last_slash == std::string::npos || last_slash < scheme_end + 3) {
        return origin + "/" + link;
    }
    return base.substr(0, last_slash + 1) + link;
}

// False for anything MediaPlayer cannot play: not a playlist, encrypted
// segments, or segments that are ranges of one file or need an init section
// (fMP4).
inline bool ParseHlsPlaylist(const std::string& text, HlsPlaylist* out) {
    *out = HlsPlaylist();
    size_t start = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;  // UTF-8 BOM
    if (text.compare(start, 7, "#EXTM3U") != 0) {
        return false;
    }
    bool variant_next = false;
    while (start < text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        start = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        // The value of a tag, or null if the line is another one.
        auto value = [&line](const char* tag) -> const char* {
            const std::string prefix = tag;
            return line.compare(0, prefix.size(), prefix) == 0 ? line.c_str() + prefix.size()
                                                               : nullptr;
        };
        if (line.empty()) {
            continue;
        }
        if (line[0] != '#') {
            if (!variant_next) {
                out->segments.push_back(std::move(line));
            } else if (out->variant.empty()) {
                out->variant = std::move(line);
            }
            variant_next = false;
        } else if (value("#EXT-X-STREAM-INF:") != nullptr) {
            variant_next = true;
        } else if (auto sequence = value("#EXT-X-MEDIA-SEQUENCE:")) {
            out->sequence = strtoull(sequence, nullptr, 10);
        } else if (auto target = value("#EXT-X-TARGETDURATION:")) {
            out->target_ms = strtoul(target, nullptr, 10) * 1000;
        } else if (value("#EXT-X-ENDLIST") != nullptr) {
            out->ended = true;
        } else if (auto key = value("#EXT-X-KEY:")) {
            if (std::string(key).find("METHOD=NONE") == std::string::npos) {
                return false;
            }
        } else if (value("#EXT-X-MAP:") != nullptr || value("#EXT-X-BYTERANGE:") != nullptr) {
            return false;
        }
    }
    // A plain M3U, a list of links, has no target duration.
    return !out->variant.empty() || out->target_ms > 0;
}

#endif  // HLS_PLAYLIST_H
