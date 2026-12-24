#pragma once

#include <stdint.h>

// Every driver returns portrait pixels. Layout applies the display rotation.
namespace touch {

bool begin();
bool read(int16_t &x, int16_t &y);

} // namespace touch
