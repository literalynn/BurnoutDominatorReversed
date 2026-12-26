#pragma once

class PS2Runtime;

namespace burnout {
// Wraps the game's accelerator and brake for settings.ini analog_triggers. See burnout_pedals.cpp.
// Call once, after the generated functions and the overrides are registered.
void installPedals(PS2Runtime& runtime);
} // namespace burnout
