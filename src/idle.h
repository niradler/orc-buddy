#pragma once
#include <stdint.h>

struct IdlePolicy {
  static constexpr uint32_t quietMs = 20 * 60 * 1000;
  static constexpr uint32_t sleepMs = 60 * 60 * 1000;
  uint32_t quietSince = 0;
  bool busy = false;
  void observeUsb(uint32_t now, bool host) {
    if (host)
      quietSince = now;
  }
  void observe(uint32_t now, bool work, uint32_t stamp, uint32_t latest) {
    if (work || busy)
      quietSince = now;
    busy = work;
    if (latest) {
      uint32_t age = stamp >= latest ? stamp - latest : 0;
      if (age < sleepMs / 1000 && age * 1000 < now - quietSince)
        quietSince = now - age * 1000;
    }
  }
  bool canAnimate(uint32_t now, uint32_t touch) const {
    return !busy && now - quietSince >= quietMs && now - touch >= quietMs;
  }
  bool canSleep(uint32_t now, uint32_t touch) const {
    return !busy && now - quietSince >= sleepMs && now - touch >= sleepMs;
  }
};
