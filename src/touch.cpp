#include "touch.h"
#include "board.h"

#include <Arduino.h>
#include <Wire.h>

#include <driver/rtc_io.h>
#include <esp_sleep.h>

namespace touch {

constexpr uint8_t ADDR = 0x38;
constexpr uint8_t REG_TD_STATUS = 0x02;
constexpr uint8_t REG_CHIP_ID = 0xA3;
constexpr uint8_t REG_G_MODE = 0xA4;
static bool waitForRelease;

static bool readRegs(uint8_t reg, uint8_t *buf, size_t len) {
  Wire.beginTransmission(ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0)
    return false;
  if (Wire.requestFrom(ADDR, len) != len)
    return false;
  for (size_t i = 0; i < len; i++)
    buf[i] = Wire.read();
  return true;
}

bool begin() {
  waitForRelease = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1;
  if (waitForRelease) {
    rtc_gpio_deinit(gpio_num_t(PIN_TOUCH_INT));
    rtc_gpio_deinit(gpio_num_t(PIN_BOOT));
  }
  pinMode(PIN_BOOT, INPUT_PULLUP);
  pinMode(PIN_TOUCH_INT, INPUT_PULLUP);
  pinMode(PIN_TOUCH_RST, OUTPUT);
  digitalWrite(PIN_TOUCH_RST, LOW);
  delay(10);
  digitalWrite(PIN_TOUCH_RST, HIGH);
  delay(300);

  Wire.begin(PIN_TOUCH_SDA, PIN_TOUCH_SCL, 400000);
  uint8_t id = 0;
  if (!readRegs(REG_CHIP_ID, &id, 1)) {
    Serial.println("[touch] FT6336U not responding");
    return false;
  }
  Serial.printf("[touch] FT6336U chip id 0x%02X\n", id);
  return true;
}

bool armWake() {
  // Leave the FT6336U running. Its active-low interrupt and the BOOT
  // button can each wake the S3 without an I2C transaction from the CPU.
  Wire.beginTransmission(ADDR);
  Wire.write(REG_G_MODE);
  Wire.write(uint8_t(1));
  uint8_t mode, points;
  if (Wire.endTransmission() || !readRegs(REG_G_MODE, &mode, 1) || mode != 1 ||
      !readRegs(REG_TD_STATUS, &points, 1) || (points & 0x0f))
    return false;
  // The release that selected Sleep can still be pulsing INT low.
  for (int i = 0; i < 30 && !digitalRead(PIN_TOUCH_INT); ++i)
    delay(1);
  if (!digitalRead(PIN_TOUCH_INT) || !digitalRead(PIN_BOOT))
    return false;
  for (const int pin : {PIN_TOUCH_INT, PIN_BOOT}) {
    auto gpio = gpio_num_t(pin);
    if (rtc_gpio_pullup_en(gpio) != ESP_OK ||
        rtc_gpio_pulldown_dis(gpio) != ESP_OK)
      return false;
  }
  constexpr uint64_t sources = (1ULL << PIN_TOUCH_INT) | (1ULL << PIN_BOOT);
  return esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON) ==
             ESP_OK &&
         esp_sleep_enable_ext1_wakeup(sources, ESP_EXT1_WAKEUP_ANY_LOW) ==
             ESP_OK;
}

bool read(int16_t &x, int16_t &y) {
  // TD_STATUS, P1_XH, P1_XL, P1_YH, P1_YL
  uint8_t buf[5];
  if (!readRegs(REG_TD_STATUS, buf, sizeof(buf)))
    return false;
  uint8_t points = buf[0] & 0x0F;
  if (waitForRelease) {
    if (!points)
      waitForRelease = false;
    return false;
  }
  if (points == 0 || points > 2)
    return false;

  x = ((buf[1] & 0x0F) << 8) | buf[2];
  y = ((buf[3] & 0x0F) << 8) | buf[4];
  x = constrain(x, 0, SCREEN_W - 1);
  y = constrain(y, 0, SCREEN_H - 1);
  return true;
}

} // namespace touch
