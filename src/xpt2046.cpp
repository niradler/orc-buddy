#include "board.h"
#include "touch.h"
#include <Arduino.h>
#include <SPI.h>
#include <XPT2046_Touchscreen.h>

namespace touch {
namespace {
SPIClass bus(VSPI); // LCD uses HSPI
XPT2046_Touchscreen controller(PIN_TOUCH_CS);

int16_t pixel(int raw, int length) {
  return constrain(map(raw, 200, 3800, 0, length - 1), 0, length - 1);
}
} // namespace

bool begin() {
  pinMode(PIN_TOUCH_INT, INPUT);
  bus.begin(PIN_TOUCH_CLK, PIN_TOUCH_MISO, PIN_TOUCH_MOSI, PIN_TOUCH_CS);
  if (!controller.begin(bus))
    return false;
  controller.setRotation(0);
  return true;
}

bool read(int16_t &x, int16_t &y) {
  if (digitalRead(PIN_TOUCH_INT) || !controller.touched())
    return false;
  TS_Point point = controller.getPoint();
  if (!point.z)
    return false;
  x = pixel(point.x, SCREEN_W);
  y = pixel(point.y, SCREEN_H);
  return true;
}
} // namespace touch
