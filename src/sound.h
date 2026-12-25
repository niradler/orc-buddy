#pragma once
#include "board.h"
#include <Arduino.h>
#if defined(BUDDY_DAC_SPEAKER)
#include <driver/dac.h>
#elif defined(BUDDY_ES8311)
#include "mic_wake.h"
#include <Wire.h>
#include <driver/i2s.h>
#endif

namespace sound {
static bool ready;
static int volume = 50;
#ifdef BUDDY_DAC_SPEAKER
// The CYD routes DAC2 (GPIO26) through the onboard amplifier to P4.
// Leave DAC1 alone: GPIO25 clocks the touch controller.
constexpr auto speaker = DAC_CHANNEL_2;
inline bool begin() {
  ready = dac_output_enable(speaker) == ESP_OK &&
          dac_output_voltage(speaker, 128) == ESP_OK;
  return ready;
}
inline bool setVolume(int level) {
  if (!ready || level < 0 || level > 100)
    return false;
  volume = level;
  return true;
}
#else
constexpr int amplifierPin = 1;
constexpr int microphonePin = 6;
inline bool writeCodec(uint8_t reg, uint8_t value) {
  Wire.beginTransmission(0x18);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}
inline void enableAmplifier(bool enabled) {
  // Freenove FNK0104B AP_ENABLE is active low.
  digitalWrite(amplifierPin, enabled ? LOW : HIGH);
}
inline bool setVolume(int level) {
  if (!ready || level < 0 || level > 100)
    return false;
  // Preserve the original gain at 50 and cap the DAC at unity.
  uint8_t gain = level == 0   ? 0
                 : level < 50 ? 60 + 2 * level
                              : 160 + (level - 50) * 31 / 50;
  if (!writeCodec(0x32, gain))
    return false;
  volume = level;
  return true;
}
inline bool begin() {
  pinMode(amplifierPin, OUTPUT);
  enableAmplifier(false);
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX | I2S_MODE_RX);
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
  pins.data_in_num = microphonePin;
  if (i2s_driver_install(I2S_NUM_0, &cfg, 0, nullptr) != ESP_OK ||
      i2s_set_pin(I2S_NUM_0, &pins) != ESP_OK)
    return false;
  // ES8311, 256 x Fs master clock, I2S stereo 16-bit. Start with
  // SDPOUT muted and the microphone preamp and ADC powered down.
  const uint8_t regs[][2] = {
      {0, 0x1f},    {0, 0x00},    {1, 0x3f},    {2, 0},       {3, 0x10},
      {4, 0x10},    {5, 0},       {6, 3},       {7, 0},       {8, 0xff},
      {9, 0x0c},    {0x0a, 0x4c}, {0, 0x80},    {0x0d, 1},    {0x12, 0},
      {0x13, 0x10}, {0x37, 8},    {0x32, 0xa0}, {0x0e, 0x6a}, {0x14, 0x1a},
      {0x17, 0xbf}, {0x1c, 0x6a}};
  for (auto &reg : regs) {
    if (!writeCodec(reg[0], reg[1]))
      return false;
    delay(2);
  }
  return ready = true;
}

static micWake::Detector detector;
enum class MicState { Off, Listening, Stopping };
static MicState micState = MicState::Off;
static uint32_t micFailureAt;
static bool micFailed;
inline bool stopListening() {
  if (micState == MicState::Off)
    return true;
  // Attempt both even if the first write fails.
  bool muted = writeCodec(0x0a, 0x4c);
  bool poweredDown = writeCodec(0x0e, 0x6a);
  if (muted && poweredDown) {
    micState = MicState::Off;
    return true;
  }
  micState = MicState::Stopping;
  micFailed = true;
  micFailureAt = millis();
  return false;
}

inline bool pollMic(micWake::Level level) {
  // A codec fault must not monopolize the touch controller's I2C bus.
  if (micFailed && millis() - micFailureAt < 1000)
    return false;
  micFailed = false;
  if (!ready || level == micWake::Level::Off ||
      micState == MicState::Stopping) {
    stopListening();
    return false;
  }
  if (micState == MicState::Off) {
    detector = {};
    micState = MicState::Listening;
    if (!writeCodec(0x0e, 0x02) || !writeCodec(0x0a, 0x0c)) {
      stopListening();
      micFailed = true;
      micFailureAt = millis();
      return false;
    }
  }
  // Drain at most the six queued DMA buffers. Never wait for input or
  // starve touch and link polling. Settling covers stale data and pops.
  int16_t samples[2 * micWake::Detector::frames];
  for (int i = 0; i < 12; ++i) {
    size_t bytes = 0;
    if (i2s_read(I2S_NUM_0, samples, sizeof(samples), &bytes, 0) != ESP_OK ||
        bytes != sizeof(samples))
      break;
    if (detector.observe(samples, level)) {
      stopListening();
      return true;
    }
  }
  return false;
}

inline void powerDown() {
  enableAmplifier(false);
  if (!ready)
    return;
  stopListening();
  writeCodec(0x12, 0x02); // Power down the DAC.
  writeCodec(0x0d, 0xfc); // Disable analog bias and reference generators.
  writeCodec(0x01, 0x00); // Stop codec clocks.
  i2s_stop(I2S_NUM_0);
}
#endif
inline bool chime() {
  if (!ready || !volume)
    return false;
#ifndef BUDDY_DAC_SPEAKER
  // Re-arm after playback so the chime and its echo cannot wake Buddy.
  if (!stopListening())
    return false;
  enableAmplifier(true);
  delay(30);
#endif
  for (int note : {660, 990}) {
    int16_t samples[128];
    for (int i = 0; i < 1600; i += 64) {
      for (int j = 0; j < 64; j++) {
        float t = (i + j) / 16000.f;
        samples[2 * j] = samples[2 * j + 1] =
            int16_t(5000 * sin(2 * PI * note * t) * sin(10 * PI * t));
      }
#ifdef BUDDY_DAC_SPEAKER
      // Stream the same mono samples directly without a second DMA pool.
      const uint32_t start = micros();
      for (int j = 0; j < 64; ++j) {
        const uint8_t value = 128 + int32_t(samples[2 * j]) * volume / 25600;
        while (micros() - start < uint32_t(j) * 1000000 / 16000)
          delayMicroseconds(1);
        if (dac_output_voltage(speaker, value) != ESP_OK) {
          dac_output_voltage(speaker, 128);
          return false;
        }
      }
#else
      size_t sent = 0;
      if (i2s_write(I2S_NUM_0, samples, sizeof(samples), &sent,
                    pdMS_TO_TICKS(30)) != ESP_OK ||
          sent != sizeof(samples)) {
        enableAmplifier(false);
        return false;
      }
#endif
    }
  }
#ifdef BUDDY_DAC_SPEAKER
  return dac_output_voltage(speaker, 128) == ESP_OK;
#else
  delay(55);
  enableAmplifier(false);
  return true;
#endif
}
} // namespace sound
