#include "../src/appearance.h"
#include "../src/idle.h"
#include "../src/link_policy.h"
#include "../src/mic_wake.h"
#include "../src/ota_timing.h"
#include "../src/recent.h"
#define BUDDY_BOARD "fnk0104b"
#include "../src/release.h"
#include "../src/settings.h"
#include "../src/switch.h"
#include <cassert>
#include <cstring>
#include <initializer_list>

void checkSettings(bool wide, bool hasMic) {
  const auto m = settingsLayout(wide, hasMic);
  const int width = wide ? 320 : 240;
  const int height = wide ? 240 : 320;
  const appearance::Rect controls[] = {m.back,    m.rotate,     m.invert,
                                       m.dimmer,  m.brighter,   m.sleep,
                                       m.pairing, m.appearance, m.mic};
  assert(m.mic.contains(width - 11, m.rotate.y) == hasMic);
  assert(m.rotate.contains(width - 11, m.rotate.y) == !hasMic);
  for (const auto &r : controls) {
    if (!r.width)
      continue;
    assert(r.x >= 0 && r.x + r.width <= width);
    assert(r.y >= 0 && r.y + 41 <= height);
    assert(r.contains(r.x, r.y) && r.contains(r.x + r.width - 1, r.y + 40));
    assert(!r.contains(r.x + r.width, r.y) && !r.contains(r.x, r.y + 41));
    for (const auto &s : controls)
      if (&r != &s && s.width)
        assert(r.x + r.width <= s.x || s.x + s.width <= r.x ||
               r.y + 41 <= s.y || s.y + 41 <= r.y);
  }
}

void checkMicWake() {
  using namespace micWake;
  assert(fromSaved(4) == Level::Off && fromSaved(255) == Level::Off);
  assert(next(Level::Off) == Level::Low && next(Level::Low) == Level::Medium);
  assert(next(Level::Medium) == Level::High && next(Level::High) == Level::Off);
  Detector detector;
  auto block = [&](Level level, int amplitude, int slot) {
    int16_t samples[2 * Detector::frames] = {};
    for (int i = 0; i < Detector::frames; ++i)
      samples[2 * i + slot] = 500 + (i % 2 ? amplitude : -amplitude);
    return detector.observe(samples, level);
  };
  auto arm = [&](Level level, int background) {
    detector = {};
    for (int i = 0; i < 64; ++i)
      assert(!block(level, 30000, 0)); // Start-up transient or chime tail.
    for (int i = 0; i < 128; ++i)
      assert(!block(level, background, 0));
  };
  for (int i = 0; i <= 3; ++i) {
    Level level = fromSaved(i);
    for (int slot = 0; slot <= 1; ++slot) {
      for (int sound : {200, 500, 1200}) {
        arm(level, 0);
        assert(!block(level, sound, slot));
        assert(
            block(level, sound, slot) ==
            (i >= 3 || (i >= 2 && sound >= 500) || (i >= 1 && sound >= 1200)));
      }
    }
  }
  arm(Level::High, 600);
  assert(!block(Level::High, 800, 0) && !block(Level::High, 800, 0));
  assert(!block(Level::High, 10000, 0) && !block(Level::High, 0, 0));
  assert(!block(Level::High, 3000, 0) && block(Level::High, 3000, 0));
}

void checkRecentLayout(bool wide) {
  RecentLayout list{wide};
  int right = wide ? 310 : 230;
  int nav = wide ? 189 : 269;
  assert(list.pages(0) == 1 && list.pages(15) == 3 && list.pages(16) == 4);
  assert(list.rowAt(20, list.top() - 1, 0, 15) == -1);
  assert(list.rowAt(20, nav, 0, 15) == -1);
  for (int i = 0; i < 15; ++i) {
    int top = list.top() + i % 5 * list.step();
    int page = i / 5;
    assert(list.rowAt(10, top, page, 15) == i);
    assert(list.rowAt(right - 1, top + list.step() - 3, page, 15) == i);
    assert(list.rowAt(right, top, page, 15) == -1);
    assert(list.rowAt(9, top, page, 15) == -1);
    assert(list.rowAt(20, top + list.step() - 2, page, 15) == -1);
  }
  assert(list.rowAt(20, list.top(), 3, 16) == 15);
  assert(list.rowAt(20, list.top() + list.step(), 3, 16) == -1);
}

void checkAppearance() {
  using namespace appearance;
  Theme selection = Theme::Follow;
  assert(!parse("unknown", selection) && !parse(nullptr, selection));
  assert(resolve(selection, nullptr) == Theme::Charcoal);
  assert(resolve(selection, "dark") == Theme::Charcoal);
  assert(resolve(selection, "light") == Theme::Light);
  assert(resolve(selection, "bad") == Theme::Charcoal);
  for (int i = 0; i < count; ++i) {
    assert(parse(key(Theme(i)), selection) && selection == Theme(i));
    if (i) {
      assert(resolve(selection, "light") == selection);
      assert(resolve(selection, "dark") == selection);
      auto p = palette(selection);
      assert(p.foreground != p.bg && p.panel != p.bg &&
             p.progress != p.divider);
      assert(p.onAccent != p.warning && p.onAccent != p.success &&
             p.onAccent != p.error);
    }
    for (int wide = 0; wide <= 1; ++wide) {
      auto r = option(wide, i);
      assert(r.y > 46 && r.y + 41 <= (wide ? 240 : 320));
      assert(r.contains(10, r.y) && r.contains(r.x + r.width - 1, r.y + 40));
      assert(!r.contains(9, r.y) && !r.contains(10, r.y + 41));
      if (i)
        assert(!option(wide, i - 1).contains(10, r.y));
    }
  }
  assert(palette(Theme::Black).bg == 0);
  assert(palette(Theme::Light).foreground == rgb565(0x25262a));
}

int main() {
  for (bool wide : {false, true}) {
    ConnectionLayout m(wide);
    for (int i = 0; i < 6; ++i) {
      assert(m.hit(m.x(i), m.y(i)) == i);
      assert(m.hit(m.x(i) + m.width() - 1, m.y(i) + 40) == i);
      assert(m.hit(m.x(i) + m.width(), m.y(i)) == -1);
      assert(m.hit(m.x(i), m.y(i) + 41) == -1);
      assert(m.y(i) + 41 < (wide ? 240 : 320));
    }
  }
  LinkPolicy links;
  assert(links.next(0, false, false, true, false) == Radio::Bluetooth);
  links.started(Radio::Bluetooth, 0);
  assert(links.next(39999, false, false, true, false) == Radio::Bluetooth);
  assert(links.next(40000, false, false, true, true) == Radio::Bluetooth);
  assert(links.next(40000, false, false, true, false) == Radio::Wifi);
  links.started(Radio::Wifi, 40000);
  assert(links.next(400000, false, true, true, false) == Radio::Wifi);
  assert(links.next(500000, false, true, true, false) == Radio::Wifi);
  assert(links.next(500001, false, false, true, false) == Radio::Bluetooth);
  assert(links.next(500002, true, true, true, false) == Radio::Off);
  links.started(Radio::Off, 500002);
  assert(links.next(500003, false, false, true, false) == Radio::Bluetooth);
  links.started(Radio::Bluetooth, 0xfffffff0U);
  assert(links.next(100, false, false, true, false) == Radio::Bluetooth);
  assert(links.next(50000, false, false, false, false) == Radio::Bluetooth);
  links.mode = LinkMode::Offline;
  assert(!links.usbAllowed());
  assert(links.next(0, false, true, true, false) == Radio::Off);
  links.mode = LinkMode::Wifi;
  assert(links.next(0, false, false, true, false) == Radio::Wifi);
  assert(!firmware::newer(firmware::number, 0));
  assert(!firmware::newer(firmware::number + 1, firmware::number + 1));
  assert(!firmware::newer(firmware::number + 1, firmware::number + 2));
  assert(firmware::newer(firmware::number + 2, firmware::number + 1));
  assert(firmware::hasPower(true, 0));
  assert(!firmware::hasPower(false, 3749));
  assert(firmware::hasPower(false, 3750));
  assert(!firmware::hasPower(false, 4351));
  assert(!firmware::idleHome(59999, 0, 59000, false));
  assert(firmware::idleHome(60000, 0, 59000, false));
  assert(!firmware::idleHome(60000, 0, 59000, true));
  assert(!firmware::idleHome(60000, 0, 30000, false));
  assert(firmware::idleHome(59999, UINT32_MAX, 59999, false));
  for (uint32_t start : {0U, 5000U, UINT32_MAX - 100U}) {
    assert(ota::secondsLeft(start, start) == 180);
    assert(ota::secondsLeft(start + 60000, start) == 120);
    assert(ota::secondsLeft(start + 179999, start) == 1);
    assert(ota::secondsLeft(start + 180000, start) == 0);
    assert(ota::secondsLeft(start + 180001, start) == 0);
  }
  checkMicWake();
  checkSettings(false, false);
  checkSettings(true, false);
  checkSettings(false, true);
  checkSettings(true, true);
  checkAppearance();
  assert(
      !std::strcmp(cacheEvent(CacheWindow::Unknown, true, true), "Cache hit"));
  assert(!std::strcmp(cacheEvent(CacheWindow::Unknown, true, false),
                      "Cache miss"));
  assert(!std::strcmp(cacheEvent(CacheWindow::Unknown, false, false), ""));
  assert(!std::strcmp(cacheEvent(CacheWindow::MayBeCold, true, true),
                      "May be cold"));
  assert(!std::strcmp(cacheEvent(CacheWindow::Open, true, false), "In window"));
  assert(cacheWindow(100, 0) == CacheWindow::Unknown);
  assert(cacheWindow(0, 100) == CacheWindow::Unknown);
  assert(cacheWindow(99, 100) == CacheWindow::Open);
  assert(cacheWindow(100, 100) == CacheWindow::MayBeCold);
  assert(cacheWindow(101, 100) == CacheWindow::MayBeCold);
  assert(cachePercent(0, 0) == -1);
  assert(cachePercent(1, 0) == -1);
  assert(cachePercent(2, 1) == -1);
  assert(cachePercent(0, 100) == 0);
  assert(cachePercent(900, 1200) == 75);
  assert(cachePercent(55043536, 55731585) == 99);
  assert(cachePercent(5000000000ULL, 10000000000ULL) == 50);
  checkRecentLayout(true);
  checkRecentLayout(false);
  FeedSelection selection;
  assert(selection.accepts(0, -1, false));
  assert(!selection.accepts(1, 0, false));
  selection.select(1, 0);
  assert(selection.accepts(0, 0, true));
  assert(!selection.accepts(2, 0, false));
  assert(!selection.accepts(2, -1, false));
  assert(!selection.accepts(1, 0, true));
  selection.commit(0);
  assert(selection.target == 1 && selection.accepts(1, 0, false));
  selection.commit(1);
  assert(selection.target == -1 && !selection.accepts(0, 1, false));
  selection.select(3, 1);
  selection.select(3, 1);
  assert(selection.target == -1);
  selection.select(2, 1);
  selection.forget(2);
  assert(selection.target == -1);

  IdlePolicy idle;
  assert(!idle.canAnimate(1199999, 0));
  assert(idle.canAnimate(1200000, 0));
  assert(!idle.canAnimate(1200000, 5));
  idle.observe(1300000, true, 2000, 0);
  assert(!idle.canAnimate(3000000, 0));
  idle.observe(3000000, false, 3600, 3500);
  assert(!idle.canAnimate(4199999, 0));
  assert(idle.canAnimate(4200000, 0));
  idle.observe(4200000, false, 4800, 4795);
  assert(!idle.canAnimate(4200000, 0));
  assert(idle.canAnimate(5395000, 0));
  IdlePolicy power;
  assert(!power.canSleep(120000, 0));
  assert(power.canAnimate(1200000, 0) && !power.canSleep(1200000, 0));
  assert(!power.canSleep(3599999, 0));
  assert(power.canSleep(3600000, 0));
  assert(!power.canSleep(3600000, 1));
  power.observe(3600000, false, 5000, 3200); // Notification 30 minutes ago.
  assert(power.canAnimate(3600000, 0) && !power.canSleep(3600000, 0));
  assert(power.canSleep(5400000, 0));
  power.observe(5400000, true, 0, 0);
  assert(!power.canSleep(9600000, 0));
  power.observe(9600000, false, 0, 0);
  assert(!power.canSleep(13199999, 0));
  assert(power.canSleep(13200000, 0));

  IdlePolicy usb;
  assert(usb.canAnimate(1200000, 0));
  for (uint32_t now : {1200000U, 3600000U, 7200000U}) {
    usb.observeUsb(now, true);
    assert(!usb.canAnimate(now, 0) && !usb.canSleep(now, 0));
  }
  usb.observeUsb(7200001, false);
  assert(!usb.canAnimate(8399999, 0) && usb.canAnimate(8400000, 0));
  assert(!usb.canSleep(10799999, 0) && usb.canSleep(10800000, 0));
  usb.observeUsb(UINT32_MAX - 5, true);
  assert(!usb.canAnimate(100, UINT32_MAX - 3));
  assert(usb.canSleep(3600000, UINT32_MAX - 3));
}
