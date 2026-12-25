#pragma once
#include <stdint.h>

namespace micWake {
enum class Level : uint8_t { Off, Low, Medium, High };
inline Level fromSaved(uint8_t value) {
  return value <= uint8_t(Level::High) ? Level(value) : Level::Off;
}
inline Level next(Level level) { return fromSaved(uint8_t(level) + 1); }
inline const char *label(Level level) {
  switch (level) {
  case Level::Low:
    return "Low";
  case Level::Medium:
    return "Medium";
  case Level::High:
    return "High";
  default:
    return "Off";
  }
}

// 4 ms at 16 kHz. Measure each slot separately so a DC offset or an
// unused slot on the mono codec doesn't look like sound.
class Detector {
public:
  static constexpr int frames = 64;
  bool observe(const int16_t *stereo, Level level) {
    if (level == Level::Off)
      return false;
    if (settling) {
      --settling;
      return false;
    }
    int left = amplitude(stereo), right = amplitude(stereo + 1);
    int signal = left > right ? left : right;
    if (calibrating) {
      noiseSum += signal;
      --calibrating;
      return false;
    }
    int margin = 350;
    if (level == Level::Low)
      margin = 900;
    if (level == Level::High)
      margin = 120;
    const int noise = noiseSum / windows;
    const bool loud = signal >= 2 * noise + margin;
    const bool wake = loud && previousLoud;
    previousLoud = loud;
    noiseSum += signal - noise;
    return wake;
  }

private:
  static constexpr int windows = 64;
  int settling = windows, calibrating = windows, noiseSum = 0;
  bool previousLoud = false;

  static int amplitude(const int16_t *slot) {
    int sum = 0;
    for (int i = 0; i < frames; ++i)
      sum += slot[2 * i];
    int mean = sum / frames, deviation = 0;
    for (int i = 0; i < frames; ++i) {
      int delta = slot[2 * i] - mean;
      deviation += delta < 0 ? -delta : delta;
    }
    return deviation / frames;
  }
};
} // namespace micWake
