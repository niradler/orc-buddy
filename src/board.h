#pragma once

// TFT_eSPI needs its wiring and driver flags in platformio.ini.
constexpr int SCREEN_W = TFT_WIDTH;
constexpr int SCREEN_H = TFT_HEIGHT;
static_assert(SCREEN_W == 240 && SCREEN_H == 320, "Unsupported Buddy layout");

#if defined(BUDDY_FNK0104B)
#define BUDDY_ES8311
#define BUDDY_BATTERY
#define BUDDY_DEEP_SLEEP
constexpr int PIN_BOOT = 0;
constexpr int PIN_BAT_ADC = 9; // 1:2 divider
constexpr int PIN_TOUCH_SDA = 16;
constexpr int PIN_TOUCH_SCL = 15;
constexpr int PIN_TOUCH_RST = 18;
constexpr int PIN_TOUCH_INT = 17;
#elif defined(BUDDY_CYD)
#define BUDDY_DAC_SPEAKER
constexpr int PIN_TOUCH_CLK = 25;
constexpr int PIN_TOUCH_MISO = 39;
constexpr int PIN_TOUCH_MOSI = 32;
constexpr int PIN_TOUCH_CS = 33;
constexpr int PIN_TOUCH_INT = 36;
#else
#error Select a supported Buddy board in platformio.ini
#endif

namespace board {
#ifdef BUDDY_DEEP_SLEEP
constexpr bool offlineSaver = true;
#else
constexpr bool offlineSaver = false;
#endif
constexpr int defaultBrightness = 50;
constexpr const char *name = BUDDY_BOARD;
#ifdef TFT_INVERSION_ON
constexpr bool defaultInverted = true;
#else
constexpr bool defaultInverted = false;
#endif

#ifdef BOARD_HAS_PSRAM
constexpr bool concurrentRadios = true;
constexpr int colorDepth = 16;
constexpr int displayStrips = 1;
constexpr int serialTxBytes = 4096;
constexpr int jsonCapacity = 131072;
#else
constexpr bool concurrentRadios = false;
constexpr int colorDepth = 4;
constexpr int displayStrips = 4;
constexpr int serialTxBytes = 512;
// USB and BLE parse strings in place. The dashboard and full v1 queues
// fit within 1024 array/object slots.
constexpr int jsonCapacity = 16384;
#endif
} // namespace board
