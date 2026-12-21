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
    void endInput();                     // draws the open list over the page, and sets the cursor

    bool hot(Rectangle r); // the mouse is on what is drawn there
    bool take();           // the click, once
    bool hit(Rectangle r); // clicked now; a hand over it
    bool keyHit(int key);

    constexpr float kControl = 39; // the height of a button or a text box, in CSS pixels
    enum Look { kPlain, kPrimary, kQuiet };
    float buttonWidth(std::string_view label);
    bool button(float x, float y, std::string_view label, Look look = kPlain, bool enabled = true);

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
    bool textBox(Field &f, Rectangle r, std::string_view placeholder, float padding, size_t limit = 0, bool numeric = false);

    // A drop-down list; the index chosen this frame, -1 otherwise.
    int dropdown(const std::string &id, Rectangle r, const std::vector<std::string> &labels, const std::string &current);
    float dropdownWidth(const std::vector<std::string> &labels, float padding);
    bool dropdownOpen(const std::string &id);

    bool toggle(float x, float y, bool on);

    // A choice of a few, `current` on: the index clicked, -1 otherwise.
    int segments(float x, float y, const std::vector<std::string> &labels, int current);
    float segmentsWidth(const std::vector<std::string> &labels);

    // A slider; true when it is let go. `shown` follows the mouse while it drags.
    bool slider(const std::string &key, float x, float y, int low, int high, double &shown);
    bool dragging(const std::string &key);
    void scrollbar(const std::string &id, Rectangle view, float content, float &scroll);

    // A card: its title, then what `content` lays out from (x, y) in width w (it returns its height).
    using Content = std::function<float(float x, float y, float w)>;
    struct CardLook
    {
        Color border = kLine, title = kMute;
        bool plainTitle = false; // as written, not small capitals
    };
    float card(float x, float y, float w, std::string_view title, const Content &content, const CardLook &look = {});
}
