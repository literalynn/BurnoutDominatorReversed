#pragma once

class PS2Runtime;

namespace burnout {
// What the game changes by a fixed amount a step or a frame goes as fast as on the console at a higher
// frame rate (runtime/vblank_rate.h). Without one, every wrapper only calls the original.
void installSteps(PS2Runtime& runtime);
} // namespace burnout
