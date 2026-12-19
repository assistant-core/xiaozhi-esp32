#ifndef ASSISTANTCORE_LCD_DISPLAY_H
#define ASSISTANTCORE_LCD_DISPLAY_H

#include "lcd_display.h"

// SPI LCD of the Assistant Core boards. Power save puts the panel itself to
// sleep and freezes the animated face, so a dark screen costs no redraws.
// The stock LvglDisplay::SetPowerSaveMode only swaps the face to "sleepy",
// which starts a new GIF behind a backlight that is off.
class AssistantCoreLcdDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetPowerSaveMode(bool on) override;

private:
    bool panel_asleep_ = false;
    bool power_save_paused_gif_ = false;

    void SleepPanel();
    void WakePanel();
};

#endif  // ASSISTANTCORE_LCD_DISPLAY_H
