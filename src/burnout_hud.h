#pragma once

#include <cstdint>

class PS2Runtime;

namespace burnout {
// The race's display and the menus' texts in their own proportions on a 16:9 screen (settings.ini: stretched_hud).
void installHud(PS2Runtime& runtime);
} // namespace burnout
