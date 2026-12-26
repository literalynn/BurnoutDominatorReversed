// How the launcher looks: every colour, size and duration of the window, in CSS pixels and seconds. The page
// (tools/launcher.html) has the same ones at the top of its style sheet.
#pragma once

#include "raylib.h"

namespace launcher
{
    // Surfaces from the back to the front, then what is written on them. Red is for the one thing to press, for what is
    // on or chosen, and for what went wrong.
    constexpr Color kBack{10, 10, 11, 255}, kSide{14, 14, 16, 255}, kSurface{19, 19, 22, 255}, kRaised{29, 29, 33, 255},
        kHover{39, 39, 44, 255}, kTrack{49, 49, 55, 255}, kLine{32, 32, 36, 255}, kWell{10, 10, 11, 255}, kLog{7, 7, 8, 255},
        kText{240, 240, 242, 255}, kSoft{201, 201, 207, 255}, kMute{147, 147, 156, 255}, kFaint{94, 94, 103, 255},
        kRed{229, 32, 46, 255}, kRedHover{242, 56, 70, 255}, kNone{0, 0, 0, 0};

    constexpr float kSidebar = 212, kPage = 860; // the navigation, the most a page's content takes
    constexpr float kMargin = 32, kPad = 20;     // around a page's content, inside a card
    constexpr float kGap = 16, kNear = 8;        // between two blocks, between two controls
    constexpr float kControl = 38, kBig = 54;    // the height of a control, of the button to press
    constexpr float kCorner = 10, kCardCorner = 14;

    constexpr float kFast = 0.05f, kSmooth = 0.09f; // how long an eased value takes to do two thirds of its way
}
