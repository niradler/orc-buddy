#pragma once
#include "board.h"
#include <Arduino.h>
#ifndef BUDDY_ES8311
namespace sound {
constexpr bool ready = false;
constexpr int volume = 0;
inline bool begin() { return false; }
inline bool setVolume(int) { return false; }
inline bool chime() { return false; }
} // namespace sound
#else
#include <Wire.h>
#include <driver/i2s.h>

namespace sound {
constexpr int amplifierPin = 1;
inline void enableAmplifier(bool enabled) {
  // Freenove FNK0104B AP_ENABLE is active low.
  digitalWrite(amplifierPin, enabled ? LOW : HIGH);
}
static bool ready;
static int volume = 50;
inline bool setVolume(int level) {
  if (!ready || level < 0 || level > 100)
    return false;
  // Preserve the original gain at 50 and cap the DAC at unity.
  uint8_t gain = level == 0   ? 0
                 : level < 50 ? 60 + 2 * level
                              : 160 + (level - 50) * 31 / 50;
  Wire.beginTransmission(0x18);
  Wire.write(0x32);
  Wire.write(gain);
  if (Wire.endTransmission())
    return false;
  volume = level;
  return true;
}
inline bool begin() {
  pinMode(amplifierPin, OUTPUT);
  enableAmplifier(false);
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = 16000;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.dma_buf_count = 6;
  cfg.dma_buf_len = 128;
  cfg.tx_desc_auto_clear = true;
  i2s_pin_config_t pins = {};
  pins.mck_io_num = 4;
  pins.bck_io_num = 5;
  pins.ws_io_num = 7;
  pins.data_out_num = 8;
  pins.data_in_num = I2S_PIN_NO_CHANGE;
  if (i2s_driver_install(I2S_NUM_0, &cfg, 0, nullptr) != ESP_OK ||
      i2s_set_pin(I2S_NUM_0, &pins) != ESP_OK)
    return false;
  // ES8311, 256 x Fs master clock, I2S stereo 16-bit. Keep the ADC off.
  const uint8_t regs[][2] = {
      {0, 0x1f}, {0, 0x00}, {1, 0x3f}, {2, 0},       {3, 0x10}, {4, 0x10},
      {5, 0},    {6, 3},    {7, 0},    {8, 0xff},    {9, 0x0c}, {0x0a, 0x0c},
      {0, 0x80}, {0x0d, 1}, {0x12, 0}, {0x13, 0x10}, {0x37, 8}, {0x32, 0xa0}};
  for (auto &reg : regs) {
    Wire.beginTransmission(0x18);
    Wire.write(reg, 2);
    if (Wire.endTransmission())
      return false;
    delay(2);
  }
  return ready = true;
}
inline bool chime() {
  if (!ready || !volume)
    return false;
  enableAmplifier(true);
  delay(30);
  for (int note : {660, 990}) {
    int16_t samples[128];
    for (int i = 0; i < 1600; i += 64) {
      for (int j = 0; j < 64; j++) {
        float t = (i + j) / 16000.f;
        samples[2 * j] = samples[2 * j + 1] =
            int16_t(5000 * sin(2 * PI * note * t) * sin(10 * PI * t));
      }
      size_t sent = 0;
      if (i2s_write(I2S_NUM_0, samples, sizeof(samples), &sent,
                    pdMS_TO_TICKS(30)) != ESP_OK ||
          sent != sizeof(samples)) {
        enableAmplifier(false);
        return false;
      }
    }
  }
  delay(55);
  enableAmplifier(false);
  return true;
}
} // namespace sound
#endif
