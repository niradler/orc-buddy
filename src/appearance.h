#pragma once
#include <stdint.h>
#include <string.h>

namespace appearance {
enum class Theme : uint8_t { Follow, Charcoal, Black, Light };
constexpr int count = 4;
inline const char *key(Theme theme) {
  switch (theme) {
  case Theme::Charcoal:
    return "charcoal";
  case Theme::Black:
    return "black";
  case Theme::Light:
    return "light";
  default:
    return "follow";
  }
}
inline bool parse(const char *name, Theme &result) {
  for (int i = 0; i < count; ++i)
    if (name && !strcmp(name, key(Theme(i)))) {
      result = Theme(i);
      return true;
    }
  return false;
}
inline Theme resolve(Theme choice, const char *workspace) {
  if (choice != Theme::Follow)
    return choice;
  return workspace && !strcmp(workspace, "light") ? Theme::Light
                                                  : Theme::Charcoal;
}

struct Rect {
  int x, y, width;
  bool contains(int px, int py) const {
    return px >= x && px < x + width && py >= y && py < y + 41;
  }
};
inline Rect option(bool wide, int index) {
  return {10, (wide ? 54 : 71) + index * (wide ? 45 : 66), wide ? 300 : 220};
}

// ORC web appearance tokens. Keep provider colors independent of UI colors.
constexpr uint16_t rgb565(uint32_t rgb) {
  return ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x001f);
}
struct Palette {
  uint16_t bg, panel, dim, foreground, success, progress, warning, error,
      onAccent, divider, codex, claude, alibaba, prompt;
};
inline Palette palette(Theme theme) {
  const bool light = theme == Theme::Light, black = theme == Theme::Black;
  return {rgb565(light   ? 0xfafafa
                 : black ? 0x000000
                         : 0x1f1f1e),
          rgb565(light   ? 0xffffff
                 : black ? 0x141414
                         : 0x282826),
          rgb565(light   ? 0x62666e
                 : black ? 0xa3a3a3
                         : 0xa8a6a0),
          rgb565(light   ? 0x25262a
                 : black ? 0xe5e5e5
                         : 0xeceae4),
          rgb565(light ? 0x466653 : 0x85c19d),
          rgb565(light ? 0x315797 : 0x8ab4f8),
          rgb565(light ? 0x795f30 : 0xd6b675),
          rgb565(light ? 0x9b454d : 0xe2919a),
          rgb565(light ? 0xffffff : 0x000000),
          rgb565(light   ? 0xdee0e4
                 : black ? 0x363636
                         : 0x484845),
          rgb565(0x477bea),
          rgb565(light ? 0xb54f29 : 0xeb795e),
          rgb565(light ? 0xc64d00 : 0xff7900),
          rgb565(0xffffff)};
}
} // namespace appearance
