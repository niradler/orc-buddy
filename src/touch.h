#pragma once

#include <stdint.h>

// Minimal FT6336U reader. Coordinates are in portrait (rotation 0) screen
// space.
namespace touch {

bool begin();
bool read(int16_t &x, int16_t &y);
void sleep();

} // namespace touch
