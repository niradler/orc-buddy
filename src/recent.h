#pragma once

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
