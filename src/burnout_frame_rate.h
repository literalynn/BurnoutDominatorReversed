#pragma once

#include <cstdint>

class PS2Runtime;

namespace burnout {
// Wraps the game functions that set or assume its step rate (60 or 50 a second), so that it runs
// at the runtime's VBlank rate (runtime/vblank_rate.h) when one is set. Without one they only
// call the original.
void installFrameRate(PS2Runtime& runtime);

// refresh_rate = unlimited: the VBlank rate for the next races, somewhat above what the host could draw in the last ones
// (60, the console's, for a host whose menus would be slow at 120).
uint32_t unlimitedRate(double race, double menu, uint32_t current);
double raceCapacity(); // frames a second the host could draw in a race; 0: not measured
double menuCapacity(); // the same in the front end
} // namespace burnout
