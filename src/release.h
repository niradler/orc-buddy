#pragma once
#include <stdint.h>

namespace firmware {
// Increase for each new stable release. Never reuse a published number.
#define BUDDY_RELEASE 1
#define BUDDY_STRING_IMPL(x) #x
#define BUDDY_STRING(x) BUDDY_STRING_IMPL(x)
constexpr uint32_t number = BUDDY_RELEASE;
constexpr char id[] =
    "ORC-BUDDY/" BUDDY_BOARD "/stable/" BUDDY_STRING(BUDDY_RELEASE);
constexpr char publicKey[] =
#include "release_key.inc"
    ;
#ifdef BUDDY_BENCH
constexpr bool configured = false;
#else
constexpr bool configured = sizeof(publicKey) > 1;
#endif

inline bool newer(uint32_t candidate, uint32_t attempted) {
  return candidate > number && candidate > attempted;
}

inline bool hasPower(bool usb, int batteryMv) {
  return usb || (batteryMv >= 3750 && batteryMv <= 4350);
}

inline bool idleHome(uint32_t now, uint32_t touched, uint32_t received,
                     bool busy) {
  return !busy && now - touched >= 60000 && now - received < 30000;
}
} // namespace firmware
