// The Mods page: the mods in the folder, on or off, and those the launcher can download into it.
#include "window.h"

#include <cmath>

namespace launcher
{
    float modsPage(float x, float y, float w)
    {
        const float top = y;
        y += heading(tr("Mods"), tr("They change the game's looks. What you turn on or off here applies the next time the game starts."), x, y, w) + u(20);
        y += card(x, y, w, "", [&](float cx, float cy, float cw) {
            float h = 0;
            for (const Json &mod : g.state["mods"].items)
            {
                const std::string &id = mod["id"].text, &author = mod["author"].text;
                std::string text = mod["text"].text;
                for (const std::string &more : {mod["size"].text, author.empty() ? author : tr("By {}.", author)})
                    text += (text.empty() || more.empty() ? "" : " ") + more;
                const bool installed = mod["installed"].yes(), coming = mod["coming"].yes(), on = mod["on"].yes();
                const std::string_view download = tr("Download");
                const float controlW = installed ? u(kToggleW) : coming ? u(160) : buttonWidth(download, iUpdates);
                if (h > 0)
                {
                    rule(cx, cy + h + u(14), cw);
                    h += u(29);
                }
                h += row(cx, cy + h, cw, mod["name"].text, text, controlW, u(installed ? kToggleH : kControl), [&](float bx, float by) {
                    if (installed)
                    {
                        if (toggle("mod " + id, bx, by, on))
                            act("turn-mod", body({{"mod", id}, {"on", on ? "false" : "true"}}));
                    }
                    else if (coming)
                        bar({bx, by + std::round(u(kControl - 6) / 2), controlW, u(6)}, progress() < 0 ? -1.0f : float(progress()) / 100);
                    else if (button(bx, by, download, kPrimary, !busy(), iUpdates))
                        act("download-mod", body({{"mod", id}}));
                });
            }
            return h;
        }) + u(kGap);
        const std::string_view open = tr("Open the folder");
        y += card(x, y, w, "", [&](float cx, float cy, float cw) {
            return row(cx, cy, cw, tr("Mods folder"), tr("A texture pack made for PCSX2 works if its images are .dds files: put its folder in {}.", g.state["mods_folder"].text), buttonWidth(open, iFolder), u(kControl),
                       [&](float bx, float by) {
                           if (button(bx, by, open, kPlain, true, iFolder))
                               api("open-mods");
                       });
        });
        return y - top;
    }
}
