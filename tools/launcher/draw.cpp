#include "draw.h"

#include "motion.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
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

        // A TrueType or OpenType file (not a collection) with the metrics stb_truetype sizes glyphs by.
        FontFile readFont(const std::string &path)
        {
            FontFile file;
            std::string ext = path.size() > 4 ? path.substr(path.size() - 4) : "";
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            std::ifstream stream(pathOf(path), std::ios::binary);
            if ((ext != ".ttf" && ext != ".otf") || !stream)
                return file;
            std::vector<unsigned char> data((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
            const auto u16 = [&](size_t at) { return at + 2 <= data.size() ? unsigned(data[at] << 8 | data[at + 1]) : 0u; };
            const auto u32 = [&](size_t at) { return size_t(u16(at)) << 16 | u16(at + 2); };
            size_t head = 0, hhea = 0;
            for (unsigned i = 0, count = u16(4); i < count && 12 + 16 * (i + 1) <= data.size(); ++i)
            {
                const std::string_view tag(reinterpret_cast<const char *>(&data[12 + 16 * i]), 4);
                if (tag == "head")
                    head = u32(12 + 16 * i + 8);
                else if (tag == "hhea")
                    hhea = u32(12 + 16 * i + 8);
            }
            if (!head || !hhea || !u16(head + 18))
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

        // The system's fonts: 0 text, 1 bold, 2 monospace, 3 symbols (✕ ○ □ △ when the text font lacks them).
        FontFile systemFont(int kind)
        {
            std::vector<std::string> paths;
#ifdef _WIN32
            const char *windows = std::getenv("WINDIR");
            static const char *const names[] = {"segoeui.ttf", "seguisb.ttf", "consola.ttf", "seguisym.ttf"};
            paths.push_back(std::string(windows ? windows : "C:\\Windows") + "\\Fonts\\" + names[kind]);
#elif defined(__APPLE__)
            static const char *const names[] = {"Arial.ttf", "Arial Bold.ttf", "Courier New.ttf", "Arial Unicode.ttf"};
            for (const char *folder : {"/System/Library/Fonts/Supplemental/", "/Library/Fonts/"})
                paths.push_back(std::string(folder) + names[kind]);
#else
            static const char *const patterns[] = {"sans-serif", "sans-serif:bold", "monospace", "sans-serif:charset=2715"};
            paths.push_back(run(std::string("fc-match -f '%{file}' '") + patterns[kind] + "' 2>/dev/null"));
            static const char *const names[] = {"DejaVuSans.ttf", "DejaVuSans-Bold.ttf", "DejaVuSansMono.ttf", "DejaVuSans.ttf"};
            for (const char *folder : {"/usr/share/fonts/truetype/dejavu/", "/usr/share/fonts/TTF/", "/usr/share/fonts/dejavu-sans-fonts/",
                                       "/usr/share/fonts/dejavu/", "/usr/share/fonts/dejavu-sans-mono-fonts/"})
                paths.push_back(std::string(folder) + names[kind]);
#endif
            for (const std::string &path : paths)
                if (FontFile file = readFont(path); !file.data.empty())
                    return file;
            return {};
        }

        constexpr int kNoBreakSpace = 0xA0; // before French punctuation

        std::vector<int> codepoints()
        {
            std::vector<int> list; // ASCII first: raylib looks glyphs up in order
            for (int c = 32; c < 127; ++c)
                list.push_back(c);
            for (int c = 160; c < 384; ++c)
                list.push_back(c);
            for (int c = 0x2010; c < 0x2028; ++c)
                list.push_back(c);
            for (int c : {0x2030, 0x2039, 0x203A, 0x20AC, 0x2122, 0x2190, 0x2191, 0x2192, 0x2193, 0x2713, 0x2715, 0x25A1, 0x25B3, 0x25CB})
                list.push_back(c);
            return list;
        }

        constexpr int kFine = 3; // glyphs are made this much larger, then averaged down at each third of a pixel

        int floorDiv(int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); }

        // A glyph image averaged down, its left edge `x` and its top `y` fine pixels from a whole one.
        Image reduced(const Image &fine, int x, int y)
        {
            Image out{nullptr, (x + fine.width + kFine - 1) / kFine, (y + fine.height + kFine - 1) / kFine, 1, PIXELFORMAT_UNCOMPRESSED_GRAYSCALE};
            out.data = MemAlloc(unsigned(out.width * out.height));
            std::vector<int> sums(size_t(out.width * out.height));
            const auto *from = static_cast<const unsigned char *>(fine.data);
            for (int row = 0; row < fine.height; ++row)
                for (int column = 0; column < fine.width; ++column)
                    sums[size_t((y + row) / kFine * out.width + (x + column) / kFine)] += *from++;
            for (size_t i = 0; i < sums.size(); ++i)
                static_cast<unsigned char *>(out.data)[i] = static_cast<unsigned char>(sums[i] / (kFine * kFine));
            return out;
        }

        // `em` pixels a CSS font-size would give; glyphs `file` lacks come from `fallback`.
        Face loadFace(const FontFile &file, const FontFile &fallback, float em)
        {
            Face face;
            face.index.assign(0x2800, -1);
            if (file.data.empty()) // no font file: raylib's own, at a whole multiple of its size
            {
                const Font font = GetFontDefault();
                face.atlas = font.texture;
                face.zoom = std::max(1.0f, std::round(em / 9.0f));
                face.size = float(font.baseSize) * face.zoom;
                for (int i = 0; i < font.glyphCount; ++i)
                {
                    Face::Glyph glyph;
                    std::fill(std::begin(glyph.source), std::end(glyph.source), font.recs[i]);
                    glyph.advance = (font.recs[i].width + 1) * face.zoom;
                    if (font.glyphs[i].value < int(face.index.size()))
                        face.index[size_t(font.glyphs[i].value)] = short(face.glyphs.size());
                    face.glyphs.push_back(glyph);
                }
            }
            else
            {
                std::vector<GlyphInfo> images; // three for each glyph
                std::vector<int> wanted = codepoints(), lacking;
                int tallest = 0, baseline = 0; // the text font's, in whole pixels: glyphs of the other one stand on it too
                for (const FontFile *from : {&file, &fallback})
                {
                    if (from->data.empty() || wanted.empty())
                        break;
                    // stb_truetype sizes the ascent-to-descent height; CSS sizes the em.
                    const float height = from->ascent - from->descent;
                    const int size = std::max(1, int(std::lround(kFine * em * height / from->units))), ascent = int(from->ascent * float(size) / height);
                    if (from == &file)
                    {
                        face.size = float(size) / kFine;
                        baseline = (ascent + kFine - 1) / kFine;
                    }
                    GlyphInfo *made = LoadFontData(from->data.data(), int(from->data.size()), size, wanted.data(), int(wanted.size()), FONT_DEFAULT);
                    for (size_t i = 0; made && i < wanted.size(); ++i)
                    {
                        const GlyphInfo &fine = made[i];
                        if (!fine.image.data)
                        {
                            lacking.push_back(wanted[i]);
                            continue;
                        }
                        Face::Glyph glyph;
                        glyph.advance = (float(fine.advanceX) + 0.5f) / kFine; // raylib cuts what follows the point
                        const int top = fine.offsetY - ascent, pixelTop = floorDiv(top, kFine);
                        for (int third = 0; third < 3; ++third)
                        {
                            const int left = fine.offsetX + third, pixelLeft = floorDiv(left, kFine);
                            GlyphInfo image{};
                            image.image = reduced(fine.image, left - pixelLeft * kFine, top - pixelTop * kFine);
                            glyph.offset[third] = {float(pixelLeft), float(baseline + pixelTop)};
                            tallest = std::max(tallest, image.image.height);
                            images.push_back(image);
                        }
                        UnloadImage(fine.image);
                        face.index[size_t(wanted[i])] = short(face.glyphs.size());
                        face.glyphs.push_back(glyph);
                    }
                    MemFree(made);
                    wanted = std::exchange(lacking, {});
                }
                Rectangle *places = nullptr;
                Image atlas = GenImageFontAtlas(images.data(), &places, int(images.size()), tallest, 1, 0);
                face.atlas = LoadTextureFromImage(atlas);
                UnloadImage(atlas);
                for (size_t i = 0; i < images.size(); ++i)
                {
                    face.glyphs[i / 3].source[i % 3] = places[i];
                    UnloadImage(images[i].image);
                }
                MemFree(places);
                face.own = true;
            }
            if (face.index[kNoBreakSpace] < 0) // raylib may make no glyph for it
                face.index[kNoBreakSpace] = face.index[' '];
            return face;
        }
    }

    void loadFaces()
    {
        static const FontFile text = systemFont(0), bold = systemFont(1), mono = systemFont(2), symbols = systemFont(3);
        const struct { const FontFile &file; float em; } faces[fCount] = {{text, 14}, {bold, 14}, {text, 12.5f}, {bold, 24}, {bold, 32}, {mono, 12}};
        for (int i = 0; i < fCount; ++i)
        {
            if (g_faces[i].own)
                UnloadTexture(g_faces[i].atlas);
            g_faces[i] = loadFace(faces[i].file.data.empty() ? text : faces[i].file, symbols, faces[i].em * g_scale);
        }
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

    static const Face::Glyph &glyphOf(const Face &f, int c)
    {
        const short at = c >= 0 && c < int(f.index.size()) ? f.index[size_t(c)] : short(-1);
        return f.glyphs[size_t(at >= 0 ? at : std::max<short>(f.index['?'], 0))];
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
                DrawTexturePro(f.atlas, from, {float(thirds / 3) + glyph.offset[third].x, y + glyph.offset[third].y, from.width * f.zoom, from.height * f.zoom}, {0, 0}, 0, shade(color));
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
                size_t i = from, cut = para.size(), space = std::string_view::npos;
                while (i < para.size())
                {
                    const size_t at = i;
                    const int c = nextCodepoint(para, i);
                    if (c == ' ')
                        space = at;
                    w += advanceOf(f, c);
                    if (w > width && at > from)
                    {
                        cut = space != std::string_view::npos && space > from ? space : at;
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
                const size_t space = std::min(run.text.find(' ', i), run.text.size());
                const std::string_view word = std::string_view(run.text).substr(i, space - i);
                const bool first = i == 0, last = space == run.text.size();
                const float w = measure(f, word) + (first ? edge : 0) + (last ? edge : 0);
                if (at > 0 && at + w > width)
                {
                    ++line;
                    at = 0;
                }
                pieces.push_back({at + (first ? edge : 0), line, word, &run, first, last});
                at += w + (last ? 0 : advanceOf(f, ' '));
                i = space + 1;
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
