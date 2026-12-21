// The Updates page: the check, the update, and the changelog.
#include "window.h"

#include <algorithm>
#include <cmath>

namespace launcher
{
    namespace
    {
        // The lines of a changelog entry, "- text", as a list.
        float entryText(const std::string &text, float x, float y, float w)
        {
            float h = 0;
            for (size_t start = 0; start < text.size();)
            {
                const size_t end = std::min(text.find('\n', start), text.size());
                std::string_view line = std::string_view(text).substr(start, end - start);
                start = end + 1;
                const size_t from = line.find_first_not_of(" \t");
                if (from == std::string_view::npos)
                    continue;
                line.remove_prefix(from);
                if (line.rfind("- ", 0) == 0)
                    line.remove_prefix(std::min(line.find_first_not_of(' ', 1), line.size()));
                if (g_draw)
                    DrawCircleV({std::round(x + u(7)), std::round(y + h + u(10.5f))}, u(2.5f), kLogText);
                h += rich(runs(line), fText, fBold, x + u(18), y + h, w - u(18), u(21), kLogText, kText) + u(6);
            }
            return h;
        }
    }

    float updatesPage(float x, float y, float w)
    {
        const float top = y;
        const Json &updates = g.state["updates"];
        const bool behind = updates["behind"].yes();
        const std::string_view check = tr("Check for updates"), update = tr("Update now");
        const float updateX = x + buttonWidth(check) + u(8), noteX = updateX + buttonWidth(update) + u(14);
        if (button(x, y, check))
        {
            g.note = tr("Checking...");
            api("check-updates");
        }
        if (button(updateX, y, update, kPrimary, behind && !busy()))
            act("update", "{}", [](const Json &) { g.nextPage = kConsole; });
        print(F(fNote), g.note.empty() ? updates["note"].text : g.note, noteX, y + u(kControl / 2), kMute);
        y += u(kControl + 12);
        if (behind)
            y += hint(tr("What the update brings"), x, y, w) + u(12);
        for (const Json &entry : (behind ? updates["new"] : g.state["changelog"]).items) // [version, text]
            y += card(x, y, w, entry[0].text, [&](float cx, float cy, float cw) { return entryText(entry[1].text, cx, cy, cw); }, {kLine, kText, true}) + u(kGap);
        return y - top;
    }
}
