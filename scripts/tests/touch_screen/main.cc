// Draws the Touch's real QR and player screens with the real LVGL and compares what is on
// the screen. argv: the text font from the assets, a folder for the pictures.
#include "alarm_service.h"
#include "application.h"
#include "idle_clock_display.h"
#include "media_player.h"
#include "qr_link.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <functional>
#include <vector>

#define CHECK(x)                                              \
    do {                                                      \
        if (!(x)) {                                           \
            fprintf(stderr, "line %d: %s\n", __LINE__, #x);   \
            exit(1);                                          \
        }                                                     \
    } while (0)

static int64_t now_us = 1000000;
static time_t wall_clock = 0;
extern "C" int64_t esp_timer_get_time() { return now_us; }
extern "C" time_t time(time_t* out) {
    if (out != nullptr) {
        *out = wall_clock;
    }
    return wall_clock;
}
extern "C" const lv_font_t font_material_symbols_20_4;

namespace {

constexpr int kWidth = 296;
constexpr int kHeight = 240;
constexpr int64_t kSecond = 1000000;
using Picture = std::vector<uint16_t>;

Picture frame(kWidth * kHeight);
int flushes = 0;
std::string out_dir;

// The font file as cbin_font reads it on the device.
struct FileFont {
    std::vector<uint8_t> data;
    lv_font_t font{};
    lv_font_fmt_txt_dsc_t dsc{};
    std::vector<lv_font_fmt_txt_cmap_t> cmaps;

    template <class T>
    T Read(size_t at) const {
        T value;
        memcpy(&value, &data[at], sizeof(value));
        return value;
    }

    explicit FileFont(const char* path) {
        std::ifstream file(path, std::ios::binary);
        data.assign(std::istreambuf_iterator<char>(file), {});
        CHECK(data.size() > 64);
        font.get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt;
        font.get_glyph_bitmap = lv_font_get_bitmap_fmt_txt;
        font.line_height = Read<int32_t>(12);
        font.base_line = Read<int32_t>(16);
        font.dsc = &dsc;
        const size_t base = Read<uint32_t>(24);
        dsc.glyph_bitmap = &data[base + Read<uint32_t>(base)];
        dsc.glyph_dsc = reinterpret_cast<const lv_font_fmt_txt_glyph_dsc_t*>(
            &data[base + Read<uint32_t>(base + 4)]);
        const size_t maps = base + Read<uint32_t>(base + 8);
        const auto bits = Read<uint16_t>(base + 18);
        dsc.cmap_num = bits & 0x1ff;
        dsc.bpp = bits >> 9 & 0xf;
        dsc.bitmap_format = bits >> 14;
        dsc.stride = data[base + 20];
        cmaps.resize(dsc.cmap_num);
        dsc.cmaps = cmaps.data();
        for (int i = 0; i < dsc.cmap_num; i++) {
            const size_t at = maps + i * 20;
            auto& map = cmaps[i];
            map.range_start = Read<uint32_t>(at);
            map.range_length = Read<uint16_t>(at + 4);
            map.glyph_id_start = Read<uint16_t>(at + 6);
            if (const auto offset = Read<uint32_t>(at + 8)) {
                map.unicode_list = reinterpret_cast<const uint16_t*>(&data[maps + offset]);
            }
            if (const auto offset = Read<uint32_t>(at + 12)) {
                map.glyph_id_ofs_list = &data[maps + offset];
            }
            map.list_length = Read<uint16_t>(at + 16);
            map.type = static_cast<lv_font_fmt_txt_cmap_type_t>(data[at + 18]);
        }
    }
};

void CheckLabelsOnScreen(lv_obj_t* object) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    if (lv_obj_check_type(object, &lv_label_class) && lv_label_get_text(object)[0] != '\0') {
        lv_area_t area;
        lv_obj_get_coords(object, &area);
        if (!(area.x1 >= 4 && area.x2 < kWidth - 4 && area.y1 >= 2 && area.y2 < kHeight - 2)) {
            fprintf(stderr, "\"%s\" at %d,%d to %d,%d\n", lv_label_get_text(object), (int)area.x1,
                    (int)area.y1, (int)area.x2, (int)area.y2);
        }
        CHECK(area.x1 >= 4 && area.x2 < kWidth - 4 && area.y1 >= 2 && area.y2 < kHeight - 2);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(object); i++) {
        CheckLabelsOnScreen(lv_obj_get_child(object, i));
    }
}

// The visible label with this text, or null.
lv_obj_t* Find(lv_obj_t* object, const std::string& text) {
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN)) {
        return nullptr;
    }
    if (lv_obj_check_type(object, &lv_label_class) && lv_label_get_text(object) == text) {
        return object;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(object); i++) {
        if (lv_obj_t* found = Find(lv_obj_get_child(object, i), text)) {
            return found;
        }
    }
    return nullptr;
}

bool Shows(lv_obj_t* object, const std::string& text) { return Find(object, text) != nullptr; }

Picture Look() {
    for (int i = 0; i < 40; i++) {
        lv_tick_inc(33);
        lv_timer_handler();
    }
    lv_refr_now(nullptr);
    CHECK(lv_obj_get_scroll_bottom(lv_screen_active()) <= 0);
    return frame;
}

// Kept as a picture too: the Python side reads the code with a QR reader.
Picture Save(const char* name) {
    const auto picture = Look();
    std::ofstream file(out_dir + "/" + name + ".ppm", std::ios::binary);
    file << "P6\n" << kWidth << ' ' << kHeight << "\n255\n";
    for (const auto pixel : picture) {
        const char rgb[] = {static_cast<char>((pixel >> 11) * 255 / 31),
                            static_cast<char>((pixel >> 5 & 63) * 255 / 63),
                            static_cast<char>((pixel & 31) * 255 / 31)};
        file.write(rgb, sizeof(rgb));
    }
    return picture;
}

}  // namespace

int main(int, char** argv) {
    out_dir = argv[2];
    lv_init();
    auto* screen = lv_display_create(kWidth, kHeight);
    lv_display_set_color_format(screen, LV_COLOR_FORMAT_RGB565);
    static uint16_t buffer[kWidth * kHeight];
    lv_display_set_buffers(screen, buffer, nullptr, sizeof(buffer), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(screen, [](lv_display_t* display, const lv_area_t*, uint8_t* pixels) {
        flushes++;
        memcpy(frame.data(), pixels, frame.size() * sizeof(frame[0]));
        lv_display_flush_ready(display);
    });

    const FileFont startup_font(argv[1]);
    const FileFont text_font(argv[1]);
    LvglTheme dark, light;
    dark.value = "dark";
    light.value = "light";
    dark.text = std::make_shared<LvglFont>(LvglFont{&startup_font.font});
    light.text = std::make_shared<LvglFont>(LvglFont{&text_font.font});
    dark.icons = light.icons = std::make_shared<LvglFont>(LvglFont{&font_material_symbols_20_4});
    IdleClockDisplay display;
    display.current_theme_ = &dark;
    display.SetupUI();
    // As on the device: the assets load after SetupUI and replace the font.
    dark.text = light.text;
    display.SetTheme(&dark);

    const auto set_hour = [&](int hour) {
        struct tm local{};
        local.tm_year = 126;
        local.tm_mon = 11;
        local.tm_mday = 24;
        local.tm_hour = hour;
        wall_clock = timegm(&local);
        display.UpdateStatusBar(true);
    };
    const auto set_state = [&](DeviceState state) {
        Application::GetInstance().state = state;
        display.SetStatus("");
        display.UpdateStatusBar();
    };
    set_hour(10);
    const auto home = Look();

    // Setup, before the clock is set. The password has the widest letters it can.
    const IdleClockDisplay::SetupHotspot hotspot{"AssistantCore-F98C", "gqgqgqgqgq",
                                                 "http://4.3.2.1"};
    wall_clock = 1000;
    display.UpdateStatusBar(true);
    display.ShowSetupQr(hotspot, false);
    const auto join = Save("join");
    CHECK(Shows(lv_screen_active(), "AssistantCore-F98C\nPassword: gqgqgqgqgq"));
    CheckLabelsOnScreen(lv_screen_active());
    CHECK(join != home);
    // The board calls it every second: that must not draw again.
    const int flushed = flushes;
    for (int i = 0; i < 5; i++) {
        display.ShowSetupQr(hotspot, false);
        display.UpdateStatusBar();
        lv_tick_inc(33);
        lv_timer_handler();
    }
    CHECK(flushes == flushed);
    display.SetChatMessage("system", "hint");
    display.Swipe(1);
    CHECK(Look() == join);
    CHECK(!display.ShowLinkQr("https://a.vn", "x", "a.vn"));
    CHECK(Look() == join);

    // A phone joins and leaves.
    display.ShowSetupQr(hotspot, true);
    const auto page = Save("page");
    CHECK(Shows(lv_screen_active(), "http://4.3.2.1\nPassword: gqgqgqgqgq"));
    CheckLabelsOnScreen(lv_screen_active());
    CHECK(page != join);
    CHECK(!display.ShowsLinkQr() && !display.ShowLinkQr("https://a.vn", "x", "a.vn"));
    display.SetTheme(&light);
    Save("page_light");
    display.SetTheme(&dark);
    display.ShowSetupQr(hotspot, false);
    CHECK(Look() == join);
    display.HideSetupQr();
    set_hour(10);
    CHECK(Look() == home);
    display.ShowSetupQr(hotspot, true);
    CHECK(Look() == page);
    display.HideSetupQr();
    CHECK(Look() == home);
    // Titles must fit between the rounded corners.
    for (const char* line : {"Quét để cài Wi-Fi", "Quét tiếp mã này", "hay mở Cài đặt Wi-Fi",
                             "Scan to set up Wi-Fi", "Now scan this code", "or open Wi-Fi settings"}) {
        lv_point_t size;
        lv_text_get_size(&size, line, &text_font.font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        CHECK(size.x <= kWidth * 3 / 4);
    }

    // A link stays through the reply and on the idle screen after it.
    const std::string url = "https://maps.google.com/?q=10.7769,106.7009";
    const auto show = [&] { CHECK(display.ShowLinkQr(url, "Bản đồ tới quán", LinkHost(url))); };
    set_state(kDeviceStateListening);
    show();
    const auto link = Save("link");
    CheckLabelsOnScreen(lv_screen_active());
    display.HideSetupQr();
    set_state(kDeviceStateSpeaking);
    display.SetChatMessage("assistant", "Quét mã nhé");
    CHECK(Look() == link);
    set_state(kDeviceStateListening);
    set_state(kDeviceStateIdle);
    display.ClearChatMessages();
    CHECK(display.ShowsLinkQr() && Look() == link);

    // What closes it: a swipe either way, two minutes, the next conversation,
    // the screen turning off, a message, and setup.
    display.Swipe(1);
    CHECK(!display.ShowsLinkQr() && Look() == home);
    show();
    display.Scroll(1);
    CHECK(Look() == home);
    show();
    now_us += 119 * kSecond;
    display.UpdateStatusBar();
    CHECK(Look() == link);
    now_us += 2 * kSecond;
    display.UpdateStatusBar();
    CHECK(Look() == home);
    show();
    display.UpdateStatusBar();
    set_state(kDeviceStateConnecting);
    set_state(kDeviceStateIdle);
    CHECK(Look() == home);
    show();
    display.SetPowerSaveMode(true);
    display.SetPowerSaveMode(false);
    CHECK(Look() == home);
    show();
    display.SetChatMessage("system", "");
    CHECK(Look() == link);
    display.SetChatMessage("system", "Báo thức");
    CHECK(Look() == home);
    show();
    display.ShowSetupQr(hotspot, false);
    CHECK(!display.ShowsLinkQr());
    display.HideSetupQr();
    CHECK(Look() == home);
    // Push to talk is idle between the tool call and the answer about it.
    set_state(kDeviceStateSpeaking);
    set_state(kDeviceStateIdle);
    show();
    display.UpdateStatusBar();
    set_state(kDeviceStateSpeaking);
    set_state(kDeviceStateIdle);
    CHECK(Look() == link);
    set_state(kDeviceStateListening);
    set_state(kDeviceStateIdle);
    CHECK(Look() == home);

    // The longest link that fits, with texts that do not.
    std::string longest;
    for (size_t length = 27; length < 400; length++) {
        std::string candidate = "https://assistantcore.com/";
        while (candidate.size() < length) {
            candidate += "a1B2-c3"[candidate.size() % 7];
        }
        if (display.ShowLinkQr(candidate, "Dài", "assistantcore.com")) {
            longest = candidate;
        }
    }
    CHECK(longest.size() >= 180);
    CHECK(!display.ShowsLinkQr() && Look() == home);
    CHECK(display.ShowLinkQr(longest, "Phiếu đăng ký khám sức khoẻ định kỳ cho nhân viên",
                             "dang-nhap.ngan-hang-cua-toi.com.vn.trang-la.example.com"));
    Save("longest");
    CHECK(Shows(lv_screen_active(), "....vn.trang-la.example.com"));
    CheckLabelsOnScreen(lv_screen_active());

    // The player: a podcast episode, and what a finger finds.
    using Button = PlayerScreen::Button;
    const auto shows = [](const char* text) { return Shows(lv_screen_active(), text); };
    const auto button = [&](int x, int y) { return display.PlayerButtonAt(x, y); };
    display.Swipe(1);
    CHECK(button(148, 215) == Button::kNone);
    auto& player = MediaPlayer::GetInstance();
    const MediaPlayer::Status podcast{.state = MediaState::kPlaying,
                                      .title = "Hộp đen: 7 năm bị bắt cóc và đêm trốn chạy dưới mưa",
                                      .source = "VnE Hộp đen",
                                      .position_ms = 754000,
                                      .duration_ms = 1614000,
                                      .in_list = true};
    player.status = podcast;
    display.RefreshMedia();
    Save("player_podcast");
    CheckLabelsOnScreen(lv_screen_active());
    CHECK(shows("10:00") && shows("VnE Hộp đen") && shows("12:34") && shows("26:54"));
    CHECK(shows(LV_SYMBOL_PAUSE) && !shows(LV_SYMBOL_PLAY));
    CHECK(button(0, 215) == Button::kPrevious && button(148, 175) == Button::kPause);
    CHECK(button(200, 215) == Button::kNext && button(295, 239) == Button::kNext);
    CHECK(button(400, 300) == Button::kNext);
    CHECK(button(270, 20) == Button::kStop && button(295, 0) == Button::kStop);
    CHECK(button(148, 20) == Button::kNone && button(148, 100) == Button::kNone);

    for (const char* show_name : {"VnE Điểm tin", "VnE Hôm nay", "VnE Hộp đen", "VnE Tài chính", "VOV Thời sự", "VOV Tin nhanh", "VOV Kinh tế", "VOV Bàn luận", "VOV Khoa học", "VOV Góc nhìn", "VOV Sống ++", "Podcast VOV2", "Truyện cổ tích", "VOV Đêm khuya", "VOV Hạt giống"}) {
        lv_point_t size;
        lv_text_get_size(&size, show_name, &text_font.font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (size.x > 164) fprintf(stderr, "too wide: %s %d\n", show_name, (int)size.x);
        CHECK(size.x <= 164);
    }

    // A touch shows at once, for a moment.
    display.FlashPlayerButton(Button::kNext);
    lv_refr_now(nullptr);
    Save("player_pressed");
    now_us += kSecond;
    player.status.state = MediaState::kBuffering;
    player.status.title = player.status.source;
    player.status.source.clear();
    player.status.position_ms = player.status.duration_ms = 0;
    Save("player_loading");
    CHECK(shows("Đang tải...") && !shows("26:54"));

    // The volume stays on the player, but an alarm does not.
    player.status = podcast;
    display.ShowNotification("Âm lượng 70", 3000);
    Save("player_volume");
    CHECK(shows("Âm lượng 70") && !shows("VnE Hộp đen"));
    now_us += 4 * kSecond;
    Look();
    CHECK(shows("VnE Hộp đen"));
    AlarmService::GetInstance().ringing = true;
    display.ShowNotification("Dậy thôi", 3000);
    Look();
    CHECK(!shows("Dậy thôi") && display.notified_ == "Dậy thôi");
    AlarmService::GetInstance().ringing = false;
    // A track that failed says so on the stock screen: its player is about to go.
    player.status.state = MediaState::kStopped;
    display.ShowNotification("Không phát được", 5000);
    CHECK(display.notified_ == "Không phát được");
    player.status = podcast;
    display.RefreshMedia();
    // The assets bring another font after the start: the top line is as high as it.
    player.status = {};
    display.RefreshMedia();
    LvglTheme small = dark;
    small.text = std::make_shared<LvglFont>(LvglFont{&lv_font_montserrat_14});
    display.SetTheme(&small);
    player.status = {.state = MediaState::kPlaying, .title = "VOV1", .live = true, .in_list = true};
    display.RefreshMedia();
    player.status = {};
    display.RefreshMedia();
    display.SetTheme(&dark);
    player.status = {.state = MediaState::kPlaying, .title = "VOV1", .live = true, .in_list = true};
    display.RefreshMedia();
    Look();
    lv_obj_t* live = Find(lv_screen_active(), "Trực tiếp");
    CHECK(live != nullptr && lv_obj_get_height(live) == lv_font_get_line_height(&text_font.font));
    player.status = podcast;
    display.RefreshMedia();

    // Paused: nothing moves, so nothing is drawn once the title fits.
    player.status.title = "Điểm tin 6h";
    player.status.state = MediaState::kPaused;
    player.status.user_paused = true;
    Save("player_paused");
    CheckLabelsOnScreen(lv_screen_active());
    CHECK(shows("Tạm dừng") && shows(LV_SYMBOL_PLAY) && !shows(LV_SYMBOL_PAUSE));
    const int drawn = flushes;
    for (int i = 0; i < 30; i++) {
        lv_tick_inc(33);
        lv_timer_handler();
    }
    CHECK(flushes == drawn);

    // Hours, radio, and a song with lyrics but nothing to skip to.
    player.status = podcast;
    player.status.position_ms = 3723000;
    player.status.duration_ms = 35999000;
    player.status.source = "Một chương trình có tên rất dài";
    Save("player_hours");
    CheckLabelsOnScreen(lv_screen_active());
    player.status = {.state = MediaState::kPlaying,
                     .title = "VOV Giao thông TP.HCM",
                     .live = true,
                     .position_ms = 5000,
                     .in_list = true};
    Save("player_radio");
    CheckLabelsOnScreen(lv_screen_active());
    CHECK(shows("Trực tiếp") && !shows("0:05"));
    player.status = {.state = MediaState::kPlaying, .title = "Em ơi Hà Nội phố", .position_ms = 65000};
    player.lyric = "Em ơi, Hà Nội phố, ta còn em mùi hoàng lan, ta còn em mùi hoa sữa";
    player.next_lyric = "Con đường vắng rì rào cơn mưa nhỏ";
    Save("player_lyrics");
    CheckLabelsOnScreen(lv_screen_active());
    show();
    CHECK(button(148, 215) == Button::kNone);  // the code covers them
    display.Swipe(1);
    set_state(kDeviceStateListening);
    CHECK(button(148, 215) == Button::kNone);
    set_state(kDeviceStateIdle);
    player.lyric.clear();
    player.status = podcast;
    display.SetTheme(&light);
    Save("player_light");
    display.SetTheme(&dark);
    set_hour(23);
    Save("player_night");
    set_hour(10);
    player.status = {};
    display.RefreshMedia();
    CHECK(Look() == home);
    set_hour(23);
    show();
    Save("link_night");
    puts(longest.c_str());
}
