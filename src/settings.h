#pragma once
#include "appearance.h"

// Drawing and touch dispatch use the same rectangles after every rotation.
struct SettingsLayout {
  appearance::Rect back, rotate, invert, dimmer, brighter, sleep, pairing,
      appearance, mic;
};
inline SettingsLayout settingsLayout(bool wide, bool hasMic) {
  const int w = wide ? 320 : 240, bottom = wide ? 189 : 269;
  const int step = wide ? 45 : 66;
  const int split = w / 2 - 13;
  return {{10, 6, 72},
          {10, bottom - 3 * step, hasMic ? split : w - 20},
          {10, bottom - 2 * step, w - 20},
          {10, bottom - step, 48},
          {w - 58, bottom - step, 48},
          {10, bottom, split},
          {w / 2 + 3, bottom, split},
          {w - 150, 6, 140},
          {w / 2 + 3, bottom - 3 * step, hasMic ? split : 0}};
}
