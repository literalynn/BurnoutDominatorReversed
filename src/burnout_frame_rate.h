#pragma once

#include <cstdint>

class PS2Runtime;

namespace burnout {
// Wraps the game functions that set or assume its step rate (60 or 50 a second), so that it runs
// at the runtime's VBlank rate (runtime/vblank_rate.h) when one is set. Without one they only
// call the original.
void installFrameRate(PS2Runtime& runtime);

// refresh_rate = unlimited: the VBlank rate for the next races, somewhat above what the host could draw in the last ones.
double raceCapacity(); // frames a second it could draw in a race, guessed from the menus before the first; 0: not measured
uint32_t unlimitedRate(double capacity, uint32_t current);
} // namespace burnout
