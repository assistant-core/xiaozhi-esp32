#include "qr_screen.h"

#include <qrcodegen.h>

#include <algorithm>
#include <vector>

namespace {

constexpr int kQuietZone = 4;  // white modules on each side, from the QR standard
// 3 px is 0.4 mm on this panel. Finer codes need a steady hand and a good camera.
constexpr int kMinModulePx = 3;
constexpr int kPaletteBytes = 8;  // two colors, before the pixels of an I1 image
constexpr int kGap = 3;
const lv_font_t* const kSmallFont = &lv_font_montserrat_16;

int LinesIn(const std::string& text) { return 1 + std::count(text.begin(), text.end(), '\n'); }

int WidthOf(const std::string& text) {
    lv_point_t size;
    lv_text_get_size(&size, text.c_str(), kSmallFont, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x;
}

std::string FitEnd(const std::string& text, int width) {
    if (WidthOf(text) <= width) {
        return text;
    }
    for (size_t start = 1; start < text.size(); start++) {
        const std::string end = "..." + text.substr(start);
        if (WidthOf(end) <= width) {
            return end;
        }
    }
    return "";
}

std::string FitLines(const std::string& text, int width) {
    std::string fitted;
    for (size_t start = 0; start <= text.size();) {
        const size_t end = std::min(text.find('\n', start), text.size());
        fitted += (start > 0 ? "\n" : "") + FitEnd(text.substr(start, end - start), width);
        start = end + 1;
    }
    return fitted;
}

}  // namespace

void QrScreen::Create(lv_obj_t* parent, int width, int height) {
    width_ = width;
    height_ = height;
    box_ = CreateBox(parent);
    lv_obj_set_size(box_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(box_, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(box_, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box_, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);

    title_ = lv_label_create(box_);
    lv_label_set_long_mode(title_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(title_, LV_TEXT_ALIGN_CENTER, 0);

    card_ = CreateBox(box_);
    lv_obj_set_style_bg_opa(card_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(card_, lv_color_white(), 0);
    code_ = lv_canvas_create(card_);
    lv_obj_center(code_);

    small_print_ = lv_label_create(box_);
    lv_obj_set_style_text_font(small_print_, kSmallFont, 0);
    lv_obj_set_style_text_align(small_print_, LV_TEXT_ALIGN_CENTER, 0);
}

void QrScreen::SetPalette(const ClockPalette& palette) {
    lv_obj_set_style_bg_color(box_, lv_color_hex(palette.background), 0);
    lv_obj_set_style_text_color(title_, lv_color_hex(palette.text), 0);
    lv_obj_set_style_text_color(small_print_, lv_color_hex(palette.muted), 0);
}

bool QrScreen::Show(const std::string& data, const std::string& title,
                    const std::string& small_print) {
    Hide();
    // The assets can replace the text font at any time: ask for it now.
    const int title_height =
        LinesIn(title) * lv_font_get_line_height(lv_obj_get_style_text_font(title_, LV_PART_MAIN));
    const int room = height_ - title_height -
                     LinesIn(small_print) * lv_font_get_line_height(kSmallFont) - 3 * kGap;

    // The largest code that still fits: version v has 17 + 4 v modules a side.
    const int max_version = std::min(
        (room / kMinModulePx - 2 * kQuietZone - 17) / 4, qrcodegen_VERSION_MAX);
    if (max_version < qrcodegen_VERSION_MIN) {
        return false;
    }
    std::vector<uint8_t> code(qrcodegen_BUFFER_LEN_FOR_VERSION(max_version));
    std::vector<uint8_t> scratch(code.size());
    if (data.size() > scratch.size()) {
        return false;
    }
    std::copy(data.begin(), data.end(), scratch.begin());
    if (!qrcodegen_encodeBinary(scratch.data(), data.size(), code.data(), qrcodegen_Ecc_MEDIUM,
                                qrcodegen_VERSION_MIN, max_version, qrcodegen_Mask_AUTO, true)) {
        return false;
    }
    const int modules = qrcodegen_getSize(code.data());
    const int module_px = room / (modules + 2 * kQuietZone);
    if (!Draw(code.data(), modules, module_px)) {
        return false;
    }
    const int card = (modules + 2 * kQuietZone) * module_px;
    lv_obj_set_size(card_, card, card);
    // The rounded corners of the panel cut into the first and the last line.
    lv_obj_set_size(title_, width_ * 3 / 4, title_height);
    lv_label_set_text(title_, title.c_str());
    lv_label_set_text(small_print_, FitLines(small_print, width_ * 3 / 4).c_str());

    shown_ = true;
    lv_obj_remove_flag(box_, LV_OBJ_FLAG_HIDDEN);
    return true;
}

bool QrScreen::Draw(const uint8_t* code, int modules, int module_px) {
    const int size = modules * module_px;
    lv_draw_buf_t* image = lv_draw_buf_create(size, size, LV_COLOR_FORMAT_I1, LV_STRIDE_AUTO);
    if (image == nullptr) {
        return false;
    }
    lv_draw_buf_clear(image, nullptr);
    uint8_t* row = image->data + kPaletteBytes;
    for (int y = 0; y < size; y++, row += image->header.stride) {
        for (int x = 0; x < size; x++) {
            if (qrcodegen_getModule(code, x / module_px, y / module_px)) {
                row[x / 8] |= 0x80 >> (x % 8);
            }
        }
    }
    lv_draw_buf_t* old = lv_canvas_get_draw_buf(code_);
    lv_canvas_set_draw_buf(code_, image);
    lv_canvas_set_palette(code_, 0, lv_color_to_32(lv_color_white(), LV_OPA_COVER));
    lv_canvas_set_palette(code_, 1, lv_color_to_32(lv_color_black(), LV_OPA_COVER));
    if (old != nullptr) {
        lv_draw_buf_destroy(old);
    }
    return true;
}

void QrScreen::Hide() {
    if (shown_) {
        shown_ = false;
        lv_obj_add_flag(box_, LV_OBJ_FLAG_HIDDEN);
    }
}
