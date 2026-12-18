#include "touch.h"

#include <Arduino.h>
#include <Wire.h>

#include "board.h"

namespace touch {

constexpr uint8_t ADDR = 0x38;
constexpr uint8_t REG_TD_STATUS = 0x02;
constexpr uint8_t REG_CHIP_ID = 0xA3;
constexpr uint8_t REG_POWER_MODE = 0xA5;
constexpr uint8_t POWER_HIBERNATE = 0x03;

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
  pinMode(PIN_TOUCH_INT, INPUT);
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

bool read(int16_t &x, int16_t &y) {
  // TD_STATUS, P1_XH, P1_XL, P1_YH, P1_YL
  uint8_t buf[5];
  if (!readRegs(REG_TD_STATUS, buf, sizeof(buf)))
    return false;
  uint8_t points = buf[0] & 0x0F;
  if (points == 0 || points > 2)
    return false;

  x = ((buf[1] & 0x0F) << 8) | buf[2];
  y = ((buf[3] & 0x0F) << 8) | buf[4];
  x = constrain(x, 0, SCREEN_W - 1);
  y = constrain(y, 0, SCREEN_H - 1);
  return true;
}

void sleep() {
  Wire.beginTransmission(ADDR);
  Wire.write(REG_POWER_MODE);
  Wire.write(POWER_HIBERNATE);
  Wire.endTransmission();
}

} // namespace touch
