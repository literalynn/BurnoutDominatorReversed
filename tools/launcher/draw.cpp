#include "draw.h"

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

    float g_scale = 1;
    bool g_draw = true;

    namespace
    {
        Face g_faces[fCount];
        std::vector<Rectangle> g_clips;
    }
    const Face &F(int which) { return g_faces[which]; }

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

        // `em` pixels a CSS font-size would give; glyphs `file` lacks come from `fallback`.
        Face loadFace(const FontFile &file, const FontFile &fallback, float em)
        {
            Face face;
            if (file.data.empty()) // no font file: raylib's own, at a whole multiple of its size
            {
                face.font = GetFontDefault();
                face.size = 10.0f * std::max(1.0f, std::round(em / 9.0f));
                face.spacing = face.size / 10.0f;
            }
            else
            {
                // stb_truetype sizes the ascent-to-descent height; CSS sizes the em.
                const auto pixels = [em](const FontFile &f) { return std::max(1, int(std::lround(em * (f.ascent - f.descent) / f.units))); };
                const auto ascent = [](const FontFile &f, int size) { return int(f.ascent * float(size) / (f.ascent - f.descent)); };
                const int size = pixels(file);
                std::vector<int> wanted = codepoints(), lacking;
                GlyphInfo *glyphs = LoadFontData(file.data.data(), int(file.data.size()), size, wanted.data(), int(wanted.size()), FONT_DEFAULT);
                std::vector<GlyphInfo> kept;
                for (size_t i = 0; glyphs && i < wanted.size(); ++i)
                    if (glyphs[i].image.data)
                        kept.push_back(glyphs[i]);
                    else
                        lacking.push_back(wanted[i]);
                if (!lacking.empty() && !fallback.data.empty())
                {
                    const int other = pixels(fallback), shift = ascent(file, size) - ascent(fallback, other);
                    GlyphInfo *extra = LoadFontData(fallback.data.data(), int(fallback.data.size()), other, lacking.data(), int(lacking.size()), FONT_DEFAULT);
                    for (size_t i = 0; extra && i < lacking.size(); ++i)
                        if (extra[i].image.data)
                        {
                            extra[i].offsetY += shift;
                            kept.push_back(extra[i]);
                        }
                    MemFree(extra); // the images now belong to `kept`
                }
                MemFree(glyphs);
                face.font.baseSize = size;
                face.font.glyphCount = int(kept.size());
                face.font.glyphPadding = 4;
                face.font.glyphs = static_cast<GlyphInfo *>(MemAlloc(unsigned(kept.size() * sizeof(GlyphInfo))));
                std::copy(kept.begin(), kept.end(), face.font.glyphs);
                Image atlas = GenImageFontAtlas(face.font.glyphs, &face.font.recs, face.font.glyphCount, size, face.font.glyphPadding, 0);
                face.font.texture = LoadTextureFromImage(atlas);
                UnloadImage(atlas);
                for (int i = 0; i < face.font.glyphCount; ++i)
                {
                    UnloadImage(face.font.glyphs[i].image);
                    face.font.glyphs[i].image = Image{};
                }
                face.size = float(size);
                face.own = true;
            }
            face.advance.assign(0x2800, 0.0f);
            const float scale = face.size / float(face.font.baseSize);
            for (int i = 0; i < face.font.glyphCount; ++i)
            {
                const GlyphInfo &glyph = face.font.glyphs[i];
                if (glyph.value >= 0 && glyph.value < 0x2800)
                    face.advance[size_t(glyph.value)] = float(glyph.advanceX ? glyph.advanceX : int(face.font.recs[i].width)) * scale + face.spacing;
            }
            const float unknown = face.advance['?'];
            for (float &advance : face.advance)
                advance = advance > 0 ? advance : unknown;
            face.advance[' '] = face.advance[' '] > 0 ? face.advance[' '] : unknown;
            face.advance[kNoBreakSpace] = face.advance[' ']; // raylib makes no glyph for it
            return face;
        }
    }

    void loadFaces()
    {
        static const FontFile text = systemFont(0), bold = systemFont(1), mono = systemFont(2), symbols = systemFont(3);
        // CSS sizes of the page: body 14, hints 12.5, notes 13, footer 12, card titles 11, name 16, Play 17, console 12.
        const struct { const FontFile &file; float em; } faces[fCount] = {
            {text, 14}, {bold, 14}, {text, 12.5f}, {text, 13}, {text, 12}, {bold, 11}, {bold, 16}, {text, 16}, {bold, 17}, {mono, 12}};
        for (int i = 0; i < fCount; ++i)
        {
            if (g_faces[i].own)
                UnloadFont(g_faces[i].font);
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

    std::string upper(std::string_view text)
    {
        std::string out;
        for (size_t i = 0; i < text.size();)
        {
            int c = nextCodepoint(text, i);
            if ((c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7))
                c -= 32;
            else if (c == 0x153 || c == 0xFF) // oe, y with diaeresis
                c = c == 0xFF ? 0x178 : 0x152;
            out += utf8(c);
        }
        return out;
    }

    float advanceOf(const Face &f, int c) { return c >= 0 && c < int(f.advance.size()) ? f.advance[size_t(c)] : f.advance['?']; }

    float measure(const Face &f, std::string_view s, float spacing)
    {
        float width = 0;
        for (size_t i = 0; i < s.size();)
            width += advanceOf(f, nextCodepoint(s, i)) + spacing;
        return width;
    }

    // --- Drawing ----------------------------------------------------------------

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

    void box(Rectangle r, float radius, Color border, Color fill, float thickness)
    {
        if (!g_draw)
            return;
        r = snap(r);
        if (border.r == fill.r && border.g == fill.g && border.b == fill.b && border.a == fill.a)
            border = kNone; // one shape: a line over its own fill shows a ring where the two edges blend
        const float line = thickness > 0 ? thickness : hairline();
        const Rectangle inner{r.x + line, r.y + line, r.width - 2 * line, r.height - 2 * line};
        const auto roundness = [](Rectangle of, float rad) { return std::min(1.0f, 2 * rad / std::max(1.0f, std::min(of.width, of.height))); };
        if (fill.a)
            DrawRectangleRounded(border.a ? inner : r, roundness(border.a ? inner : r, std::max(0.0f, radius - (border.a ? line : 0))), 0, fill);
        if (border.a)
            DrawRectangleRoundedLinesEx(inner, roundness(inner, std::max(0.0f, radius - line)), 0, line, border);
    }

    float print(const Face &f, std::string_view s, float x, float middle, Color color, float spacing)
    {
        x = std::round(x);
        const float y = std::round(middle - f.size / 2);
        for (size_t i = 0; i < s.size();)
        {
            const int c = nextCodepoint(s, i);
            if (g_draw && c != ' ' && c != kNoBreakSpace)
                DrawTextCodepoint(f.font, c, {x, y}, f.size, color);
            x += advanceOf(f, c) + spacing;
        }
        return x;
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

    float paragraph(const Face &f, std::string_view text, float x, float top, float width, float lineHeight, Color color, bool center)
    {
        const std::vector<std::string_view> lines = wrap(f, text, width);
        for (size_t i = 0; i < lines.size(); ++i)
            print(f, lines[i], center ? x + (width - measure(f, lines[i])) / 2 : x, top + lineHeight * (float(i) + 0.5f), color);
        return lineHeight * float(lines.size());
    }

    std::vector<Run> runs(std::string_view line)
    {
        std::vector<Run> out;
        std::string plain;
        for (size_t i = 0; i < line.size();)
        {
            const bool bold = line.compare(i, 2, "**") == 0;
            if (bold || line[i] == '`')
            {
                const std::string_view mark = bold ? "**" : "`";
                const size_t close = line.find(mark, i + mark.size());
                if (close != std::string_view::npos && close > i + mark.size())
                {
                    if (!plain.empty())
                        out.push_back({std::exchange(plain, {}), 0});
                    out.push_back({std::string(line.substr(i + mark.size(), close - i - mark.size())), bold ? 1 : 2});
                    i = close + mark.size();
                    continue;
                }
            }
            plain += line[i++];
        }
        if (!plain.empty())
            out.push_back({plain, 0});
        return out;
    }

    float rich(const std::vector<Run> &list, int plainFace, int boldFace, float x, float top, float width, float lineHeight, Color plain, Color strong)
    {
        struct Piece
        {
            float x;
            int line;
            std::string_view text;
            const Run *run;
            bool first, last;
        };
        std::vector<Piece> pieces;
        float cx = 0;
        int line = 0;
        const float pad = u(6);
        for (const Run &r : list)
        {
            const Face &face = F(r.style == 1 ? boldFace : r.style == 2 ? fMono : plainFace);
            const float edge = r.style == 2 ? pad : 0;
            for (size_t i = 0; i <= r.text.size();)
            {
                const size_t space = std::min(r.text.find(' ', i), r.text.size());
                const std::string_view word = std::string_view(r.text).substr(i, space - i);
                const bool first = i == 0, last = space == r.text.size();
                const float w = measure(face, word) + (first ? edge : 0) + (last ? edge : 0);
                if (cx > 0 && cx + w > width)
                {
                    ++line;
                    cx = 0;
                }
                pieces.push_back({cx + (first ? edge : 0), line, word, &r, first, last});
                cx += w + (last ? 0 : advanceOf(face, ' '));
                i = space + 1;
            }
        }
        const auto middle = [&](int l) { return top + lineHeight * (float(l) + 0.5f); };
        float left = 0;
        for (size_t k = 0; g_draw && k < pieces.size(); ++k) // code boxes under the text, one per line of a span
        {
            const Piece &p = pieces[k];
            if (p.run->style != 2)
                continue;
            if (p.first || pieces[k - 1].line != p.line)
                left = p.x - (p.first ? pad : 0);
            if (p.last || pieces[k + 1].line != p.line)
            {
                const float right = p.x + measure(F(fMono), p.text) + (p.last ? pad : 0);
                box({x + left, middle(p.line) - F(fMono).size / 2 - hairline(), right - left, F(fMono).size + 2 * hairline()}, u(5), kLine, kBg);
            }
        }
        for (const Piece &p : pieces)
        {
            const int style = p.run->style;
            print(F(style == 1 ? boldFace : style == 2 ? fMono : plainFace), p.text, x + p.x, middle(p.line), style == 1 ? strong : plain);
        }
        return pieces.empty() ? 0 : lineHeight * float(line + 1);
    }
}
