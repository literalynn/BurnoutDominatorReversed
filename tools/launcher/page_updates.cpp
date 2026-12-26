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
                disc({std::round(x + u(3)), std::round(y + h + lineHeight(F(fText)) / 2)}, u(2.5f), kFaint);
                h += rich(runs(line), fText, x + u(18), y + h, w - u(18), kSoft, kText) + u(8);
            }
            return h - u(8);
        }
    }

    float updatesPage(float x, float y, float w)
    {
        const float top = y;
        const Json &updates = g.state["updates"];
        const bool behind = updates["behind"].yes();
        const std::string_view check = tr("Check for updates"), update = tr("Update now");
        const std::string &version = g.state["version"].text;
        y += heading(tr("Updates"), {}, x, y, w) + u(20);
        const float checkW = buttonWidth(check), updateW = behind ? buttonWidth(update) + u(kNear) : 0;
        y += card(x, y, w, "", [&](float cx, float cy, float cw) {
            return row(cx, cy, cw, version.empty() ? "Burnout Dominator Reversed" : tr("Version {}", version), g.checking ? tr("Checking...") : std::string_view(updates["note"].text), checkW + updateW, u(kControl), [&](float bx, float by) {
                if (button(bx, by, check, kPlain, !g.checking))
                {
                    g.checking = true;
                    api("check-updates");
                }
                if (behind && button(bx + checkW + u(kNear), by, update, kPrimary, !busy()))
                    act("update", "{}", [](const Json &) { go(kConsole); });
            });
        }, behind ? alpha(kRed, 0.55f) : kNone) + u(28);
        y += paragraph(F(fBold), behind ? tr("What the update brings") : tr("What changed"), x, y, w, kText) + u(12);
        for (const Json &entry : (behind ? updates["new"] : g.state["changelog"]).items) // [version, text]
            y += card(x, y, w, entry[0].text, [&](float cx, float cy, float cw) { return entryText(entry[1].text, cx, cy, cw); }) + u(kGap);
        return y - u(kGap) - top;
    }
}
