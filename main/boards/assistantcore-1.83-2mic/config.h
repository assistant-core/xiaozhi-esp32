#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

// Assistant Core 1.83" 2-Mic WiFi board
// MCU: ESP32-S3 (N16R8)
// Audio: ES8311 (DAC) + ES7210 (ADC, 2 Mic) + NS4150 (Amp)
// Display: NV3030B 1.83" 284x240 SPI (ST7789-compatible)

#include <driver/gpio.h>

// Audio settings
#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_INPUT_REFERENCE    true

// I2S Audio pins
#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_5
#define AUDIO_I2S_GPIO_WS   GPIO_NUM_16
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_15
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_7    // ES7210 -> MCU (mic input)
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_6    // MCU -> ES8311 (speaker output)

// Audio codec I2C + PA
#define AUDIO_CODEC_PA_PIN       GPIO_NUM_4   // NS4150 enable
#define AUDIO_CODEC_I2C_SDA_PIN  GPIO_NUM_12
#define AUDIO_CODEC_I2C_SCL_PIN  GPIO_NUM_11
#define AUDIO_CODEC_ES8311_ADDR  ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR  ES7210_CODEC_DEFAULT_ADDR

// Buttons
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define VOLUME_UP_BUTTON_GPIO   GPIO_NUM_39
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_40

#define BUILTIN_LED_GPIO        GPIO_NUM_NC

// Display NV3030B (SPI, ST7789-compatible)
#define DISPLAY_SDA_PIN  GPIO_NUM_10   // SPI MOSI
#define DISPLAY_SCL_PIN  GPIO_NUM_9    // SPI SCLK
#define DISPLAY_CS_PIN   GPIO_NUM_14
#define DISPLAY_DC_PIN   GPIO_NUM_8
#define DISPLAY_RST_PIN  GPIO_NUM_18

#define DISPLAY_WIDTH           284
#define DISPLAY_HEIGHT          240
#define DISPLAY_MIRROR_X        false
#define DISPLAY_MIRROR_Y        true
#define DISPLAY_SWAP_XY         true

#define DISPLAY_OFFSET_X        36
#define DISPLAY_OFFSET_Y        0

#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_13
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

// Battery & Power
#define BATTERY_ADC_PIN     GPIO_NUM_17  // ADC2_CH6, confirmed via debug scan
#define CHARGE_DETECT_PIN   GPIO_NUM_47
#define POWER_LATCH_PIN     GPIO_NUM_21  // Sleep Control (RTC) latch

#endif // _BOARD_CONFIG_H_
