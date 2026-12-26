// What moves in the window: values that go to their target over a few frames instead of jumping there. A window that
// waits for events draws nothing between two of them, so whatever moves asks for its next frame.
#pragma once

#include "theme.h"

#include <string>

namespace launcher
{
    extern bool g_still; // the player asked the system for no animations

    float ease(const std::string &key, float target, float time = kFast); // `key` starts at its first target
    void jump(const std::string &key, float value);                       // and goes on from there
    void again(int milliseconds);                                         // the next frame is due then at the latest

    void beginMotion();
    int endMotion(); // forgets what this frame did not draw; the milliseconds until the next frame, 0 when none is due
}
