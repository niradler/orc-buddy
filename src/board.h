#pragma once

// Freenove FNK0104B (2.8" ILI9341 touch). Display pins live in platformio.ini
// (TFT_eSPI).

constexpr int PIN_RGB_LED = 42; // WS2812, single pixel
constexpr int PIN_BOOT_BTN = 0; // active low
constexpr int PIN_BAT_ADC = 9;  // 1:2 divider

constexpr int PIN_TOUCH_SDA = 16;
constexpr int PIN_TOUCH_SCL = 15;
constexpr int PIN_TOUCH_RST = 18;
constexpr int PIN_TOUCH_INT = 17;

constexpr int SCREEN_W = 240;
constexpr int SCREEN_H = 320;
