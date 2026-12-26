#pragma once

class PS2Runtime;

namespace burnout {
// Wraps the game functions behind settings.ini smooth_crashes, detail_distance, bloom and
// motion_blur (F1 > Effects). See burnout_scene.cpp. Call once, after the generated functions and
// the overrides are registered.
void installScene(PS2Runtime& runtime);
} // namespace burnout
