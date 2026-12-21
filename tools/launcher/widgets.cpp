#include "widgets.h"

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
        constexpr float kItem = 30; // the height of a line of an open list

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

        if (g_popup.open)
        {
            in.free = !CheckCollisionPointRec(in.mouse, g_popup.box);
            if (in.click)
            {
                const int index = int((in.mouse.y - g_popup.box.y - u(4)) / u(kItem));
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

    float buttonWidth(std::string_view label) { return std::round(measure(F(fText), label) + u(30)); }

    bool button(float x, float y, std::string_view label, Look look, bool enabled)
    {
        const Rectangle r = snap({x, y, buttonWidth(label), u(kControl)});
        const bool over = enabled && hot(r);
        if (over)
            g_cursor = MOUSE_CURSOR_POINTING_HAND;
        if (g_draw)
        {
            Color back = look == kPrimary ? kRed : look == kQuiet ? kNone : kRaised;
            Color line = back.a ? (look == kPrimary ? kRed : kLine) : kNone, ink = look == kPrimary ? WHITE : look == kQuiet ? kMute : kText;
            if (over)
            {
                back = look == kPrimary ? kRedHover : look == kQuiet ? kRaised : kHover;
                line = look == kPrimary ? kRedHover : look == kQuiet ? kLine : kHoverLine;
                ink = look == kQuiet ? kText : ink;
            }
            const float a = enabled ? 1.0f : 0.4f;
            box(r, u(8), alpha(line, a), alpha(back, a));
            print(F(fText), label, r.x + u(15), r.y + r.height / 2, alpha(ink, a));
        }
        return over && take();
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

    bool textBox(Field &f, Rectangle r, std::string_view placeholder, float padding, size_t limit, bool numeric)
    {
        r = snap(r);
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
            if (focused)
                box({r.x - u(3), r.y - u(3), r.width + u(6), r.height + u(6)}, u(11), alpha(kRed, 0.14f), kNone, u(3));
            box(r, u(8), focused ? kRed : kLine, kBg);
            pushClip({inner - 1, r.y, room + 2, r.height});
            if (f.text.empty())
                print(face, placeholder, inner, middle, kHint);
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
                width = std::max(width, measure(F(fText), label) + u(36));
            const float height = u(kItem) * float(labels.size()) + u(8);
            const float below = r.y + r.height + u(4), above = r.y - u(4) - height;
            g_popup = {id, snap({r.x, below + height > float(GetScreenHeight()) && above > 0 ? above : below, width, height}), labels, -1, true};
        }
        if (g_draw)
        {
            const bool open = dropdownOpen(id);
            box(r, u(8), open ? kRed : kLine, kBg);
            pushClip({r.x, r.y, r.width - u(24), r.height});
            print(F(fText), current, r.x + u(11), r.y + r.height / 2, kText);
            popClip();
            const Vector2 tip{r.x + r.width - u(15), r.y + r.height / 2 + u(2.5f)};
            DrawLineEx({tip.x - u(4), tip.y - u(4)}, tip, u(1.5f), kMute);
            DrawLineEx(tip, {tip.x + u(4), tip.y - u(4)}, u(1.5f), kMute);
        }
        return chosen;
    }
    float dropdownWidth(const std::vector<std::string> &labels, float padding)
    {
        float width = 0;
        for (const std::string &label : labels)
            width = std::max(width, measure(F(fText), label));
        return std::round(width + 2 * padding + u(24));
    }

    bool dropdownOpen(const std::string &id) { return g_popup.open && g_popup.id == id; }

    void endInput()
    {
        if (g_popup.open)
        {
            box(g_popup.box, u(8), kLine, kRaised);
            for (size_t i = 0; i < g_popup.labels.size(); ++i)
            {
                const Rectangle item = snap({g_popup.box.x + u(4), g_popup.box.y + u(4) + u(kItem) * float(i), g_popup.box.width - u(8), u(kItem)});
                if (CheckCollisionPointRec(in.mouse, item))
                {
                    box(item, u(6), kNone, kTrack);
                    g_cursor = MOUSE_CURSOR_POINTING_HAND;
                }
                print(F(fText), g_popup.labels[i], item.x + u(10), item.y + item.height / 2, kText);
            }
        }
        static int cursor = MOUSE_CURSOR_DEFAULT;
        if (g_cursor != cursor) // raylib makes a new system cursor at each call
            SetMouseCursor(cursor = g_cursor);
    }

    bool toggle(float x, float y, bool on)
    {
        const Rectangle r = snap({x, y, u(38), u(22)});
        if (g_draw)
        {
            box(r, r.height / 2, kNone, on ? kRed : kTrack);
            DrawCircleV({r.x + u(on ? 27.0f : 11.0f), r.y + r.height / 2}, u(8), on ? WHITE : kMute);
        }
        return hit(r);
    }

    namespace
    {
        float segmentWidth(const std::string &label) { return std::round(measure(F(fText), label) + u(24)); }
    }

    float segmentsWidth(const std::vector<std::string> &labels)
    {
        float width = u(6);
        for (const std::string &label : labels)
            width += segmentWidth(label);
        return width;
    }

    int segments(float x, float y, const std::vector<std::string> &labels, int current)
    {
        box({x, y, segmentsWidth(labels), u(35)}, u(9), kLine, kBg);
        int clicked = -1;
        float cx = x + u(3);
        for (int i = 0; i < int(labels.size()); ++i)
        {
            const std::string &label = labels[size_t(i)];
            const Rectangle r = snap({cx, y + u(3), segmentWidth(label), u(29)});
            if (i == current)
                box(r, u(7), kNone, kTrack);
            print(F(fText), label, r.x + u(12), r.y + r.height / 2, i == current ? kText : kMute);
            if (hit(r))
                clicked = i;
            cx += r.width;
        }
        return clicked;
    }

    bool dragging(const std::string &key) { return g_drag == key; }

    bool slider(const std::string &key, float x, float y, int low, int high, double &shown)
    {
        const Rectangle track = snap({x, y + u(10.5f) - u(2), u(170), u(4)});
        const auto at = [&](float mouseX) { return std::round(low + std::clamp((mouseX - track.x) / track.width, 0.0f, 1.0f) * float(high - low)); };
        bool released = false;
        if (g_drag == key && g_draw)
        {
            shown = at(in.mouse.x);
            released = !IsMouseButtonDown(MOUSE_BUTTON_LEFT);
            if (released)
                g_drag.clear();
        }
        else if (hit({track.x - u(8), y, track.width + u(16), u(21)}))
        {
            g_drag = key;
            shown = at(in.mouse.x);
        }
        if (g_draw)
        {
            const float t = high > low ? std::clamp(float(shown - low) / float(high - low), 0.0f, 1.0f) : 0;
            box(track, u(2), kNone, kTrack);
            box({track.x, track.y, track.width * t, track.height}, u(2), kNone, kRed);
            DrawCircleV({track.x + track.width * t, track.y + track.height / 2}, u(8), kRed);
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
        box({thumb.x + u(2), thumb.y + u(2), thumb.width - u(4), thumb.height - u(4)}, u(3), kNone, g_drag == id || hot(thumb) ? kDone : kTrack);
    }

    float card(float x, float y, float w, std::string_view title, const Content &content, const CardLook &look)
    {
        const auto inner = [&]() {
            float h = u(17);
            if (!title.empty())
            {
                const float line = look.plainTitle ? u(21) : u(16.5f);
                const std::string shown = look.plainTitle ? std::string(title) : upper(title);
                print(F(look.plainTitle ? fBold : fHead), shown, x + u(19), y + h + line / 2, look.title, look.plainTitle ? 0 : std::round(u(1)));
                h += line + u(12);
            }
            return h + content(x + u(19), y + h, w - u(38)) + u(19);
        };
        float height;
        {
            const Measuring measuring;
            height = std::round(inner());
        }
        if (g_draw && visible(y, height))
        {
            box({x, y, w, height}, u(12), look.border, kSurface);
            inner();
        }
        return height;
    }
}
