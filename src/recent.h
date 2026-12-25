#pragma once
#include <stdint.h>

enum class CacheWindow { Unknown, Open, MayBeCold };

inline CacheWindow cacheWindow(uint32_t now, uint32_t coldAfter) {
  if (!now || !coldAfter)
    return CacheWindow::Unknown;
  return now >= coldAfter ? CacheWindow::MayBeCold : CacheWindow::Open;
}

inline const char *cacheEvent(CacheWindow window, bool measured, bool hit) {
  if (window == CacheWindow::Open)
    return "In window";
  if (window == CacheWindow::MayBeCold)
    return "May be cold";
  if (!measured)
    return "";
  return hit ? "Cache hit" : "Cache miss";
}

inline int cachePercent(uint64_t cached, uint64_t total) {
  if (!total || cached > total)
    return -1;
  return int(100.0 * double(cached) / double(total) + 0.5);
}

struct RecentLayout {
  static constexpr int perPage = 5;
  bool wide;
  int top() const { return wide ? 36 : 62; }
  int step() const { return wide ? 30 : 40; }
  int pages(int count) const {
    return count ? (count + perPage - 1) / perPage : 1;
  }
  int rowAt(int x, int y, int page, int count) const {
    const int offset = y - top();
    if (x < 10 || x >= (wide ? 310 : 230) || offset < 0 ||
        offset >= step() * perPage || offset % step() >= step() - 2)
      return -1;
    int index = page * perPage + offset / step();
    return index < count ? index : -1;
  }
};
