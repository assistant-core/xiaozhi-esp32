#ifndef PODCAST_FEED_H
#define PODCAST_FEED_H

#include <cstdint>
#include <cstdlib>
#include <string>

// One episode of a podcast's RSS feed.
struct PodcastEpisode {
    std::string title;
    std::string url;     // the audio file
    int duration_s = 0;  // 0 if the feed does not say
};

// The text of an XML element or attribute: CDATA unwrapped, entities decoded.
inline std::string XmlText(std::string text) {
    constexpr char kSpace[] = " \t\r\n";
    auto trim = [&text, &kSpace]() {
        size_t first = text.find_first_not_of(kSpace);
        size_t last = text.find_last_not_of(kSpace);
        text = first == std::string::npos ? "" : text.substr(first, last - first + 1);
    };
    trim();
    if (text.starts_with("<![CDATA[") && text.ends_with("]]>")) {
        text = text.substr(9, text.size() - 12);
        trim();
    }
    std::string out;
    for (size_t i = 0; i < text.size(); i++) {
        size_t end = text[i] == '&' ? text.find(';', i) : std::string::npos;
        if (end == std::string::npos || end - i > 9) {
            out += text[i];
            continue;
        }
        const std::string name = text.substr(i + 1, end - i - 1);
        uint32_t code = 0;
        if (name == "amp") {
            code = '&';
        } else if (name == "lt") {
            code = '<';
        } else if (name == "gt") {
            code = '>';
        } else if (name == "quot") {
            code = '"';
        } else if (name == "apos") {
            code = '\'';
        } else if (name.size() > 1 && name[0] == '#') {
            const bool hex = name[1] == 'x' || name[1] == 'X';
            code = strtoul(name.c_str() + (hex ? 2 : 1), nullptr, hex ? 16 : 10);
        }
        if (code == 0 || code > 0x10FFFF) {
            out += text[i];  // not an entity we know: leave it as it is
            continue;
        }
        if (code < 0x80) {
            out += static_cast<char>(code);
        } else if (code < 0x800) {
            out += static_cast<char>(0xC0 | code >> 6);
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            out += static_cast<char>(0xE0 | code >> 12);
            out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | code >> 18);
            out += static_cast<char>(0x80 | (code >> 12 & 0x3F));
            out += static_cast<char>(0x80 | (code >> 6 & 0x3F));
            out += static_cast<char>(0x80 | (code & 0x3F));
        }
        i = end;
    }
    return out;
}

// "1:02:03", "02:03" or "123" seconds; 0 for anything else.
inline int ParsePodcastDuration(const std::string& text) {
    int total = 0;
    int part = 0;
    for (char c : text) {
        if (c >= '0' && c <= '9' && part < 100000) {
            part = part * 10 + (c - '0');
        } else if (c == ':' && total < 10000) {
            total = (total + part) * 60;
            part = 0;
        } else {
            return 0;
        }
    }
    return total + part;
}

// Takes the first whole <item> out of the feed text read so far, with all that
// stands before it. False when no whole item is there yet. An item without
// audio leaves the episode's url empty.
inline bool TakePodcastItem(std::string* text, PodcastEpisode* episode) {
    constexpr char kEnd[] = "</item>";
    const size_t end = text->find(kEnd);
    if (end == std::string::npos) {
        return false;
    }
    // "<item" and not "<itunes:...": the first one that a tag name ends.
    size_t start = text->find("<item");
    while (start < end && (*text)[start + 5] != '>' && (*text)[start + 5] != ' ') {
        start = text->find("<item", start + 5);
    }
    const std::string item = start < end ? text->substr(start, end - start) : "";
    text->erase(0, end + sizeof(kEnd) - 1);
    *episode = PodcastEpisode();

    const size_t title = item.find("<title>");
    const size_t title_end = item.find("</title>");
    if (title != std::string::npos && title_end != std::string::npos && title_end > title) {
        episode->title = XmlText(item.substr(title + 7, title_end - title - 7));
    }
    const size_t length = item.find("<itunes:duration>");
    const size_t length_end = item.find("</itunes:duration>");
    if (length != std::string::npos && length_end != std::string::npos && length_end > length) {
        episode->duration_s =
            ParsePodcastDuration(XmlText(item.substr(length + 17, length_end - length - 17)));
    }
    const size_t tag = item.find("<enclosure ");
    if (tag == std::string::npos) {
        return true;
    }
    const std::string enclosure = item.substr(tag, item.find('>', tag) - tag);
    auto attribute = [&enclosure](const std::string& name) -> std::string {
        const size_t at = enclosure.find(" " + name + "=");
        const size_t quote = at + name.size() + 2;
        if (at == std::string::npos || quote >= enclosure.size()) {
            return "";
        }
        const size_t close = enclosure.find(enclosure[quote], quote + 1);
        return close == std::string::npos
                   ? ""
                   : XmlText(enclosure.substr(quote + 1, close - quote - 1));
    };
    if (!attribute("type").starts_with("video")) {
        episode->url = attribute("url");
    }
    return true;
}

#endif  // PODCAST_FEED_H
