#include "draw.h"

#include "motion.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <system_error>
#include <utility>

namespace launcher
{
    namespace fs = std::filesystem;

    fs::path pathOf(const std::string &utf8)
    {
        return fs::path(std::u8string_view(reinterpret_cast<const char8_t *>(utf8.data()), utf8.size()));
    }

    float g_scale = 1, g_fade = 1;
    bool g_draw = true;

    namespace
    {
        Face g_faces[fCount];
        std::vector<Rectangle> g_clips;

        Color shade(Color c) { return g_fade < 1 ? alpha(c, g_fade) : c; }
    }
    const Face &F(FaceName which) { return g_faces[which]; }

    Color mix(Color from, Color to, float t)
    {
        if (!from.a || !to.a) // from or to nothing: the other colour, fading
            return alpha(from.a ? from : to, from.a ? 1 - t : t);
        return ColorLerp(from, to, t);
    }

    namespace
    {
        struct FontFile
        {
            std::vector<unsigned char> data;
            float ascent = 0, descent = 0, units = 1;
        };

        // A TrueType or OpenType font, the `face`th of a collection, with the metrics stb_truetype sizes glyphs by.
        FontFile readFont(const std::string &path, size_t face)
        {
            FontFile file;
            std::error_code error;
            const auto bytes = fs::file_size(pathOf(path), error);
            if (error)
                return file;
            std::vector<unsigned char> data(static_cast<size_t>(bytes));
            std::ifstream(pathOf(path), std::ios::binary).read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()));
            const auto u16 = [&](size_t at) { return at + 2 <= data.size() ? unsigned(data[at] << 8 | data[at + 1]) : 0u; };
            const auto u32 = [&](size_t at) { return size_t(u16(at)) << 16 | u16(at + 2); };
            if (u32(0) == 0x74746366) // "ttcf"
            {
                // raylib reads the font whose table directory is first. The directory's offsets are the file's own: it can move.
                const size_t directory = u32(12 + 4 * face), size = 12 + 16 * u16(directory + 4);
                if (face >= u32(8) || directory + size > data.size())
                    return file;
                std::memmove(data.data(), &data[directory], size);
            }
            size_t head = 0, hhea = 0;
            bool outlines = false; // stb_truetype does not read a variable font's CFF2
            for (unsigned i = 0, count = u16(4); i < count && 12 + 16 * (i + 1) <= data.size(); ++i)
            {
                const std::string_view tag(reinterpret_cast<const char *>(&data[12 + 16 * i]), 4);
                if (tag == "head")
                    head = u32(12 + 16 * i + 8);
                else if (tag == "hhea")
                    hhea = u32(12 + 16 * i + 8);
                else if (tag == "glyf" || tag == "CFF ")
                    outlines = true;
            }
            if (!head || !hhea || !outlines || !u16(head + 18))
                return file;
            file.units = float(u16(head + 18));
            file.ascent = float(int16_t(u16(hhea + 4)));
            file.descent = float(int16_t(u16(hhea + 6)));
            file.data = std::move(data);
            return file;
        }

#ifndef _WIN32
        std::string run(const std::string &command)
        {
            std::string out;
            if (FILE *pipe = popen(command.c_str(), "r"))
            {
                char block[512];
                for (size_t n; (n = fread(block, 1, sizeof(block), pipe)) > 0;)
                    out.append(block, n);
                pclose(pipe);
            }
            return out;
        }
#endif

        // The system's fonts. The symbols are ✕ ○ □ △, when the text font lacks them.
        enum SystemFont { sText, sBold, sMono, sSymbols, sJapanese, sJapaneseBold, sCount };

        FontFile findFont(int which)
        {
            std::vector<std::pair<std::string, size_t>> files; // with the font's place in a collection
#ifdef _WIN32
            const char *windows = std::getenv("WINDIR");
            const std::string folder = std::string(windows ? windows : "C:\\Windows") + "\\Fonts\\";
            static const std::pair<const char *, size_t> names[] = {{"segoeui.ttf", 0}, {"seguisb.ttf", 0}, {"consola.ttf", 0}, {"seguisym.ttf", 0},
                                                                    {"YuGothM.ttc", 1}, {"YuGothB.ttc", 2}}; // Yu Gothic UI, regular and semibold
            files.emplace_back(folder + names[which].first, names[which].second);
            if (which >= sJapanese)
                files.emplace_back(folder + "msgothic.ttc", 1); // MS UI Gothic
#elif defined(__APPLE__)
            static const char *const names[] = {"Arial.ttf", "Arial Bold.ttf", "Courier New.ttf", "Arial Unicode.ttf", "ヒラギノ角ゴシック W3.ttc", "ヒラギノ角ゴシック W6.ttc"};
            for (const char *folder : {"/System/Library/Fonts/Supplemental/", "/Library/Fonts/", "/System/Library/Fonts/"})
                files.emplace_back(std::string(folder) + names[which], 0);
#else
            static const char *const patterns[] = {"sans-serif", "sans-serif:bold", "monospace", "sans-serif:charset=2715",
                                                   "-a sans-serif:lang=ja", "-a sans-serif:bold:lang=ja"}; // every font, the best first: Fedora's best is a CFF2 one
            std::istringstream found(run(std::string("fc-match -f '%{index} %{file}\n' ") + patterns[which] + " 2>/dev/null"));
            size_t face = 0;
            for (std::string path; found >> face && std::getline(found >> std::ws, path);)
                if (std::none_of(files.begin(), files.end(), [&](const auto &file) { return file.first == path; }))
                    files.emplace_back(path, face & 0xFFFF); // the rest is a variable font's style
            static const char *const names[] = {"DejaVuSans.ttf", "DejaVuSans-Bold.ttf", "DejaVuSansMono.ttf"};
            for (const char *folder : {"/usr/share/fonts/truetype/dejavu/", "/usr/share/fonts/TTF/", "/usr/share/fonts/dejavu-sans-fonts/",
                                       "/usr/share/fonts/dejavu/", "/usr/share/fonts/dejavu-sans-mono-fonts/"})
                files.emplace_back(std::string(folder) + names[which < sSymbols ? which : sText], 0);
#endif
            for (const auto &[path, face] : files)
                if (FontFile file = readFont(path, face); !file.data.empty())
                    return file;
            return {};
        }

        // Read when a character first needs it: the Japanese ones are 14 MB each.
        const FontFile &fontFile(int which)
        {
            static std::optional<FontFile> files[sCount];
            if (!files[which])
                files[which] = findFont(which);
            return *files[which];
        }

        // --- The glyphs ---

        constexpr int kFine = 3; // glyphs are made this much larger, then averaged down at each third of a pixel

        // stb_truetype sizes the ascent-to-descent height; CSS sizes the em.
        int fineHeight(const FontFile &file, float em) { return std::max(1, int(std::lround(kFine * em * (file.ascent - file.descent) / file.units))); }
        int fineAscent(const FontFile &file, int height) { return int(file.ascent * float(height) / (file.ascent - file.descent)); }

        int floorDiv(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }

        constexpr int kAtlas = 1024;
        std::vector<Texture2D> g_atlases; // every face's glyphs, in rows; the last one has room
        int g_atlasX = 0, g_atlasY = 0, g_atlasRow = 0;

        // `em` pixels a CSS font-size would give.
        Face makeFace(int which, float em)
        {
            Face face;
            face.font = fontFile(which).data.empty() ? sText : which;
            face.em = em;
            if (const FontFile &file = fontFile(face.font); !file.data.empty())
            {
                const int height = fineHeight(file, em);
                face.size = float(height) / kFine;
                face.baseline = (fineAscent(file, height) + kFine - 1) / kFine;
                face.own = true;
                return face;
            }
            const Font font = GetFontDefault(); // no font file: raylib's own, at a whole multiple of its size
            face.zoom = std::max(1.0f, std::round(em / 9.0f));
            face.size = float(font.baseSize) * face.zoom;
            for (int i = 0; i < font.glyphCount; ++i)
            {
                Face::Glyph &glyph = face.glyphs[font.glyphs[i].value];
                glyph.atlas = font.texture;
                std::fill(std::begin(glyph.source), std::end(glyph.source), font.recs[i]);
                glyph.advance = (font.recs[i].width + 1) * face.zoom;
            }
            return face;
        }

        // A glyph's picture averaged down at the three positions, side by side in an atlas.
        Face::Glyph place(const GlyphInfo &fine, int ascent, int baseline)
        {
            Face::Glyph glyph;
            glyph.advance = (float(fine.advanceX) + 0.5f) / kFine; // raylib cuts what follows the point
            const int top = fine.offsetY - ascent, pixelTop = floorDiv(top, kFine), above = top - pixelTop * kFine;
            const int cell = (fine.image.width + 2 * (kFine - 1)) / kFine + 1, width = 3 * cell, height = (above + fine.image.height + kFine - 1) / kFine;
            std::vector<int> sums(size_t(width * height));
            for (int third = 0; third < 3; ++third)
            {
                const int left = fine.offsetX + third, pixelLeft = floorDiv(left, kFine), before = left - pixelLeft * kFine;
                const auto *from = static_cast<const unsigned char *>(fine.image.data);
                for (int row = 0; row < fine.image.height; ++row)
                    for (int column = 0; column < fine.image.width; ++column)
                        sums[size_t((above + row) / kFine * width + third * cell + (before + column) / kFine)] += *from++;
                glyph.offset[third] = {float(pixelLeft), float(baseline + pixelTop)};
            }
            if (g_atlasX + width > kAtlas)
                g_atlasX = 0, g_atlasY += std::exchange(g_atlasRow, 0);
            if (g_atlases.empty() || g_atlasY + height > kAtlas)
            {
                const Image blank{MemAlloc(2 * kAtlas * kAtlas), kAtlas, kAtlas, 1, PIXELFORMAT_UNCOMPRESSED_GRAY_ALPHA};
                g_atlases.push_back(LoadTextureFromImage(blank));
                UnloadImage(blank);
                g_atlasX = g_atlasY = g_atlasRow = 0;
            }
            glyph.atlas = g_atlases.back();
            for (int third = 0; third < 3; ++third)
                glyph.source[third] = {float(g_atlasX + third * cell), float(g_atlasY), float(cell), float(height)};
            std::vector<unsigned char> pixels; // white, as opaque as the letter covers them
            for (const int sum : sums)
                pixels.insert(pixels.end(), {255, static_cast<unsigned char>(sum / (kFine * kFine))});
            UpdateTextureRec(glyph.atlas, {float(g_atlasX), float(g_atlasY), float(width), float(height)}, pixels.data());
            g_atlasX += width;
            g_atlasRow = std::max(g_atlasRow, height);
            return glyph;
        }

        constexpr int kFirstJapanese = 0x2E80; // and Chinese and Korean: the scripts of East Asia begin here

        const Face::Glyph &glyphOf(const Face &f, int c)
        {
            if (const auto known = f.glyphs.find(c); known != f.glyphs.end())
                return known->second;
            constexpr int kNoBreakSpace = 0xA0, kWideSpace = 0x3000; // before French punctuation; between Japanese words
            const bool space = c == kNoBreakSpace || c == kWideSpace;
            if (f.own && !space && c >= ' ')
            {
                const int japanese = f.font == sBold ? sJapaneseBold : sJapanese;
                for (const int which : {f.font, c < kFirstJapanese ? int(sSymbols) : japanese, c < kFirstJapanese ? japanese : int(sSymbols)})
                {
                    const FontFile &file = fontFile(which);
                    const int height = file.data.empty() ? 0 : fineHeight(file, f.em);
                    GlyphInfo *made = height ? LoadFontData(file.data.data(), int(file.data.size()), height, &c, 1, FONT_DEFAULT) : nullptr;
                    const GlyphInfo fine = made ? *made : GlyphInfo{};
                    MemFree(made);
                    if (!fine.image.data)
                        continue; // not in this font
                    const Face::Glyph &glyph = f.glyphs[c] = place(fine, fineAscent(file, height), f.baseline); // it stands on the text font's line
                    UnloadImage(fine.image);
                    return glyph;
                }
            }
            return f.glyphs[c] = c == '?' ? Face::Glyph{} : glyphOf(f, space ? ' ' : '?');
        }
    }

    void loadFaces()
    {
        for (const Texture2D &atlas : std::exchange(g_atlases, {}))
            UnloadTexture(atlas);
        static constexpr struct { int font; float em; } faces[fCount] = {{sText, 14}, {sBold, 14}, {sText, 12.5f}, {sBold, 24}, {sBold, 32}, {sMono, 12}};
        for (int i = 0; i < fCount; ++i)
            g_faces[i] = makeFace(faces[i].font, faces[i].em * g_scale);
    }

    int nextCodepoint(std::string_view s, size_t &i)
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t n = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3 : c >> 3 == 30 ? 4 : 1;
        if (i + n > s.size())
            n = 1;
        int code = n == 1 ? (c < 0x80 ? c : '?') : c & (0x7F >> n);
        for (size_t k = 1; k < n; ++k)
            code = code << 6 | (s[i + k] & 0x3F);
        i += n;
        return code;
    }

    size_t codepointsIn(std::string_view s)
    {
        size_t count = 0;
        for (size_t i = 0; i < s.size(); ++count)
            nextCodepoint(s, i);
        return count;
    }

    std::string utf8(int codepoint)
    {
        int size = 0;
        const char *bytes = CodepointToUTF8(codepoint, &size);
        return std::string(bytes, size_t(size));
    }

    float advanceOf(const Face &f, int c) { return glyphOf(f, c).advance; }

    float measure(const Face &f, std::string_view s)
    {
        float width = 0;
        for (size_t i = 0; i < s.size();)
            width += advanceOf(f, nextCodepoint(s, i));
        return width;
    }

    float print(const Face &f, std::string_view s, float x, float middle, Color color)
    {
        x = std::round(x);
        const float y = std::round(middle - f.size / 2);
        for (size_t i = 0; i < s.size();)
        {
            const Face::Glyph &glyph = glyphOf(f, nextCodepoint(s, i));
            const int thirds = int(std::lround(x * 3)), third = f.own ? thirds % 3 : 0;
            if (const Rectangle &from = glyph.source[third]; g_draw && from.width > 0)
                DrawTexturePro(glyph.atlas, from, {float(thirds / 3) + glyph.offset[third].x, y + glyph.offset[third].y, from.width * f.zoom, from.height * f.zoom}, {0, 0}, 0, shade(color));
            x += glyph.advance;
        }
        return x;
    }

    float printCut(const Face &f, std::string_view s, float x, float middle, float width, Color color)
    {
        if (measure(f, s) <= width)
            return print(f, s, x, middle, color);
        float room = width - measure(f, "...");
        size_t end = 0;
        for (size_t next = 0; next < s.size(); end = next)
            if ((room -= advanceOf(f, nextCodepoint(s, next))) < 0)
                break;
        return print(f, "...", print(f, s.substr(0, end), x, middle, color), middle, color);
    }

    float lineHeight(const Face &f) { return std::round(f.size * (&f == &F(fText) || &f == &F(fBold) ? 1.13f : 1.1f)); }

    // --- Shapes -----------------------------------------------------------------

    Rectangle snap(Rectangle r)
    {
        const float x = std::round(r.x), y = std::round(r.y);
        return {x, y, std::round(r.x + r.width) - x, std::round(r.y + r.height) - y};
    }

    Rectangle overlap(Rectangle a, Rectangle b)
    {
        const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
        return {x, y, std::max(0.0f, std::min(a.x + a.width, b.x + b.width) - x), std::max(0.0f, std::min(a.y + a.height, b.y + b.height) - y)};
    }

    static void scissor()
    {
        if (!g_draw)
            return;
        if (g_clips.empty())
            EndScissorMode();
        else
        {
            const Rectangle r = snap(g_clips.back());
            BeginScissorMode(int(r.x), int(r.y), int(r.width), int(r.height));
        }
    }
    void pushClip(Rectangle r)
    {
        g_clips.push_back(g_clips.empty() ? r : overlap(r, g_clips.back()));
        scissor();
    }
    void popClip()
    {
        g_clips.pop_back();
        scissor();
    }
    const Rectangle *clip() { return g_clips.empty() ? nullptr : &g_clips.back(); }
    bool visible(float y, float height) { return g_clips.empty() || (y < g_clips.back().y + g_clips.back().height && y + height > g_clips.back().y); }

    namespace
    {
        constexpr int kCornerSteps = 12; // raylib's own choice shows as corners

        float roundness(Rectangle r, float radius) { return std::min(1.0f, 2 * radius / std::max(1.0f, std::min(r.width, r.height))); }
    }

    void box(Rectangle r, float radius, Color fill)
    {
        if (!g_draw || !fill.a)
            return;
        r = snap(r);
        DrawRectangleRounded(r, roundness(r, radius), kCornerSteps, shade(fill));
    }

    void outline(Rectangle r, float radius, Color line, float thickness)
    {
        if (!g_draw || !line.a)
            return;
        const float width = thickness > 0 ? thickness : hairline();
        r = snap(r);
        const Rectangle inner{r.x + width, r.y + width, r.width - 2 * width, r.height - 2 * width}; // raylib draws around it
        DrawRectangleRoundedLinesEx(inner, roundness(inner, std::max(0.0f, radius - width)), kCornerSteps, width, shade(line));
    }

    void rule(float x, float y, float width)
    {
        if (g_draw)
            DrawRectangleRec(snap({x, y, width, hairline()}), shade(kLine));
    }

    void bar(Rectangle r, float done)
    {
        if (!g_draw)
            return;
        r = snap(r);
        box(r, r.height / 2, kTrack);
        Rectangle part{r.x, r.y, std::max(r.height, r.width * std::min(done, 1.0f)), r.height};
        if (done < 0) // a piece that goes across, slower at both ends
        {
            if (IsWindowFocused())
                again(33);
            float t = float(std::fmod(GetTime(), 1.5) / 1.5);
            t = t * t * (3 - 2 * t);
            part = overlap(r, {r.x + (1.3f * t - 0.3f) * r.width, r.y, 0.3f * r.width, r.height});
        }
        if (part.width >= 1)
            box(part, r.height / 2, kRed);
    }

    void disc(Vector2 centre, float radius, Color color)
    {
        if (g_draw && color.a)
            DrawCircleV(centre, radius, shade(color));
    }

    void ring(Vector2 centre, float radius, float thickness, Color color)
    {
        if (g_draw && color.a)
            DrawRing(centre, radius - thickness, radius, 0, 360, 48, shade(color));
    }

    void icon(Icon which, Vector2 centre, Color color, float size)
    {
        if (!g_draw || which == iNone)
            return;
        const float unit = u(size) / 20, thick = 1.6f * unit; // drawn in a square of 20, its centre at 0
        color = shade(color);
        const auto at = [&](Vector2 p) { return Vector2{centre.x + p.x * unit, centre.y + p.y * unit}; };
        const auto line = [&](std::initializer_list<Vector2> points) {
            const Vector2 *before = nullptr;
            for (const Vector2 &point : points)
            {
                if (before)
                    DrawLineEx(at(*before), at(point), thick, color);
                DrawCircleV(at(point), thick / 2, color); // round ends and corners
                before = &point;
            }
        };
        switch (which)
        {
        case iPlay:
            DrawTriangle(at({-4, -6}), at({-4, 6}), at({6, 0}), color);
            line({{-4, -6}, {-4, 6}, {6, 0}, {-4, -6}});
            break;
        case iSettings:
            for (const Vector2 knob : {Vector2{3, -5.5f}, Vector2{-3, 0}, Vector2{2, 5.5f}})
            {
                line({{-7, knob.y}, {knob.x - 2.2f, knob.y}});
                line({{knob.x + 2.2f, knob.y}, {7, knob.y}});
                DrawRing(at(knob), 2.2f * unit - thick / 2, 2.2f * unit + thick / 2, 0, 360, 24, color);
            }
            break;
        case iMods: // three blocks, and room for one more
            line({{-7, -7}, {-1.5f, -7}, {-1.5f, -1.5f}, {-7, -1.5f}, {-7, -7}});
            line({{-7, 1.5f}, {-1.5f, 1.5f}, {-1.5f, 7}, {-7, 7}, {-7, 1.5f}});
            line({{1.5f, 1.5f}, {7, 1.5f}, {7, 7}, {1.5f, 7}, {1.5f, 1.5f}});
            line({{4.25f, -7}, {4.25f, -1.5f}});
            line({{1.5f, -4.25f}, {7, -4.25f}});
            break;
        case iUpdates:
            line({{0, -7}, {0, 2.5f}});
            line({{-4, -1.5f}, {0, 2.5f}, {4, -1.5f}});
            line({{-7, 3}, {-7, 7}, {7, 7}, {7, 3}});
            break;
        case iConsole:
            line({{-6.5f, -5}, {-1.5f, 0}, {-6.5f, 5}});
            line({{1, 5}, {7, 5}});
            break;
        case iPlus:
            line({{-6, 0}, {6, 0}});
            line({{0, -6}, {0, 6}});
            break;
        case iFolder:
            line({{-7.5f, 6}, {-7.5f, -5.5f}, {-2.5f, -5.5f}, {-0.5f, -3}, {7.5f, -3}, {7.5f, 6}, {-7.5f, 6}});
            break;
        case iStop:
            DrawRectangleRounded({centre.x - 5 * unit, centre.y - 5 * unit, 10 * unit, 10 * unit}, 0.3f, 6, color);
            break;
        case iCheck:
            line({{-4.5f, 0.5f}, {-1.5f, 3.5f}, {4.5f, -3.5f}});
            break;
        case iAlert:
            line({{0, -5.5f}, {0, 1.5f}});
            DrawCircleV(at({0, 5.5f}), thick * 0.65f, color);
            break;
        case iDown:
            line({{-4, -2}, {0, 2}, {4, -2}});
            break;
        case iCross:
            line({{-4, -4}, {4, 4}});
            line({{4, -4}, {-4, 4}});
            break;
        case iNone:
            break;
        }
    }

    // Whether a line may end between these two: Japanese has no spaces, but what closes or follows a character stays with
    // it, and what opens something with the next one.
    static bool breaksBetween(int before, int c)
    {
        static constexpr std::u32string_view kFollows = U"、。，．・：；？！）」』】〕》〉々ーぁぃぅぇぉっゃゅょゎァィゥェォッャュョヮヵヶ〜～％…,.:;?!)]}%", kOpens = U"（「『【〔《〈([{";
        return before && (before >= kFirstJapanese || c >= kFirstJapanese) && kFollows.find(char32_t(c)) == kFollows.npos && kOpens.find(char32_t(before)) == kOpens.npos;
    }

    std::vector<std::string_view> wrap(const Face &f, std::string_view text, float width)
    {
        std::vector<std::string_view> lines;
        for (size_t start = 0;;)
        {
            const size_t newline = std::min(text.find('\n', start), text.size());
            const std::string_view para = text.substr(start, newline - start);
            size_t from = 0;
            do
            {
                float w = 0;
                int before = 0;
                size_t i = from, cut = para.size(), end = from; // where the line may end
                while (i < para.size())
                {
                    const size_t at = i;
                    const int c = nextCodepoint(para, i);
                    if (c == ' ' || breaksBetween(before, c))
                        end = at;
                    before = c;
                    w += advanceOf(f, c);
                    if (w > width && at > from)
                    {
                        cut = end > from ? end : at;
                        break;
                    }
                }
                std::string_view line = para.substr(from, cut - from);
                while (!line.empty() && line.back() == ' ')
                    line.remove_suffix(1);
                lines.push_back(line);
                for (from = cut; from < para.size() && para[from] == ' ';)
                    ++from;
            } while (from < para.size());
            if (newline >= text.size())
                return lines;
            start = newline + 1;
        }
    }

    float paragraph(const Face &f, std::string_view text, float x, float top, float width, Color color, bool center)
    {
        const std::vector<std::string_view> lines = wrap(f, text, width);
        const float step = lineHeight(f);
        for (size_t i = 0; i < lines.size(); ++i)
            print(f, lines[i], center ? x + (width - measure(f, lines[i])) / 2 : x, top + step * (float(i) + 0.5f), color);
        return step * float(lines.size());
    }

    std::vector<Run> runs(std::string_view line)
    {
        std::vector<Run> out;
        std::string plain;
        const auto endPlain = [&] {
            if (!plain.empty())
                out.push_back({Run::Plain, std::exchange(plain, {})});
        };
        for (size_t i = 0; i < line.size();)
        {
            const bool bold = line.substr(i).starts_with("**");
            if (bold || line[i] == '`')
            {
                const std::string_view mark = bold ? "**" : "`";
                const size_t from = i + mark.size(), close = line.find(mark, from);
                if (close != std::string_view::npos && close > from)
                {
                    endPlain();
                    out.push_back({bold ? Run::Bold : Run::Code, std::string(line.substr(from, close - from))});
                    i = close + mark.size();
                    continue;
                }
            }
            plain += line[i++];
        }
        endPlain();
        return out;
    }

    // Where the word at `from` ends: at a space, or where Japanese may go to the next line.
    static size_t wordEnd(std::string_view text, size_t from)
    {
        int before = 0;
        for (size_t i = from; i < text.size();)
        {
            const size_t at = i;
            const int c = nextCodepoint(text, i);
            if (c == ' ' || breaksBetween(before, c))
                return at;
            before = c;
        }
        return text.size();
    }

    float rich(const std::vector<Run> &list, FaceName face, float x, float top, float width, Color plain, Color strong)
    {
        struct Piece
        {
            float x;
            int line;
            std::string_view text;
            const Run *run;
            bool first, last; // of its run
        };
        const auto faceOf = [&](const Run &run) -> const Face & { return F(run.style == Run::Bold ? fBold : run.style == Run::Code ? fMono : face); };
        std::vector<Piece> pieces;
        const float pad = u(5), step = lineHeight(F(face));
        float at = 0;
        int line = 0;
        for (const Run &run : list)
        {
            const Face &f = faceOf(run);
            const float edge = run.style == Run::Code ? pad : 0;
            for (size_t i = 0; i <= run.text.size();)
            {
                const size_t end = wordEnd(run.text, i);
                const std::string_view word = std::string_view(run.text).substr(i, end - i);
                const bool first = i == 0, last = end == run.text.size(), spaced = !last && run.text[end] == ' ';
                const float w = measure(f, word) + (first ? edge : 0) + (last ? edge : 0);
                if (at > 0 && at + w > width)
                {
                    ++line;
                    at = 0;
                }
                if (!first && run.text[i - 1] != ' ' && pieces.back().line == line) // printed with what it follows
                {
                    pieces.back().text = {pieces.back().text.data(), pieces.back().text.size() + word.size()};
                    pieces.back().last = last;
                }
                else
                    pieces.push_back({at + (first ? edge : 0), line, word, &run, first, last});
                at += w + (spaced ? advanceOf(f, ' ') : 0);
                i = end + (last || spaced ? 1 : 0);
            }
        }
        const auto middle = [&](int l) { return top + step * (float(l) + 0.5f); };
        float left = 0;
        for (size_t k = 0; k < pieces.size(); ++k) // boxes under the code, one for each line it is on
        {
            const Piece &p = pieces[k];
            if (p.run->style != Run::Code)
                continue;
            if (p.first || pieces[k - 1].line != p.line)
                left = p.x - pad;
            if (p.last || pieces[k + 1].line != p.line)
                box({x + left, middle(p.line) - step / 2 + u(1), p.x + measure(F(fMono), p.text) + pad - left, step - u(2)}, u(5), kRaised);
        }
        for (const Piece &p : pieces)
            print(faceOf(*p.run), p.text, x + p.x, middle(p.line), p.run->style == Run::Bold ? strong : plain);
        return pieces.empty() ? 0 : step * float(line + 1);
    }
}
