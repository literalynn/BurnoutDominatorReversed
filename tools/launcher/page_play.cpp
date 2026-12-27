// The Play page: the one thing to do next (install, play, or what runs), the installation's steps until the game is
// there, then the save profile, the disc and the installation.
#include "window.h"

#include <algorithm>
#include <cmath>

namespace launcher
{
    namespace
    {
        enum Part { kFolded, kNewProfile, kDisc, kPurge };
        Part g_open = kFolded; // the part of the page that is unfolded
        Field g_newName, g_newSaves;
        bool g_newUnlocked;

        void unfold(Part part) { g_open = g_open == part ? kFolded : part; }

        void install(const std::string &iso)
        {
            const bool offered = !g.state["compiler"]["text"].text.empty(); // without a C++ compiler, one to download
            act(offered ? "download-compiler" : "install", body({{"iso", iso}}), [](const Json &) {
                g.iso.edited = false; // the launcher has it now
                g_open = kFolded;
            });
        }

        // A box for a path with its "Browse" button, whose dialog `command` opens.
        void pathBox(Field &path, float x, float y, float w, std::string_view placeholder, const char *command)
        {
            const float browse = buttonWidth(tr("Browse"));
            textBox(path, {x, y, w - browse - u(kNear), u(kControl)}, placeholder);
            if (button(x + w - browse, y, tr("Browse")))
                api(command, "{}", [&path](const Json &answer) {
                    if (answer["path"].text.empty())
                        return;
                    path.set(answer["path"].text);
                    path.edited = true;
                });
        }

        float discBox(float x, float y, float w)
        {
            pathBox(g.iso, x, y, w, tr("Path of your Burnout Dominator ISO"), "browse");
            const float h = u(kControl + kNear);
            return h + hint(tr("Your own Burnout Dominator ISO: European, American, Japanese, Asian or Korean. Keep it where it is: the game reads it at every launch."), x, y + h, w);
        }

        bool given(const Field &f) { return f.text.find_first_not_of(' ') != std::string::npos; }

        // --- What to do now -----------------------------------------------------------

        struct Now
        {
            std::string_view title;
            std::string text;
            std::string_view button;
            Look look = kPrimary;
            Icon symbol = iPlay;
            bool enabled = true;
            void (*press)() = nullptr;
        };

        Now now()
        {
            const Json &s = g.state;
            const auto stop = [] { act("stop"); };
            if (playing())
                return {"Burnout Dominator", std::string(tr("The game is running.")), tr("Stop"), kPlain, iStop, true, stop};
            if (busy())
                return {s["running"].text, s["phase"].text, tr("Stop"), kPlain, iStop, true, stop};
            if (s["ready"].yes())
                return {"Burnout Dominator", std::string(tr("Ready.")), tr("Play"), kPrimary, iPlay, true, [] { act("play", body({{"profile", g.profile}})); }};
            const Json &offer = s["compiler"];
            const bool offered = !offer["text"].text.empty();
            return {tr("Install the game"), std::string(tr(s["windows"].yes() ? "Choose your disc image: the launcher does the rest, in 10 to 30 minutes."
                                                                             : "Choose your disc image: the launcher does the rest, in 30 to 90 minutes.")),
                    offered ? tr("Accept the licence and download") : tr("Install"), kPrimary, iUpdates,
                    given(g.iso) && (!offered || !offer["licence"].text.empty()), [] { install(g.iso.text); }};
        }

        float hero(float x, float y, float w)
        {
            const Now what = now();
            const float pad = u(28), console = busy() ? u(kBig + kNear) : 0, action = bigButtonWidth(what.button), textW = w - 2 * pad - action - console - u(20);
            const bool moves = busy() && !playing();
            float titleH, textH;
            const Face &face = measure(F(fHero), what.title) <= textW ? F(fHero) : F(fTitle);
            {
                const Measuring measuring;
                titleH = paragraph(face, what.title, x, y, textW, kText);
                textH = std::max(lineHeight(F(fText)), paragraph(F(fText), what.text, x, y, textW, kMute));
            }
            const float whatH = std::max(u(kBig), titleH + u(4) + textH), height = 2 * pad + whatH + (moves ? u(32) : 0);
            if (!g_draw)
                return height;
            box({x, y, w, height}, u(kCardCorner), kSurface);
            const float top = y + pad + (whatH - titleH - u(4) - textH) / 2, buttonX = x + w - pad - action, buttonY = y + pad + (whatH - u(kBig)) / 2;
            paragraph(face, what.title, x + pad, top, textW, kText);
            paragraph(F(fText), what.text, x + pad, top + titleH + u(4), textW, busy() ? kSoft : kMute);
            if (busy() && iconButton(buttonX - console, buttonY, iConsole, tr("Show the console"), true, kBig))
                go(kConsole);
            if (bigButton(buttonX, buttonY, what.button, what.look, what.enabled, what.symbol))
                what.press();
            if (moves)
            {
                const int done = progress();
                const std::string percent = done >= 0 ? std::to_string(done) + " %" : std::string();
                const float line = y + height - pad - u(4), room = done >= 0 ? u(52) : 0;
                bar({x + pad, line - u(3), w - 2 * pad - room, u(6)}, done < 0 ? -1.0f : float(done) / 100);
                print(F(fText), percent, x + w - pad - measure(F(fText), percent), line, kText);
            }
            return height;
        }

        // What the last command said when it went wrong.
        float failure(const Json &failed, float x, float y, float w)
        {
            const float side = buttonWidth(tr("Show the console"));
            const std::string_view text = failed["text"].text.empty() ? tr("The console says what happened.") : std::string_view(failed["text"].text);
            return card(x, y, w, "", [&](float cx, float cy, float cw) {
                return row(cx, cy, cw, tr("{} failed", failed["title"].text), text, side, u(kControl), [](float bx, float by) {
                    if (button(bx, by, tr("Show the console")))
                        go(kConsole);
                });
            }, alpha(kRed, 0.55f));
        }

        // --- The installation -----------------------------------------------------------

        float steps(float x, float y, float w)
        {
            const char *const lasts[] = {"", "4.7 GB, a few minutes", "A few minutes", g.state["windows"].yes() ? "2 to 15 minutes" : "10 to 60 minutes"};
            const std::vector<Json::Field> &list = g.state["steps"].fields;
            const float mark = u(26), textX = x + mark + u(16), textW = w - mark - u(16), gap = u(20);
            const int at = step();
            float h = 0;
            for (size_t i = 0; i < list.size(); ++i)
            {
                const bool current = int(i) == at, done = list[i].second.yes() && !current;
                const float from = y + h, middle = std::round(from + mark / 2), centre = std::round(x + mark / 2);
                const std::string_view name = i == 0 && !done && !current ? tr("Game disc") : std::string_view(list[i].first); // "ISO found" over an empty box
                print(F(current ? fBold : fText), name, textX, middle, current || done ? kText : kMute);
                const std::string percent = current && progress() >= 0 ? std::to_string(progress()) + " %" : std::string();
                const std::string_view note = current ? std::string_view(percent) : done || i >= std::size(lasts) || !*lasts[i] ? std::string_view() : tr(lasts[i]);
                print(F(fSmall), note, x + w - measure(F(fSmall), note), middle, current ? kText : kMute);
                h += mark;
                if (i == 0 && !busy())
                    h += u(8) + discBox(textX, y + h + u(8), textW);
                if (i + 1 < list.size())
                {
                    if (g_draw)
                        DrawRectangleRec(snap({centre - hairline() / 2, from + mark + u(5), hairline(), h + gap - (from - y) - mark - u(10)}), kTrack);
                    h += gap;
                }
                if (done)
                {
                    disc({centre, middle}, mark / 2, kTrack);
                    icon(iCheck, {centre, middle}, kText, 18);
                    continue;
                }
                const std::string number = std::to_string(i + 1);
                if (current)
                    disc({centre, middle}, mark / 2, kRed);
                else
                    ring({centre, middle}, mark / 2, u(1.5f), kTrack);
                print(F(fSmall), number, centre - measure(F(fSmall), number) / 2, middle, current ? WHITE : kMute);
            }
            return h;
        }

        bool componentMissing()
        {
            const std::vector<Json> &parts = g.state["components"].items;
            return std::any_of(parts.begin(), parts.end(), [](const Json &part) { return !part["ready"].yes(); });
        }

        // What builds the game. Installing the game downloads what is missing too.
        float components(float x, float y, float w)
        {
            const Json &offer = g.state["compiler"]; // without a C++ compiler: what the download is, and its licence
            const bool offered = !offer["text"].text.empty(), licence = !offer["licence"].text.empty();
            const float mark = u(26);
            float h = 0;
            for (const Json &part : g.state["components"].items)
            {
                if (h > 0)
                {
                    rule(x, y + h + u(16), w);
                    h += u(33);
                }
                h += row(x, y + h, w, part["name"].text, part["text"].text, mark, mark, [&](float cx, float cy) {
                    const Vector2 centre{cx + mark / 2, cy + mark / 2};
                    if (!part["ready"].yes())
                        return ring(centre, mark / 2, u(1.5f), kTrack);
                    disc(centre, mark / 2, kTrack);
                    icon(iCheck, centre, kText, 18);
                });
            }
            if (!componentMissing())
                return h;
            h += u(20);
            if (offered)
                h += paragraph(F(fText), offer["text"].text, x, y + h, w, kText) + u(12);
            const std::string_view get = offered ? tr("Accept the licence and install them") : tr("Install them");
            if (button(x, y + h, get, kPlain, !busy() && (!offered || licence)))
                act("components");
            if (licence && button(x + buttonWidth(get) + u(kNear), y + h, tr("Licence terms"), kQuiet))
                api("licence");
            h += u(kControl);
            return offered ? h + u(12) + hint(offer["hint"].text, x, y + h + u(12), w) : h;
        }

        // --- Once it is installed ---------------------------------------------------------

        float newProfile(float x, float y, float w)
        {
            const bool entered = textBox(g_newName, {x, y, u(280), u(kControl)}, tr("Name of the new profile"), 40) && g_focus == &g_newName;
            float h = u(kControl + kNear);
            pathBox(g_newSaves, x, y + h, w, tr("Optional: a folder of saves to copy into it"), "browse-saves");
            h += u(kControl + kNear);
            h += rich(runs(tr("To bring saves from elsewhere, give their folder: a save folder (it holds icon.sys), the folder above it, or a profile's "
                              "folder (another installation's `save\\Default`, or its `work\\local`). They are copied; the originals stay where they are.")),
                      fSmall, x, y + h, w, kMute, kMute) + u(12);
            h += row(x, y + h, w, tr("Everything unlocked"), tr("All the cars, tracks and events, with their gold medals. It starts from a copy of the saves above, or of the "
                                                                "selected profile's when there are none; the originals do not change."),
                     u(kToggleW), u(kToggleH), [](float cx, float cy) { g_newUnlocked ^= toggle("new-unlocked", cx, cy, g_newUnlocked); }) + u(12);
            if (button(x, y + h, tr("Create the profile"), kPrimary, given(g_newName)) || entered)
            {
                const bool copied = given(g_newSaves), unlocked = g_newUnlocked;
                act("new-profile", body({{"name", g_newName.text}, {"saves", g_newSaves.text}, {"unlocked", unlocked ? "true" : "false"}}), [copied, unlocked](const Json &) {
                    if (unlocked)
                        toast(std::string(tr("Everything is unlocked in the new profile.")));
                    else if (copied)
                        toast(std::string(tr("The saves were copied into the new profile.")));
                    g_newName = g_newSaves = Field{};
                    g_newUnlocked = false;
                    g_open = kFolded;
                    g_focus = nullptr;
                });
            }
            return h + u(kControl);
        }

        float profileRow(float x, float y, float w)
        {
            const std::string &saves = g.state["saves"].text;
            const float list = u(190), side = u(kControl + kNear);
            return row(x, y, w, tr("Save profile"), saves.empty() ? std::string(tr("Each profile has its own memory card and save states.")) : tr("Each profile has its own memory card and save states, in {}.", saves),
                       list + 2 * side, u(kControl), [&](float cx, float cy) {
                std::vector<std::string> names;
                for (const Json &name : g.state["profiles"].items)
                    names.push_back(name.text);
                if (const int chosen = dropdown("profile", {cx, cy, list, u(kControl)}, names, g.profile); chosen >= 0)
                {
                    g.profile = names[size_t(chosen)];
                    act("select", body({{"profile", g.profile}}));
                }
                if (iconButton(cx + list + u(kNear), cy, iPlus, tr("New")))
                {
                    unfold(kNewProfile);
                    g_focus = g_open == kNewProfile ? &g_newName : g_focus;
                }
                if (iconButton(cx + list + u(kNear) + side, cy, iFolder, tr("Open its folder")))
                    api("open-profile", body({{"profile", g.profile}}));
            });
        }

        float discRow(float x, float y, float w)
        {
            const std::string_view change = tr("Change");
            return row(x, y, w, tr("Game disc"), g.state["iso"].text, buttonWidth(change), u(kControl), [&](float cx, float cy) {
                if (button(cx, cy, change, kPlain, !busy()))
                    unfold(kDisc);
            });
        }

        float newDisc(float x, float y, float w)
        {
            const float h = discBox(x, y, w) + u(12);
            if (button(x, y + h, tr("Use this disc"), kPrimary, !busy() && given(g.iso) && g.iso.text != g.state["iso"].text))
                install(g.iso.text);
            return h + u(kControl);
        }

        float installationRow(float x, float y, float w)
        {
            const bool offered = !g.state["purge"].text.empty(); // there are build files to delete, and a game to keep
            const std::string_view rebuild = tr("Build again"), purge = tr("Free up disk space");
            const float first = offered ? buttonWidth(purge) + u(kNear) : 0;
            return row(x, y, w, tr("Installation"), tr("Work folder: {}", g.state["work"].text), first + buttonWidth(rebuild), u(kControl), [&](float cx, float cy) {
                if (offered && button(cx, cy, purge, kPlain, !busy()))
                    unfold(kPurge);
                if (button(cx + first, cy, rebuild, kPlain, !busy()))
                    install(g.state["iso"].text);
            });
        }

        float purge(float x, float y, float w)
        {
            const float h = hint(g.state["purge"].text, x, y, w) + u(12);
            const std::string_view go = tr("Delete the build files");
            if (button(x, y + h, go, kPrimary, !busy()))
                act("purge", "{}", [](const Json &) { g_open = kFolded; });
            if (button(x + buttonWidth(go) + u(kNear), y + h, tr("Cancel"), kQuiet))
                g_open = kFolded;
            return h + u(kControl);
        }

        float installed(float x, float y, float w)
        {
            const struct { float (*line)(float, float, float); Part part; float (*unfolded)(float, float, float); } parts[] = {
                {profileRow, kNewProfile, newProfile}, {discRow, kDisc, newDisc}, {installationRow, kPurge, purge}};
            float h = 0;
            for (const auto &part : parts)
            {
                if (h > 0)
                {
                    rule(x, y + h + u(16), w);
                    h += u(33);
                }
                h += part.line(x, y + h, w);
                if (g_open == part.part)
                    h += u(14) + part.unfolded(x, y + h + u(14), w);
            }
            return h;
        }
    }

    float playPage(float x, float y, float w)
    {
        const float top = y;
        const Json &s = g.state;
        if (g_open == kPurge && s["purge"].text.empty())
            g_open = kFolded;
        if (const std::string &missing = s["missing"].text; !missing.empty())
            y += card(x, y, w, tr("Before the first installation"), [&](float cx, float cy, float cw) { return paragraph(F(fText), missing, cx, cy, cw, kSoft); }, alpha(kRed, 0.55f)) + u(kGap);
        y += hero(x, y, w) + u(kGap);
        if (const Json &failed = s["failure"]; !failed["title"].text.empty())
            y += failure(failed, x, y, w) + u(kGap);
        if (!s["components"].items.empty() && (!s["ready"].yes() || componentMissing()))
            y += card(x, y, w, tr("System components"), components) + u(kGap);
        if (!s["ready"].yes() || step() >= 0)
            y += card(x, y, w, "", steps) + u(kGap);
        else
            y += card(x, y, w, "", installed) + u(kGap);
        return y - u(kGap) - top;
    }
}
