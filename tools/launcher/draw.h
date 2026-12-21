// What the window draws with: its colours, the system's fonts, boxes and text. Sizes are in CSS pixels, as in
// tools/launcher.html; u() turns them into the screen's.
#pragma once

#include "raylib.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace launcher
{
    std::filesystem::path pathOf(const std::string &utf8);

    // The page's colours (tools/launcher.html).
    constexpr Color kBg{10, 10, 11, 255}, kSurface{17, 17, 19, 255}, kRaised{24, 24, 27, 255}, kLine{35, 35, 39, 255},
        kText{236, 236, 238, 255}, kMute{138, 138, 147, 255}, kRed{229, 32, 46, 255}, kRedHover{240, 48, 61, 255},
        kHover{32, 32, 36, 255}, kHoverLine{48, 48, 54, 255}, kTrack{42, 42, 48, 255}, kDone{58, 58, 65, 255},
        kLog{7, 7, 8, 255}, kLogText{201, 201, 207, 255}, kHint{85, 85, 93, 255}, kOff{93, 93, 102, 255}, kNone{0, 0, 0, 0};
    inline Color alpha(Color c, float a) { return Color{c.r, c.g, c.b, static_cast<unsigned char>(c.a * a)}; }

    extern float g_scale; // screen pixels per CSS pixel; loadFaces() after a change
    inline float u(float v) { return v * g_scale; }
    inline float hairline() { return std::max(1.0f, std::round(g_scale)); }

    // --- Fonts ------------------------------------------------------------------

    struct Face
    {
        Font font{};
        float size = 10, spacing = 0; // drawn at the size it was made for: crisp
        std::vector<float> advance;   // by codepoint
        bool own = false;
    };
    enum { fText, fBold, fSmall, fNote, fTiny, fHead, fName, fNameLight, fGo, fMono, fCount };
    const Face &F(int which);
    void loadFaces();

    int nextCodepoint(std::string_view s, size_t &i);
    size_t codepointsIn(std::string_view s);
    std::string utf8(int codepoint);
    std::string upper(std::string_view text); // the Latin letters the fonts are made with
    float advanceOf(const Face &f, int c);
    float measure(const Face &f, std::string_view s, float spacing = 0);

    // --- Drawing ----------------------------------------------------------------

    extern bool g_draw; // false while a card measures its content: nothing is drawn, nothing takes a click
    // Lays out without drawing for as long as it lives.
    struct Measuring
    {
        bool before = g_draw;
        Measuring() { g_draw = false; }
        ~Measuring() { g_draw = before; }
    };

    Rectangle snap(Rectangle r); // to whole pixels
    Rectangle overlap(Rectangle a, Rectangle b);
    void pushClip(Rectangle r);
    void popClip();
    const Rectangle *clip();           // the area drawing is limited to; null: the whole window
    bool visible(float y, float height);

    // A rounded box with a border inside its edge.
    void box(Rectangle r, float radius, Color border, Color fill, float thickness = 0);
    // Text on one line; `middle` is the middle of its line box. Returns where it ends.
    float print(const Face &f, std::string_view s, float x, float middle, Color color, float spacing = 0);
    // The lines `text` takes in `width`: it breaks at spaces, inside a word longer than a line, and at '\n'.
    std::vector<std::string_view> wrap(const Face &f, std::string_view text, float width);
    // Wrapped text from (x, top); returns its height.
    float paragraph(const Face &f, std::string_view text, float x, float top, float width, float lineHeight, Color color, bool center = false);

    // The changelog's Markdown, as far as it goes: **bold** and `code`.
    struct Run
    {
        std::string text;
        int style; // 0 plain, 1 bold, 2 code
    };
    std::vector<Run> runs(std::string_view line);
    float rich(const std::vector<Run> &list, int plainFace, int boldFace, float x, float top, float width, float lineHeight, Color plain, Color strong);
}
