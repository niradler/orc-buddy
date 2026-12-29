#pragma once
#include <stdint.h>

enum class LinkMode { Auto, Cable, Bluetooth, Wifi, Offline };
enum class Radio { Off, Bluetooth, Wifi };

struct ConnectionLayout {
  int half, first, step;
  explicit ConnectionLayout(bool wide)
      : half(wide ? 160 : 120), first(wide ? 45 : 64), step(wide ? 50 : 64) {}
  int x(int i) const { return i % 2 ? half + 3 : 10; }
  int y(int i) const { return first + i / 2 * step; }
  int width() const { return half - 13; }
  int hit(int px, int py) const {
    for (int i = 0; i < 6; ++i)
      if (px >= x(i) && px < x(i) + width() && py >= y(i) && py < y(i) + 41)
        return i;
    return -1;
  }
};

// Only an accepted snapshot claims USB. A cable or status probe alone must
// never strand a charging board without a wireless feed.
struct LinkPolicy {
  LinkMode mode = LinkMode::Auto;
  Radio radio = Radio::Off;
  uint32_t since = 0;
  bool hadFeed = false;
  bool usbAllowed() const {
    return mode == LinkMode::Auto || mode == LinkMode::Cable;
  }
  Radio next(uint32_t now, bool usbLive, bool radioLive, bool configured,
             bool locked) {
    if (radioLive)
      hadFeed = true;
    if (locked)
      return radio;
    if (mode == LinkMode::Offline || mode == LinkMode::Cable || usbLive)
      return Radio::Off;
    if (mode == LinkMode::Bluetooth || !configured)
      return Radio::Bluetooth;
    if (mode == LinkMode::Wifi)
      return Radio::Wifi;
    if (radioLive)
      return radio;
    if (radio == Radio::Off || hadFeed) {
      hadFeed = false;
      since = now;
      return Radio::Bluetooth;
    }
    if (now - since < (radio == Radio::Bluetooth ? 40000U : 55000U))
      return radio;
    return radio == Radio::Bluetooth ? Radio::Wifi : Radio::Bluetooth;
  }
  void started(Radio value, uint32_t now) {
    radio = value;
    since = now;
    hadFeed = false;
  }
};
