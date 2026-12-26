// What the mouse and the keyboard did since the last frame, and the controls the pages are made of. A control is laid
// out and drawn where it is called; nothing is kept but what is being edited, dragged or chosen.
#pragma once

#include "draw.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct GLFWwindow;

namespace launcher
{
    struct Input
    {
        Vector2 mouse{};
        bool click = false; // a left press nothing has taken yet
        bool pressed[8]{};
        float wheel = 0;
        std::vector<int> keys, chars;
        bool free = true; // the mouse is not over the open list
    };
    extern Input in;
    extern int g_cursor; // the mouse cursor this frame ends with

    void watchInput(GLFWwindow *window); // sees every click and wheel step, not one state a frame
    void beginInput();                   // reads the input; the open list and the end of an edit take their share
    void endInput();                     // draws the open list and the tip over the page, and sets the cursor

    bool hot(Rectangle r); // the mouse is on what is drawn there
    bool take();           // the click, once
    bool hit(Rectangle r); // clicked now; a hand over it
    bool keyHit(int key);
    float glow(std::string_view name, bool over); // 0 to 1: how lit a control is, `name` with its rank among the frame's
    void tip(Rectangle r, std::string_view text); // shown while the mouse is on `r`

    enum Look { kPlain, kPrimary, kQuiet };
    float buttonWidth(std::string_view label, Icon symbol = iNone);
    bool button(float x, float y, std::string_view label, Look look = kPlain, bool enabled = true, Icon symbol = iNone);
    bool iconButton(float x, float y, Icon symbol, std::string_view name, bool enabled = true, float side = kControl); // `name`: its tip
    // The one thing to press on a page.
    float bigButtonWidth(std::string_view label);
    bool bigButton(float x, float y, std::string_view label, Look look, bool enabled, Icon symbol);

    struct Field
    {
        std::string text;
        size_t caret = 0;
        float scroll = 0;
        bool edited = false, commit = false;
        Rectangle box{};
        void set(const std::string &value) { text = value, caret = value.size(); }
    };
    extern Field *g_focus; // the box being edited
    // A text box; true when its text was committed (Enter, or a click elsewhere).
    bool textBox(Field &f, Rectangle r, std::string_view placeholder = {}, size_t limit = 0, bool numeric = false);

    // A drop-down list; the index chosen this frame, -1 otherwise.
    int dropdown(const std::string &id, Rectangle r, const std::vector<std::string> &labels, const std::string &current);
    float dropdownWidth(const std::vector<std::string> &labels);
    bool dropdownOpen(const std::string &id);

    constexpr float kToggleW = 40, kToggleH = 22;
    bool toggle(const std::string &id, float x, float y, bool on);

    // A choice of a few, `current` on: the index clicked, -1 otherwise.
    int segments(const std::string &id, float x, float y, const std::vector<std::string> &labels, int current);
    float segmentsWidth(const std::vector<std::string> &labels);

    // The parts of a page, one shown at a time, on as many lines as `w` asks for. `current` changes with a click;
    // returns the height.
    float tabs(float x, float y, float w, const std::vector<std::string> &labels, size_t &current);

    // A slider; true when it is let go. `shown` follows the mouse while it drags.
    constexpr float kSlider = 180;
    bool slider(const std::string &key, float x, float y, int low, int high, double &shown);
    bool dragging(const std::string &key);
    void scrollbar(const std::string &id, Rectangle view, float content, float &scroll);

    // What `content` lays out from (x, y) in width w (it returns its height), under its title.
    using Content = std::function<float(float x, float y, float w)>;
    float card(float x, float y, float w, std::string_view title, const Content &content, Color line = kNone);

    // A line of a card: what it is, with a smaller text under it, then its control on the right, `controlW` wide.
    float row(float x, float y, float w, std::string_view label, std::string_view help, float controlW, float controlH, const std::function<void(float x, float y)> &control);
}
