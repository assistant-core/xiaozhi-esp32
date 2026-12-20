#ifndef WEATHER_ICONS_H
#define WEATHER_ICONS_H

#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WEATHER_ICON_SIZE 32

// Indexes weather_icons. The order follows the pixel data in weather_icons.c.
typedef enum {
    WEATHER_ICON_SUN = 0,
    WEATHER_ICON_MOON,
    WEATHER_ICON_SUN_SMALL_CLOUD,
    WEATHER_ICON_SUN_CLOUD,
    WEATHER_ICON_CLOUD,
    WEATHER_ICON_FOG,
    WEATHER_ICON_RAIN,
    WEATHER_ICON_HEAVY_RAIN,
    WEATHER_ICON_SUN_RAIN,
    WEATHER_ICON_SNOW,
    WEATHER_ICON_THUNDER,
    WEATHER_ICON_COUNT,
} weather_icon_t;

extern const lv_image_dsc_t weather_icons[WEATHER_ICON_COUNT];

#ifdef __cplusplus
}
#endif

#endif  // WEATHER_ICONS_H
