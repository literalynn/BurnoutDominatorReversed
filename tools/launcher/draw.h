// What the window draws with: the system's fonts, text, boxes and icons. Sizes are in CSS pixels, as in
// tools/launcher.html; u() turns them into the screen's.
#pragma once

#include "theme.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace launcher
{
    std::filesystem::path pathOf(const std::string &utf8);

    extern float g_scale; // screen pixels per CSS pixel; loadFaces() after a change
    inline float u(float v) { return v * g_scale; }
    inline float hairline() { return std::max(1.0f, std::round(g_scale)); }

    inline Color alpha(Color c, float a) { return Color{c.r, c.g, c.b, static_cast<unsigned char>(c.a * std::clamp(a, 0.0f, 1.0f))}; }
    Color mix(Color from, Color to, float t);

    // --- Text -------------------------------------------------------------------

    // A font at one size. Each glyph is made when it is first needed, at three positions a third of a pixel apart, so that
    // letters keep the distances the font gives them.
    struct Face
    {
        struct Glyph
        {
            Texture2D atlas{};
            Rectangle source[3]{};
            Vector2 offset[3]{};
            float advance = 0;
        };
        mutable std::unordered_map<int, Glyph> glyphs; // by codepoint
        int font = 0, baseline = 0;
        float em = 0, size = 10, zoom = 1; // the CSS font-size, the height of a line's letters, what a glyph is enlarged by
        bool own = false;                  // of a font of the system, not raylib's
    };
    enum FaceName { fText, fBold, fSmall, fTitle, fHero, fMono, fCount };
    const Face &F(FaceName which);
    void loadFaces();

    int nextCodepoint(std::string_view s, size_t &i);
    size_t codepointsIn(std::string_view s);
    std::string utf8(int codepoint);
    float advanceOf(const Face &f, int c);
    float measure(const Face &f, std::string_view s);

    // Text on one line; `middle` is the middle of its line box. Returns where it ends.
    float print(const Face &f, std::string_view s, float x, float middle, Color color);
    // The same, cut with "..." where it would pass `width`.
    float printCut(const Face &f, std::string_view s, float x, float middle, float width, Color color);
    // The lines `text` takes in `width`: it breaks at spaces, between Japanese characters, inside a word longer than a
    // line, and at '\n'.
    std::vector<std::string_view> wrap(const Face &f, std::string_view text, float width);
    float lineHeight(const Face &f);
    // Wrapped text from (x, top); returns its height.
    float paragraph(const Face &f, std::string_view text, float x, float top, float width, Color color, bool center = false);

    // The changelog's Markdown, as far as it goes: **bold** and `code`.
    struct Run
    {
        enum Style { Plain, Bold, Code } style;
        std::string text;
    };
    std::vector<Run> runs(std::string_view line);
    float rich(const std::vector<Run> &list, FaceName face, float x, float top, float width, Color plain, Color strong);

    // --- Shapes -----------------------------------------------------------------

    extern bool g_draw;  // false while something measures its content: nothing is drawn, nothing takes a click
    extern float g_fade; // the opacity of what is drawn: a page that comes in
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
    const Rectangle *clip(); // the area drawing is limited to; null: the whole window
    bool visible(float y, float height);

    void box(Rectangle r, float radius, Color fill);
    void outline(Rectangle r, float radius, Color line, float thickness = 0); // inside its edge
    void rule(float x, float y, float width);                                 // a thin line between two things
    void bar(Rectangle r, float done);                                        // how far something is, 0 to 1; less than 0: not known
    void disc(Vector2 centre, float radius, Color color);
    void ring(Vector2 centre, float radius, float thickness, Color color);

    enum Icon { iNone, iPlay, iSettings, iMods, iUpdates, iConsole, iPlus, iFolder, iStop, iCheck, iAlert, iDown, iCross };
    void icon(Icon which, Vector2 centre, Color color, float size = 20);
}
