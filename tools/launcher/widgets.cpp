#include "widgets.h"

#include "motion.h"

#include <cctype>
#include <iterator>
#include <utility>

extern "C"
{
    // GLFW, inside raylib: every click and wheel step (raylib keeps one state per frame, and a frame waits for events:
    // a press and its release can come in the same wait).
    typedef void (*GLFWmousebuttonfun)(GLFWwindow *, int, int, int);
    typedef void (*GLFWscrollfun)(GLFWwindow *, double, double);
    GLFWmousebuttonfun glfwSetMouseButtonCallback(GLFWwindow *, GLFWmousebuttonfun);
    GLFWscrollfun glfwSetScrollCallback(GLFWwindow *, GLFWscrollfun);
}

namespace launcher
{
    Input in;
    int g_cursor = MOUSE_CURSOR_DEFAULT;
    Field *g_focus = nullptr;

    namespace
    {
        constexpr float kItem = 34; // the height of a line of an open list

        bool g_pressed[8]; // since the last frame
        float g_wheel;
        GLFWmousebuttonfun g_raylibButton;
        GLFWscrollfun g_raylibScroll;
        std::string g_drag; // what the mouse drags: a slider's setting or a scroll bar
        float g_dragFrom = 0, g_dragMouse = 0;

        struct Popup // the open drop-down list
        {
            std::string id;
            Rectangle box{};
            std::vector<std::string> labels;
            int chosen = -1;
            bool open = false;
        } g_popup;

        int g_rank = 0; // of the next control in this frame
        std::string g_tip;
        Rectangle g_tipBox{};

        void onButton(GLFWwindow *window, int button, int action, int mods)
        {
            if (action == 1 && button >= 0 && button < 8)
                g_pressed[button] = true;
            g_raylibButton(window, button, action, mods);
        }
        void onScroll(GLFWwindow *window, double x, double y)
        {
            g_wheel += float(y);
            g_raylibScroll(window, x, y);
        }
    }

    // --- Input --------------------------------------------------------------------

    void watchInput(GLFWwindow *window)
    {
        g_raylibButton = glfwSetMouseButtonCallback(window, onButton);
        g_raylibScroll = glfwSetScrollCallback(window, onScroll);
    }

    void beginInput()
    {
        in.mouse = GetMousePosition();
        std::copy(std::begin(g_pressed), std::end(g_pressed), in.pressed);
        std::fill(std::begin(g_pressed), std::end(g_pressed), false);
        in.click = in.pressed[MOUSE_BUTTON_LEFT];
        in.wheel = std::exchange(g_wheel, 0.0f);
        in.keys.clear();
        in.chars.clear();
        for (int key; (key = GetKeyPressed()) != 0;)
            in.keys.push_back(key);
        for (int c; (c = GetCharPressed()) != 0;)
            in.chars.push_back(c);
        in.free = true;
        g_cursor = MOUSE_CURSOR_DEFAULT;
        g_rank = 0;
        g_tip.clear();

        if (g_popup.open)
        {
            in.free = !CheckCollisionPointRec(in.mouse, g_popup.box);
            if (in.click)
            {
                const int index = int((in.mouse.y - g_popup.box.y - u(5)) / u(kItem));
                if (!in.free && index >= 0 && index < int(g_popup.labels.size()))
                    g_popup.chosen = index;
                g_popup.open = false;
                in.click = false;
            }
            if (keyHit(KEY_ESCAPE))
                g_popup.open = false;
        }
        if (in.click && g_focus && !CheckCollisionPointRec(in.mouse, g_focus->box))
        {
            g_focus->commit = true; // a click elsewhere ends the edit, as a page's change event does
            g_focus = nullptr;
        }
    }

    bool hot(Rectangle r)
    {
        return g_draw && in.free && CheckCollisionPointRec(in.mouse, r) && (!clip() || CheckCollisionPointRec(in.mouse, *clip()));
    }
    bool take()
    {
        return std::exchange(in.click, false);
    }
    bool hit(Rectangle r)
    {
        if (!hot(r))
            return false;
        g_cursor = MOUSE_CURSOR_POINTING_HAND;
        return take();
    }
    bool keyHit(int key) { return std::find(in.keys.begin(), in.keys.end(), key) != in.keys.end() || IsKeyPressedRepeat(key); }

    // --- Controls -----------------------------------------------------------------

    float glow(std::string_view name, bool over) { return ease(std::to_string(g_rank++).append(name), over ? 1.0f : 0.0f); }

    void tip(Rectangle r, std::string_view text)
    {
        if (!hot(r))
            return;
        g_tip = text;
        g_tipBox = r;
    }

    namespace
    {
        constexpr float kSymbol = 16; // an icon beside a label

        bool press(Rectangle r, const Face &face, std::string_view label, Look look, bool enabled, Icon symbol)
        {
            if (!g_draw)
                return false;
            r = snap(r);
            const bool over = enabled && hot(r);
            if (over)
                g_cursor = MOUSE_CURSOR_POINTING_HAND;
            const float lit = glow(label, over), shown = enabled ? 1.0f : 0.4f;
            const Color back = look == kPrimary ? mix(kRed, kRedHover, lit) : look == kQuiet ? mix(kNone, kRaised, lit) : mix(kRaised, kHover, lit);
            const Color ink = look == kPrimary ? WHITE : look == kQuiet ? mix(kMute, kText, lit) : kText;
            box(r, u(kCorner), look == kPrimary && !enabled ? kRaised : alpha(back, shown));
            const float mark = symbol == iNone ? 0 : u(kSymbol), gap = mark > 0 && !label.empty() ? u(8) : 0;
            const float left = r.x + (r.width - mark - gap - measure(face, label)) / 2, middle = r.y + r.height / 2;
            icon(symbol, {std::round(left + mark / 2), std::round(middle)}, alpha(ink, shown), look == kPrimary || r.height > u(kControl) ? 20.0f : 18.0f);
            print(face, label, left + mark + gap, middle, alpha(ink, shown));
            return over && take();
        }
    }

    float buttonWidth(std::string_view label, Icon symbol) { return std::round(measure(F(fText), label) + u(32) + (symbol == iNone ? 0 : u(kSymbol + 8))); }

    bool button(float x, float y, std::string_view label, Look look, bool enabled, Icon symbol)
    {
        return press({x, y, buttonWidth(label, symbol), u(kControl)}, F(fText), label, look, enabled, symbol);
    }

    bool iconButton(float x, float y, Icon symbol, std::string_view name, bool enabled, float side)
    {
        const Rectangle r{x, y, u(side), u(side)};
        tip(r, name);
        return press(r, F(fText), {}, kPlain, enabled, symbol);
    }

    float bigButtonWidth(std::string_view label) { return std::max(u(176), std::round(measure(F(fBold), label) + u(48 + kSymbol + 8))); }

    bool bigButton(float x, float y, std::string_view label, Look look, bool enabled, Icon symbol)
    {
        return press({x, y, bigButtonWidth(label), u(kBig)}, F(fBold), label, look, enabled, symbol);
    }

    namespace
    {
        size_t previousCodepoint(const std::string &s, size_t i)
        {
            while (i > 0 && (static_cast<unsigned char>(s[--i]) & 0xC0) == 0x80)
            {
            }
            return i;
        }
        size_t nextCodepointAt(const std::string &s, size_t i)
        {
            nextCodepoint(s, i);
            return std::min(i, s.size());
        }

        void edit(Field &f, size_t limit, bool numeric)
        {
            const bool control = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) || IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
            const auto insert = [&](std::string text) {
                if (numeric)
                    text.erase(std::remove_if(text.begin(), text.end(), [](char c) { return !std::isdigit(static_cast<unsigned char>(c)) && c != '-'; }), text.end());
                if (text.empty() || (limit && codepointsIn(f.text) + codepointsIn(text) > limit))
                    return;
                f.text.insert(f.caret, text);
                f.caret += text.size();
                f.edited = true;
            };
            for (const int c : in.chars)
                insert(utf8(c));
            if (control && keyHit(KEY_V))
                if (const char *clip = GetClipboardText())
                {
                    std::string text = clip;
                    std::replace_if(text.begin(), text.end(), [](char c) { return c == '\r' || c == '\n' || c == '\t'; }, ' ');
                    insert(text);
                }
            if (keyHit(KEY_BACKSPACE) && f.caret > 0)
            {
                const size_t from = previousCodepoint(f.text, f.caret);
                f.text.erase(from, f.caret - from);
                f.caret = from;
                f.edited = true;
            }
            if (keyHit(KEY_DELETE) && f.caret < f.text.size())
            {
                f.text.erase(f.caret, nextCodepointAt(f.text, f.caret) - f.caret);
                f.edited = true;
            }
            if (keyHit(KEY_LEFT))
                f.caret = previousCodepoint(f.text, f.caret);
            if (keyHit(KEY_RIGHT) && f.caret < f.text.size())
                f.caret = nextCodepointAt(f.text, f.caret);
            if (keyHit(KEY_HOME))
                f.caret = 0;
            if (keyHit(KEY_END))
                f.caret = f.text.size();
            if (keyHit(KEY_ENTER) || keyHit(KEY_KP_ENTER))
                f.commit = true;
        }
    }

    bool textBox(Field &f, Rectangle r, std::string_view placeholder, size_t limit, bool numeric)
    {
        r = snap(r);
        const float padding = u(12);
        const Face &face = F(fText);
        const float inner = r.x + padding, middle = r.y + r.height / 2;
        if (hot(r))
        {
            g_cursor = MOUSE_CURSOR_IBEAM;
            if (take())
            {
                g_focus = &f;
                f.caret = 0;
                for (float x = inner - f.scroll; f.caret < f.text.size();)
                {
                    size_t next = f.caret;
                    const float w = advanceOf(face, nextCodepoint(f.text, next));
                    if (x + w / 2 > in.mouse.x)
                        break;
                    x += w;
                    f.caret = next;
                }
            }
        }
        const bool focused = g_focus == &f;
        if (g_draw)
        {
            f.box = r;
            if (focused)
                edit(f, limit, numeric);
            const float caret = measure(face, std::string_view(f.text).substr(0, f.caret)), room = r.width - 2 * padding;
            f.scroll = !focused ? 0 : std::clamp(f.scroll, caret - room, caret);
            box(r, u(kCorner), kWell);
            outline(r, u(kCorner), focused ? kRed : hot(r) ? kTrack : kLine);
            pushClip({inner - 1, r.y, room + 2, r.height});
            if (f.text.empty())
                print(face, placeholder, inner, middle, kFaint);
            print(face, f.text, inner - f.scroll, middle, kText);
            if (focused)
                DrawRectangleRec(snap({inner - f.scroll + caret, middle - face.size / 2, hairline(), face.size}), kText);
            popClip();
        }
        return std::exchange(f.commit, false);
    }

    int dropdown(const std::string &id, Rectangle r, const std::vector<std::string> &labels, const std::string &current)
    {
        r = snap(r);
        int chosen = -1;
        if (g_draw && g_popup.id == id && g_popup.chosen >= 0)
            chosen = std::exchange(g_popup.chosen, -1);
        if (hit(r))
        {
            float width = r.width;
            for (const std::string &label : labels)
                width = std::max(width, measure(F(fText), label) + u(34));
            const float height = u(kItem) * float(labels.size()) + u(10);
            const float below = r.y + r.height + u(4), above = r.y - u(4) - height;
            const float screen = float(GetScreenHeight());
            const float y = below + height <= screen ? below : above > 0 ? above : std::max(u(4), screen - height - u(4));
            g_popup = {id, snap({r.x, y, width, height}), labels, -1, true};
        }
        if (g_draw)
        {
            const bool open = dropdownOpen(id);
            box(r, u(kCorner), mix(kRaised, kHover, glow(id, open || hot(r))));
            printCut(F(fText), current, r.x + u(14), r.y + r.height / 2, r.width - u(46), kText);
            icon(iDown, {std::round(r.x + r.width - u(18)), std::round(r.y + r.height / 2)}, kMute, 18);
        }
        return chosen;
    }
    float dropdownWidth(const std::vector<std::string> &labels)
    {
        float width = 0;
        for (const std::string &label : labels)
            width = std::max(width, measure(F(fText), label));
        return std::round(width + u(48));
    }

    bool dropdownOpen(const std::string &id) { return g_popup.open && g_popup.id == id; }

    void endInput()
    {
        if (g_popup.open)
        {
            box(g_popup.box, u(kCorner), kRaised);
            outline(g_popup.box, u(kCorner), kTrack);
            for (size_t i = 0; i < g_popup.labels.size(); ++i)
            {
                const Rectangle item = snap({g_popup.box.x + u(5), g_popup.box.y + u(5) + u(kItem) * float(i), g_popup.box.width - u(10), u(kItem)});
                if (CheckCollisionPointRec(in.mouse, item))
                {
                    box(item, u(7), kTrack);
                    g_cursor = MOUSE_CURSOR_POINTING_HAND;
                }
                print(F(fText), g_popup.labels[i], item.x + u(12), item.y + item.height / 2, kText);
            }
        }
        else if (!g_tip.empty())
        {
            const float w = measure(F(fSmall), g_tip) + u(20), h = u(28), screenW = float(GetScreenWidth());
            const float above = g_tipBox.y - h - u(6), x = std::clamp(g_tipBox.x + (g_tipBox.width - w) / 2, u(6), std::max(u(6), screenW - w - u(6)));
            const Rectangle r = snap({x, above > 0 ? above : g_tipBox.y + g_tipBox.height + u(6), w, h});
            box(r, u(7), kHover);
            print(F(fSmall), g_tip, r.x + u(10), r.y + r.height / 2, kText);
        }
        static int cursor = MOUSE_CURSOR_DEFAULT;
        if (g_cursor != cursor) // raylib makes a new system cursor at each call
            SetMouseCursor(cursor = g_cursor);
    }

    bool toggle(const std::string &id, float x, float y, bool on)
    {
        const Rectangle r = snap({x, y, u(kToggleW), u(kToggleH)});
        if (g_draw)
        {
            const float t = ease("toggle " + id, on ? 1.0f : 0.0f), inset = r.height / 2;
            box(r, inset, mix(kTrack, kRed, t));
            disc({r.x + inset + t * (r.width - 2 * inset), r.y + inset}, u(8), mix(kSoft, WHITE, t));
        }
        return hit(r);
    }

    namespace
    {
        constexpr float kSegment = 24; // around a segment's label

        float segmentWidth(const std::string &label) { return std::round(measure(F(fText), label) + u(kSegment)); }
    }

    float segmentsWidth(const std::vector<std::string> &labels)
    {
        float width = u(6);
        for (const std::string &label : labels)
            width += segmentWidth(label);
        return width;
    }

    int segments(const std::string &id, float x, float y, const std::vector<std::string> &labels, int current)
    {
        const Rectangle whole{x, y, segmentsWidth(labels), u(kControl)};
        box(whole, u(kCorner), kWell);
        outline(whole, u(kCorner), kLine);
        std::vector<Rectangle> parts;
        float left = x + u(3);
        for (const std::string &label : labels)
        {
            parts.push_back({left, y + u(3), segmentWidth(label), u(kControl - 6)});
            left += parts.back().width;
        }
        if (g_draw && current >= 0) // the mark slides to the new choice
        {
            const Rectangle &on = parts[size_t(current)];
            const float from = ease("segment " + id, on.x - x), width = ease("segment width " + id, on.width);
            box({x + from, on.y, width, on.height}, u(kCorner - 3), kTrack);
        }
        int clicked = -1;
        for (size_t i = 0; i < parts.size(); ++i)
        {
            print(F(fText), labels[i], parts[i].x + u(kSegment / 2), parts[i].y + parts[i].height / 2, int(i) == current || hot(parts[i]) ? kText : kMute);
            if (hit(parts[i]))
                clicked = int(i);
        }
        return clicked;
    }

    float tabs(float x, float y, float w, const std::vector<std::string> &labels, size_t &current)
    {
        const float height = u(34), gap = u(4);
        float left = x, top = y;
        for (size_t i = 0; i < labels.size(); ++i)
        {
            const float width = std::round(measure(F(fText), labels[i]) + u(24));
            if (left > x && left + width > x + w)
                left = x, top += height + gap;
            const Rectangle r = snap({left, top, width, height});
            if (g_draw)
            {
                const bool on = i == current;
                box(r, u(kCorner), on ? kRaised : mix(kNone, kSurface, glow(labels[i], hot(r))));
                print(F(fText), labels[i], r.x + u(12), r.y + r.height / 2, on || hot(r) ? kText : kMute);
            }
            if (hit(r))
                current = i;
            left += width + gap;
        }
        return top + height - y;
    }

    bool dragging(const std::string &key) { return g_drag == key; }

    bool slider(const std::string &key, float x, float y, int low, int high, double &shown)
    {
        const Rectangle track = snap({x, y + u(kToggleH / 2 - 2), u(kSlider), u(4)});
        const auto at = [&](float mouseX) { return std::round(low + std::clamp((mouseX - track.x) / track.width, 0.0f, 1.0f) * float(high - low)); };
        bool released = false;
        if (g_drag == key && g_draw)
        {
            shown = at(in.mouse.x);
            released = !IsMouseButtonDown(MOUSE_BUTTON_LEFT);
            if (released)
                g_drag.clear();
        }
        else if (hit({track.x - u(8), y, track.width + u(16), u(kToggleH)}))
        {
            g_drag = key;
            shown = at(in.mouse.x);
        }
        if (g_draw)
        {
            const float t = high > low ? std::clamp(float(shown - low) / float(high - low), 0.0f, 1.0f) : 0;
            const Vector2 knob{track.x + track.width * t, track.y + track.height / 2};
            box(track, u(2), kTrack);
            box({track.x, track.y, track.width * t, track.height}, u(2), kRed);
            disc(knob, u(7) + u(1.5f) * glow(key, g_drag == key || hot({knob.x - u(9), knob.y - u(9), u(18), u(18)})), WHITE);
        }
        return released;
    }

    void scrollbar(const std::string &id, Rectangle view, float content, float &scroll)
    {
        const float most = std::max(0.0f, content - view.height);
        scroll = std::clamp(scroll, 0.0f, most);
        if (most <= 0)
            return;
        const float length = std::max(u(30), view.height * view.height / content);
        const Rectangle thumb = snap({view.x + view.width - u(10), view.y + (view.height - length) * scroll / most, u(10), length});
        if (g_drag == id)
        {
            scroll = std::clamp(g_dragFrom + (in.mouse.y - g_dragMouse) * most / (view.height - length), 0.0f, most);
            if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT))
                g_drag.clear();
        }
        else if (hot(thumb) && take())
        {
            g_drag = id;
            g_dragFrom = scroll;
            g_dragMouse = in.mouse.y;
        }
        box({thumb.x + u(2), thumb.y + u(2), thumb.width - u(4), thumb.height - u(4)}, u(3), g_drag == id || hot(thumb) ? kFaint : kTrack);
    }

    float card(float x, float y, float w, std::string_view title, const Content &content, Color line)
    {
        const float pad = u(kPad);
        const auto inner = [&] {
            float h = pad;
            if (!title.empty())
                h += paragraph(F(fBold), title, x + pad, y + h, w - 2 * pad, kText) + u(10);
            return h + content(x + pad, y + h, w - 2 * pad) + pad;
        };
        float height;
        {
            const Measuring measuring;
            height = std::round(inner());
        }
        if (g_draw && visible(y, height))
        {
            box({x, y, w, height}, u(kCardCorner), kSurface);
            outline({x, y, w, height}, u(kCardCorner), line);
            inner();
        }
        return height;
    }

    float row(float x, float y, float w, std::string_view label, std::string_view help, float controlW, float controlH, const std::function<void(float x, float y)> &control)
    {
        const float whatW = w - controlW - u(24), gap = help.empty() ? 0 : u(2);
        float labelH, whatH;
        {
            const Measuring measuring;
            labelH = paragraph(F(fText), label, x, y, whatW, kText);
            whatH = labelH + gap + (help.empty() ? 0 : paragraph(F(fSmall), help, x, y, whatW, kMute));
        }
        const float height = std::max(whatH, controlH), top = y + (height - whatH) / 2;
        paragraph(F(fText), label, x, top, whatW, kText);
        if (!help.empty())
            paragraph(F(fSmall), help, x, top + labelH + gap, whatW, kMute);
        control(x + w - controlW, y + (height - controlH) / 2);
        return height;
    }
}
