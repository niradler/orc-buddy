#pragma once
#include <stdint.h>

namespace ota {
constexpr uint32_t approvalSeconds = 180;
constexpr uint32_t approvalMs = approvalSeconds * 1000;

inline uint32_t secondsLeft(uint32_t now, uint32_t started) {
  const uint32_t elapsed = now - started;
  return elapsed >= approvalMs ? 0 : approvalSeconds - elapsed / 1000;
}
} // namespace ota
