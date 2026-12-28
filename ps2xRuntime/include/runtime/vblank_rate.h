#pragma once

#include <algorithm>
#include <cstdint>

namespace ps2x
{
    // VBlanks a second for a game run faster than the console, 0 for the console's 60 (NTSC) or
    // 50 (PAL). Set when the game sets its frame rate (Burnout: src/burnout_main.cpp, after the
    // boot); save states record it and set it back.
    void setVBlankRate(uint32_t perSecond);
    uint32_t vblankRate();

    // The frame that starts runs `steps` simulation steps where one in time runs `asked`: the host was late, not
    // the EE, so its work is charged as that of a frame in time. Eight steps took more than a VBlank, and the frame
    // was shown a VBlank late, its picture before it twice.
    void setFrameSteps(uint32_t steps, uint32_t asked);

    // How often a second of its time the game's pad driver reads the pad: once a frame, and 240
    // times at least, since the IOP's fields are not in step with the EE's and a press could wait
    // a whole one. A USB pad reports 1,000 times a second at most.
    inline uint32_t padReadRate()
    {
        return std::clamp(vblankRate(), 240u, 1000u);
    }
}
