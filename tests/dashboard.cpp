#include "../src/appearance.h"
#include "../src/idle.h"
#include "../src/recent.h"
#include "../src/switch.h"
#include <cassert>
#include <cstring>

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
  assert(!idle.canSleep(120000, 1, 0));
  assert(!idle.canSleep(120000, 0, 1));
  assert(idle.canSleep(120001, 1, 1));
  assert(idle.canSleep(120000, UINT32_MAX - 3, UINT32_MAX - 5));
}
