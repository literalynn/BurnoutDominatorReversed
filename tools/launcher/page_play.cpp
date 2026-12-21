// The Play page: the ISO, the installation, the save profiles, and the Play button.
#include "window.h"

#include <algorithm>
#include <cmath>

namespace launcher
{
    namespace
    {
        bool g_purgeOpen = false; // the warning before the build files are deleted
        bool g_newOpen = false;   // the new profile's boxes
        Field g_newName, g_newSaves;

        void showConsole(const Json &) { g.nextPage = kConsole; }

        void installing(const Json &answer) // the launcher has the ISO's path now
        {
            g.iso.edited = false;
            showConsole(answer);
        }

        // A box for a path with its "Browse" button, whose dialog `command` opens.
        void pathBox(Field &path, float x, float y, float w, std::string_view placeholder, const char *command)
        {
            const float browse = buttonWidth(tr("Browse"));
            textBox(path, {x, y, w - browse - u(8), u(kControl)}, placeholder, u(11));
            if (button(x + w - browse, y, tr("Browse")))
                api(command, "{}", [&path](const Json &answer) {
                    if (answer["path"].text.empty())
                        return;
                    path.set(answer["path"].text);
                    path.edited = true;
                });
        }

        float disc(float x, float y, float w)
        {
            pathBox(g.iso, x, y, w, tr("Path of your Burnout Dominator ISO"), "browse");
            const float h = u(kControl + 10);
            return h + hint(tr("Your own Burnout Dominator ISO, European version (SLES-54627). Keep it where it is: the game reads it at every launch."), x, y + h, w);
        }

        // --- Installation -----------------------------------------------------------

        void checkMark(Vector2 centre, bool done)
        {
            if (!g_draw)
                return;
            if (!done)
                return DrawRing(centre, u(8) - u(1.5f), u(8), 0, 360, 0, alpha(kRed, 0.7f));
            DrawCircleV(centre, u(8), kDone);
            const Vector2 a{centre.x - u(3.7f), centre.y + u(0.3f)}, b{centre.x - u(1.3f), centre.y + u(2.7f)}, c{centre.x + u(3.7f), centre.y - u(2.7f)};
            DrawLineEx(a, b, u(1.7f), kText);
            DrawLineEx(b, c, u(1.7f), kText);
        }

        float steps(float x, float y, float w)
        {
            const std::vector<Json::Field> &list = g.state["steps"].fields;
            const float column = (w - u(18)) / 2;
            for (size_t i = 0; i < list.size(); ++i)
            {
                const float left = x + float(i % 2) * (column + u(18)), middle = y + float(i / 2) * u(29) + u(10.5f);
                const bool done = list[i].second.yes();
                checkMark({std::round(left + u(8)), std::round(middle)}, done);
                print(F(fText), list[i].first, left + u(26), middle, done ? kText : kMute);
            }
            return float((list.size() + 1) / 2) * u(29) - u(8);
        }

        // Without a C++ compiler, the launcher offers to download one.
        float compilerOffer(const Json &offer, float x, float y, float w)
        {
            if (g_draw)
                DrawRectangleRec(snap({x, y, w, hairline()}), kLine);
            const bool licence = !offer["licence"].text.empty();
            float h = u(14);
            h += paragraph(F(fText), offer["text"].text, x, y + h, w, u(21), kText) + u(12);
            const std::string_view accept = tr("Accept the licence and download");
            if (button(x, y + h, accept, kPrimary, !busy() && licence))
                act("download-compiler", body({{"iso", g.iso.text}}), installing);
            if (licence && button(x + buttonWidth(accept) + u(8), y + h, tr("Licence terms"), kQuiet))
                api("licence");
            h += u(kControl + 10);
            return h + hint(offer["hint"].text, x, y + h, w);
        }

        // Deletes the build files; the game stays playable.
        float purge(float x, float y, float w)
        {
            const std::string &warning = g.state["purge"].text;
            if (warning.empty()) // nothing to delete, or no game to keep
            {
                g_purgeOpen = false;
                return 0;
            }
            float h = u(6);
            if (button(x, y + h, tr("Free up disk space"), kQuiet, !busy()))
                g_purgeOpen = !g_purgeOpen;
            h += u(kControl);
            if (!g_purgeOpen)
                return h;
            h += u(10);
            h += hint(warning, x, y + h, w) + u(12);
            const std::string_view go = tr("Delete the build files");
            if (button(x, y + h, go, kPrimary, !busy()))
                act("purge", "{}", [](const Json &answer) {
                    g_purgeOpen = false;
                    showConsole(answer);
                });
            if (button(x + buttonWidth(go) + u(8), y + h, tr("Cancel"), kQuiet))
                g_purgeOpen = false;
            return h + u(kControl);
        }

        float installation(float x, float y, float w)
        {
            float h = steps(x, y, w) + u(16);
            const Json &offer = g.state["compiler"];
            const bool compiler = offer["text"].text.empty();
            if (!compiler)
                h += compilerOffer(offer, x, y + h, w) + u(16);
            const std::string_view build = tr("Generate the code and build the game");
            const float noteX = buttonWidth(build) + u(6);
            const std::vector<std::string_view> note = wrap(F(fNote), tr("30 to 90 minutes the first time, a few minutes after an update."), w - noteX);
            const float noteH = u(19.5f) * float(note.size()), height = std::max(u(kControl), noteH);
            if (button(x, y + h + (height - u(kControl)) / 2, build, kPlain, !busy() && compiler))
                act("install", body({{"iso", g.iso.text}}), installing);
            for (size_t i = 0; i < note.size(); ++i)
                print(F(fNote), note[i], x + noteX, y + h + (height - noteH) / 2 + u(19.5f) * (float(i) + 0.5f), kMute);
            h += height;
            return h + purge(x, y + h, w);
        }

        // --- Save profiles ------------------------------------------------------------

        float newProfile(float x, float y, float w)
        {
            float h = 0;
            const bool entered = textBox(g_newName, {x, y, u(260), u(kControl)}, tr("Name of the new profile"), u(11), 40) && g_focus == &g_newName;
            h += u(kControl + 8);
            pathBox(g_newSaves, x, y + h, w, tr("Optional: a folder of saves to copy into it"), "browse-saves");
            h += u(kControl + 10);
            h += rich(runs(tr("To bring saves from elsewhere, give their folder: a save folder (it holds icon.sys), the folder above it, or a profile's "
                              "folder (another installation's `save\\Default`, or its `work\\local`). They are copied; the originals stay where they are.")),
                      fSmall, fSmall, x, y + h, w, u(18.75f), kMute, kMute) + u(10);
            if (button(x, y + h, tr("Create the profile"), kPrimary) || entered)
            {
                const bool copied = g_newSaves.text.find_first_not_of(' ') != std::string::npos;
                act("new-profile", body({{"name", g_newName.text}, {"saves", g_newSaves.text}}), [copied](const Json &) {
                    if (copied)
                        toast(std::string(tr("The saves were copied into the new profile.")));
                    g_newName = g_newSaves = Field{};
                    g_newOpen = false;
                    g_focus = nullptr;
                });
            }
            return h + u(kControl);
        }

        float profiles(float x, float y, float w)
        {
            std::vector<std::string> names;
            for (const Json &name : g.state["profiles"].items)
                names.push_back(name.text);
            const int chosen = dropdown("profile", {x, y, u(260), u(kControl)}, names, g.profile);
            if (chosen >= 0)
            {
                g.profile = names[size_t(chosen)];
                act("select", body({{"profile", g.profile}}));
            }
            const float next = x + u(260 + 8);
            if (button(next, y, tr("New")))
            {
                g_newOpen = !g_newOpen;
                g_focus = g_newOpen ? &g_newName : g_focus;
            }
            if (button(next + buttonWidth(tr("New")) + u(8), y, tr("Open its folder"), kQuiet))
                api("open-profile", body({{"profile", g.profile}}));
            float h = u(kControl + 10);
            if (g_newOpen)
                h += newProfile(x, y + h, w) + u(10);
            const std::string &saves = g.state["saves"].text;
            return h + hint(saves.empty() ? std::string(tr("Each profile has its own memory card and save states."))
                                          : tr("Each profile has its own memory card and save states, in {}.", saves), x, y + h, w);
        }

        // --- Play ---------------------------------------------------------------------

        float launch(float x, float y, float w)
        {
            const Json &s = g.state;
            const bool installed = s["ready"].yes(), ready = installed && !busy();
            const Rectangle play = snap({x, y + u(5), w, u(56)});
            const bool over = ready && hot(play);
            box(play, u(10), kNone, !ready ? kRaised : over ? kRedHover : kRed);
            const std::string_view label = tr("Play");
            const float spacing = std::round(u(0.34f));
            print(F(fGo), label, play.x + (play.width - measure(F(fGo), label, spacing)) / 2, play.y + play.height / 2, ready ? WHITE : kOff, spacing);
            if (ready && hit(play))
                act("play", body({{"profile", g.profile}}), showConsole);
            float h = u(5 + 56 + 14);
            const std::string status = !busy() ? std::string(tr(installed ? "Ready." : "Give the ISO, then generate the code and build the game."))
                                       : s["phase"].text.empty() ? tr("{} running", s["running"].text)
                                                                 : s["phase"].text;
            h += std::max(u(21), paragraph(F(fNote), status, x, y + h, w, u(19.5f), busy() ? kText : kMute, true));
            if (const int done = progress(); done >= 0)
                h += paragraph(F(fNote), std::to_string(done) + " %", x, y + h, w, u(19.5f), kText, true);
            h += u(10);
            const std::string_view stop = tr("Stop");
            if (button(x + (w - buttonWidth(stop)) / 2, y + h, stop, kQuiet, busy()))
                act("stop");
            return h + u(kControl);
        }
    }

    float playPage(float x, float y, float w, Rectangle view)
    {
        const float top = y;
        if (const std::string &missing = g.state["missing"].text; !missing.empty())
            y += card(x, y, w, tr("Before the first installation"), [&](float cx, float cy, float cw) {
                return paragraph(F(fText), missing, cx, cy, cw, u(21), kText);
            }, {alpha(kRed, 0.45f), kRed}) + u(kGap);
        const bool one = narrow();
        const float leftW = one ? w : w - u(340 + 18);
        float left = y;
        left += card(x, left, leftW, tr("Game disc"), disc) + u(kGap);
        left += card(x, left, leftW, tr("Installation"), installation) + u(kGap);
        left += card(x, left, leftW, tr("Save profile"), profiles) + u(kGap);
        if (one)
            return left + card(x, left, w, "", launch) + u(kGap) - top;

        // Beside them, the Play card stays in view while the page scrolls.
        const float right = x + leftW + u(18);
        float height;
        {
            const Measuring measuring;
            height = card(right, y, u(340), "", launch);
        }
        card(right, std::max(y, std::min(view.y, left - u(kGap) - height)), u(340), "", launch);
        return std::max(left, y + height + u(kGap)) - top;
    }
}
