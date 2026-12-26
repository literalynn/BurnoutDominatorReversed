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
                        n += nextCodepoint(lines[line], to) >= 0x2E80; // Japanese takes two columns
                    rows.push_back({line, from, to - from});
                    from = to;
                } while (from < lines[line].size());
            }
            return rows;
        }

        // Its buttons, against the right edge.
        void toolbar(float right, float y)
        {
            const auto next = [&](std::string_view label, Icon symbol, bool enabled) {
                right -= buttonWidth(label, symbol) + u(kNear);
                return button(right + u(kNear), y, label, kPlain, enabled, symbol);
            };
            Console &console = g.console;
            if (busy() && next(tr("Stop"), iStop, true))
                act("stop");
            if (next(tr("Copy all"), iNone, !console.lines.empty()))
            {
                std::string all;
                for (const std::string &line : console.lines)
                    all += line + "\n";
                SetClipboardText(all.c_str());
                toast(std::string(tr("Copied.")));
            }
            if (next(tr("Clear"), iNone, !console.lines.empty()))
                console.clear();
        }

        // The steps stand out from what they print, and what went wrong from both.
        Color inkOf(const std::string &line)
        {
            if (line.starts_with("==") || line.starts_with("Running: "))
                return kText;
            return line.starts_with("ERROR") || line.find(" error ") != std::string::npos || line.find(": error:") != std::string::npos ? kRedHover : kMute;
        }
    }

    void consolePage(float x, float y, float w, float bottom)
    {
        heading(tr("Console"), {}, x, y, w);
        toolbar(x + w, y);
        y += u(kControl + 16);

        Console &console = g.console;
        const Rectangle frame = snap({x, y, w, std::max(u(160), bottom - y)});
        const Rectangle text{frame.x + u(17), frame.y + u(15), frame.width - u(34) - u(6), frame.height - u(30)};
        const float step = std::round(u(18));
        const std::vector<Row> rows = rowsOf(console.lines, size_t(std::max(1.0f, std::floor(text.width / advanceOf(F(fMono), 'M')))));
        const float content = float(rows.size()) * step, most = std::max(0.0f, content - text.height);
        if (console.atEnd)
            console.scroll = most;
        const float before = console.scroll;
        if (in.free && in.wheel != 0 && CheckCollisionPointRec(in.mouse, frame))
            console.scroll -= in.wheel * 3 * step;
        box(frame, u(kCardCorner), kLog);
        outline(frame, u(kCardCorner), kLine);
        if (rows.empty())
            paragraph(F(fText), tr("What the installation, the game and the updates print shows here."), frame.x + u(kPad), frame.y + frame.height / 2 - u(10), frame.width - u(2 * kPad), kFaint, true);
        scrollbar("log", {frame.x, text.y, frame.width - u(3), text.height}, content, console.scroll);
        if (console.scroll != before) // moved, by the wheel or its bar
            console.atEnd = console.scroll >= most - u(kNearEnd);

        pushClip({frame.x + 1, text.y, frame.width - 2, text.height});
        for (size_t r = size_t(console.scroll / step); r < rows.size(); ++r)
        {
            const float top = text.y + float(r) * step - console.scroll;
            if (top >= text.y + text.height)
                break;
            print(F(fMono), std::string_view(console.lines[rows[r].line]).substr(rows[r].from, rows[r].size), text.x, top + step / 2, inkOf(console.lines[rows[r].line]));
        }
        popClip();
    }
}
