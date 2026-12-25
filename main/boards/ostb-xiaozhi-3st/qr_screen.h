#ifndef QR_SCREEN_H
#define QR_SCREEN_H

#include "clock_style.h"

#include <cstdint>
#include <string>

// A QR code that fills the screen, with a line above it and small print below.
// The code is black on white in every theme, night colors included: phones read
// it best that way. Called with the display lock held.
class QrScreen {
public:
    void Create(lv_obj_t* parent, int width, int height);
    void SetPalette(const ClockPalette& palette);

    // False, with nothing shown, if the code would be too fine for a phone to
    // read. Both texts can have several lines. small_print is ASCII; a line
    // that is too wide loses its start, so the end of a site's name, which says
    // whose it is, always shows.
    bool Show(const std::string& data, const std::string& title, const std::string& small_print);
    void Hide();
    bool shown() const { return shown_; }

private:
    bool Draw(const uint8_t* code, int modules, int module_px);

    lv_obj_t* box_ = nullptr;
    lv_obj_t* title_ = nullptr;
    lv_obj_t* card_ = nullptr;
    lv_obj_t* code_ = nullptr;
    lv_obj_t* small_print_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    bool shown_ = false;
};

#endif  // QR_SCREEN_H
