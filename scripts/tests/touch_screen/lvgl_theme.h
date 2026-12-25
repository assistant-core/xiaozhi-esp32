#pragma once
#include <lvgl.h>
#include <memory>
#include <string>

struct LvglFont {
    const lv_font_t* value;
    const lv_font_t* font() const { return value; }
};

struct Theme {
    std::string value;
    std::string name() const { return value; }
};

struct LvglTheme : Theme {
    std::shared_ptr<LvglFont> text, icons;
    std::shared_ptr<LvglFont> text_font() const { return text; }
    std::shared_ptr<LvglFont> icon_font() const { return icons; }
    int spacing(int scale) const { return 2 * scale; }
};
