// The Console page: what the installation, the game and the updates print.
#include "window.h"

#include <algorithm>
#include <cmath>

namespace launcher
{
    namespace
    {
        constexpr float kNearEnd = 30; // the console follows its last line from here

        struct Row // a piece of a line that fits the console's width
        {
            size_t line, from, size;
        };

        std::vector<Row> rowsOf(const std::vector<std::string> &lines, size_t columns)
        {
            std::vector<Row> rows;
            for (size_t line = 0; line < lines.size(); ++line)
            {
                if (lines[line].size() <= columns) // most of them: nothing to count
                {
                    rows.push_back({line, 0, lines[line].size()});
                    continue;
                }
                size_t from = 0;
                do
                {
                    size_t to = from;
                    for (size_t n = 0; n < columns && to < lines[line].size(); ++n)
                        nextCodepoint(lines[line], to);
                    rows.push_back({line, from, to - from});
                    from = to;
                } while (from < lines[line].size());
            }
            return rows;
        }

        void toolbar(float x, float y)
        {
            Console &console = g.console;
            const auto next = [&](std::string_view label, Look look, bool enabled = true) {
                const float at = x;
                x += buttonWidth(label) + u(8);
                return button(at, y, label, look, enabled);
            };
            if (next(tr("Stop"), kPlain, busy()))
                act("stop");
            if (next(tr("Copy all"), kQuiet))
            {
                std::string all;
                for (const std::string &line : console.lines)
                    all += line + "\n";
                SetClipboardText(all.c_str());
            }
            if (next(tr("Clear"), kQuiet))
                console.clear();
            if (busy())
                print(F(fNote), tr("{} running", g.state["running"].text) + ".", x + u(6), y + u(kControl / 2), kMute);
        }
    }

    void consolePage(float x, float y, float w, float bottom)
    {
        toolbar(x, y);
        y += u(kControl + 12);

        Console &console = g.console;
        const Rectangle frame = snap({x, y, w, std::max(u(160), bottom - y)});
        const Rectangle text{frame.x + u(17), frame.y + u(15), frame.width - u(34) - u(6), frame.height - u(30)};
        const float lineHeight = std::round(u(18));
        const std::vector<Row> rows = rowsOf(console.lines, size_t(std::max(1.0f, std::floor(text.width / advanceOf(F(fMono), 'M')))));
        const float content = float(rows.size()) * lineHeight, most = std::max(0.0f, content - text.height);
        if (console.atEnd)
            console.scroll = most;
        const float before = console.scroll;
        if (in.free && in.wheel != 0 && CheckCollisionPointRec(in.mouse, frame))
            console.scroll -= in.wheel * 3 * lineHeight;
        box(frame, u(12), kLine, kLog);
        scrollbar("log", {frame.x, text.y, frame.width - u(3), text.height}, content, console.scroll);
        if (console.scroll != before) // moved, by the wheel or its bar
            console.atEnd = console.scroll >= most - u(kNearEnd);

        pushClip({frame.x + 1, text.y, frame.width - 2, text.height});
        for (size_t r = size_t(console.scroll / lineHeight); r < rows.size(); ++r)
        {
            const float top = text.y + float(r) * lineHeight - console.scroll;
            if (top >= text.y + text.height)
                break;
            print(F(fMono), std::string_view(console.lines[rows[r].line]).substr(rows[r].from, rows[r].size), text.x, top + lineHeight / 2, kLogText);
        }
        popClip();
    }
}
