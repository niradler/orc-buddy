#pragma once

// TFT_eSPI needs its wiring and driver flags in platformio.ini.
constexpr int SCREEN_W = TFT_WIDTH;
constexpr int SCREEN_H = TFT_HEIGHT;
static_assert(SCREEN_W == 240 && SCREEN_H == 320, "Unsupported Buddy layout");

#if defined(BUDDY_FNK0104B)
#define BUDDY_WIFI
#define BUDDY_ES8311
#define BUDDY_BATTERY
constexpr int DEFAULT_BRIGHTNESS = 100;
constexpr int PIN_BAT_ADC = 9; // 1:2 divider
constexpr int PIN_TOUCH_SDA = 16;
constexpr int PIN_TOUCH_SCL = 15;
constexpr int PIN_TOUCH_RST = 18;
constexpr int PIN_TOUCH_INT = 17;
#elif defined(BUDDY_CYD)
constexpr int DEFAULT_BRIGHTNESS = 60;
constexpr int PIN_TOUCH_CLK = 25;
constexpr int PIN_TOUCH_MISO = 39;
constexpr int PIN_TOUCH_MOSI = 32;
constexpr int PIN_TOUCH_CS = 33;
constexpr int PIN_TOUCH_INT = 36;
#else
#error Select a supported Buddy board in platformio.ini
#endif

namespace board {
constexpr int defaultBrightness = DEFAULT_BRIGHTNESS;
constexpr const char *name = BUDDY_BOARD;
#ifdef BUDDY_WIFI
constexpr bool wifi = true;
#else
constexpr bool wifi = false;
#endif

#ifdef TFT_INVERSION_ON
constexpr bool defaultInverted = true;
#else
constexpr bool defaultInverted = false;
#endif

#ifdef BOARD_HAS_PSRAM
constexpr int colorDepth = 16;
constexpr int displayStrips = 1;
constexpr int serialTxBytes = 4096;
constexpr int jsonCapacity = 131072;
#else
constexpr int colorDepth = 4;
constexpr int displayStrips = 4;
constexpr int serialTxBytes = 512;
// USB and BLE parse strings in place. The v1 schema needs under 900
// array/object slots.
constexpr int jsonCapacity = 16384;
#endif
} // namespace board
