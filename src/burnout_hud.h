#pragma once

#include <cstdint>

class PS2Runtime;

namespace burnout {
// The race's display in its own proportions on a 16:9 screen (settings.ini: stretched_hud).
void installHud(PS2Runtime& runtime);
} // namespace burnout
