#include "window.h"

#include "motion.h"

#include <algorithm>
#include <cmath>
#include <system_error>

namespace launcher
{
    Window g;

    namespace
    {
        constexpr size_t kConsoleLines = 20000; // kept; the oldest 4,000 go when there are more

        struct
        {
            std::string text;
            Icon symbol = iCheck;
            double until = 0;
        } g_toast;
        struct
        {
            float scroll = 0, content = 0;
        } g_view[kPages];
    }

    // --- The state ------------------------------------------------------------------

    void toast(const std::string &text, Icon symbol)
    {
        g_toast = {text, symbol, GetTime() + 5};
        jump("toast", 0);
    }

    void go(Page page)
    {
        if (page == g.page)
            return;
        g.nextPage = page;
        jump("page", 0);
        if (page == kConsole)
            g.console.atEnd = true;
    }

    bool busy() { return !g.state["running"].text.empty(); }
    bool playing() { return g.state["playing"].yes(); }
    int step() { return g.state["step"].kind == Json::Number ? int(g.state["step"].integer()) : -1; }
    int progress()
    {
        const Json &percent = g.state["progress"];
        return busy() && percent.kind == Json::Number ? int(std::clamp(percent.integer(), -1ll, 100ll)) : -1;
    }

    std::string_view tr(std::string_view english)
    {
        const Json &line = g.state["text"][english];
        return line.kind == Json::String ? std::string_view(line.text) : english;
    }
    std::string tr(std::string_view english, const std::string &word)
    {
        std::string out(tr(english));
        if (const size_t at = out.find("{}"); at != std::string::npos)
            out.replace(at, 2, word);
        return out;
    }

    const std::string *Settings::find(std::string_view key) const
    {
        for (const auto &item : values)
            if (item.first == key)
                return &item.second;
        return nullptr;
    }
    std::string Settings::get(std::string_view key) const
    {
        const std::string *value = find(key);
        return value ? *value : std::string();
    }
    void Settings::read(const Json &items, long long newStamp)
    {
        stamp = newStamp;
        values.clear();
        fromGame = false;
        for (const Json &item : items.items)
            if (item["key"].kind == Json::String)
            {
                values.emplace_back(item["key"].text, item["value"].text);
                fromGame = fromGame || !item["launcher"].yes();
            }
    }

    void Console::append(std::string_view text)
    {
        for (const char c : text)
        {
            if (c == '\r')
                continue;
            if (!open)
                lines.emplace_back();
            open = c != '\n';
            if (open)
                lines.back().append(c == '\t' ? 4 : 1, c == '\t' ? ' ' : c);
        }
        if (lines.size() > kConsoleLines)
            lines.erase(lines.begin(), lines.begin() + kConsoleLines / 5);
    }

    namespace
    {
        bool programChanged()
        {
            std::error_code error;
            return g.program.empty() || std::filesystem::last_write_time(pathOf(g.program), error) != g.programTime;
        }

        void applyState(const Json &s)
        {
            if (g.have && s["build"].text != g.state["build"].text && programChanged())
                g.restart = true; // the backend restarted after an update that also changed this program
            if (g.have && s["front"].integer() > g.state["front"].integer())
            {
                if (IsWindowMinimized())
                    RestoreWindow();
                SetWindowFocused(); // the launcher was started again
            }
            if (const std::string &before = g.state["running"].text; !before.empty() && s["running"].text.empty())
            {
                if (!s["failure"]["title"].text.empty())
                    toast(tr("{} failed", before), iAlert);
                else if (!playing())
                    toast(tr("{} finished", before));
            }
            g.have = true;
            g.state = s;
            if (!g.iso.edited && g_focus != &g.iso)
                g.iso.set(s["iso"].text);
            if (!dropdownOpen("profile"))
                g.profile = s["profile"].text;
            // Read again only when the file is newer than what the window shows: an answer that was already on its
            // way when the window saved a setting must not put the old value back.
            if (s["settings_stamp"].integer() > g.settings.stamp)
                g.settings.read(s["settings"], s["settings_stamp"].integer());
            g.checking = false;
        }
    }

    void api(const std::string &command, const std::string &body, Link::Answer then)
    {
        g.link->send(command, body, [then = std::move(then)](const Json &answer) {
            if (!answer["error"].text.empty())
                toast(std::string(tr(answer["error"].text)), iAlert); // launcher.py's are translated already, this program's not
            else if (then)
                then(answer);
        });
    }

    void act(const std::string &command, const std::string &body, Link::Answer then)
    {
        api(command, body, [then = std::move(then)](const Json &answer) {
            if (answer["steps"].kind == Json::Object)
                applyState(answer);
            if (then)
                then(answer);
        });
    }

    void saveSetting(const std::string &key, const std::string &value)
    {
        const std::string old = g.settings.get(key);
        for (auto &item : g.settings.values) // the gamepad's buttons change places, as swap_buttons does in the file
            if (key.rfind("pad_", 0) == 0 && item.first.rfind("pad_", 0) == 0 && item.second == value)
                item.second = old;
        for (auto &item : g.settings.values)
            if (item.first == key)
                item.second = value;
        api("settings", "{\"values\": " + body({{key, value}}) + "}", [](const Json &answer) { g.settings.stamp = answer["settings_stamp"].integer(); });
    }

    Link::Events events()
    {
        const auto opened = [] {
            g.connected = true;
            g.console.clear(); // a new connection sends the console again
            act("state");
        };
        const auto lost = [] { g.connected = false; };
        const auto message = [](const Json &m) {
            for (const Json &line : m["lines"].items)
                g.console.append(line.text);
            if (m["state"].yes())
                act("state");
        };
        return {opened, lost, message};
    }

    // --- The frame ---------------------------------------------------------------------

    float hint(std::string_view text, float x, float y, float w) { return paragraph(F(fSmall), text, x, y, w, kMute); }

    float heading(std::string_view title, std::string_view text, float x, float y, float w)
    {
        const float h = paragraph(F(fTitle), title, x, y, w, kText);
        return h + (text.empty() ? 0 : u(4) + paragraph(F(fText), text, x, y + h + u(4), w, kMute));
    }

    namespace
    {
        constexpr float kCompact = 68, kCompactBelow = 860; // the navigation's icons alone, in a narrow window
        constexpr float kItem = 42, kInset = 12;            // its items, and what is around them

        // What runs, over the version: a click shows its console.
        void drawStatus(Rectangle area, bool compact)
        {
            const bool plays = playing(); // it has no end to go to: no bar
            const float height = u(plays && !compact ? 40.0f : 56.0f);
            const Rectangle r = snap({area.x + u(kInset), area.y + area.height - u(44) - height, area.width - u(2 * kInset), height});
            box(r, u(kCorner), mix(kSurface, kRaised, glow("status", hot(r))));
            const std::string &title = g.state["running"].text;
            const int done = progress();
            if (compact)
                icon(iConsole, {r.x + r.width / 2, r.y + u(22)}, kText);
            else
            {
                const std::string percent = done >= 0 ? std::to_string(done) + " %" : std::string();
                const float right = r.x + r.width - u(12) - measure(F(fSmall), percent), middle = r.y + u(plays ? 20.0f : 22.0f);
                printCut(F(fSmall), title, r.x + u(12), middle, right - r.x - u(18), kText);
                print(F(fSmall), percent, right, middle, kMute);
            }
            if (plays)
                disc({r.x + r.width - u(16), r.y + (compact ? u(42) : height / 2)}, u(3.5f), kRed);
            else
                bar({r.x + u(12), r.y + u(40), r.width - u(24), u(4)}, done < 0 ? -1.0f : float(done) / 100);
            tip(r, tr("Show the console"));
            if (hit(r))
                go(kConsole);
        }

        void drawNavigation(Rectangle area, bool compact)
        {
            static const struct { const char *name; Icon symbol; } items[kPages] = {{"Play", iPlay}, {"Settings", iSettings}, {"Mods", iMods}, {"Updates", iUpdates}, {"Console", iConsole}};
            DrawRectangleRec(area, kSide);
            DrawRectangleRec(snap({area.x + area.width - hairline(), area.y, hairline(), area.height}), kLine);
            const float logo = u(32), logoX = compact ? area.x + (area.width - logo) / 2 : area.x + u(20);
            if (g.icon.id)
                DrawTexturePro(g.icon, {0, 0, float(g.icon.width), float(g.icon.height)}, snap({logoX, u(24), logo, logo}), {0, 0}, 0, WHITE);
            if (!compact)
            {
                print(F(fBold), "Burnout Dominator", logoX + logo + u(12), u(32), kText);
                print(F(fSmall), "Reversed", logoX + logo + u(12), u(49), kMute);
            }

            const float first = u(84), pitch = u(kItem + 4);
            const float mark = ease("navigation", float(g.nextPage), kSmooth);
            box({area.x + u(kInset), first + mark * pitch, area.width - u(2 * kInset), u(kItem)}, u(kCorner), kRaised);
            box({area.x + u(kInset), first + mark * pitch + u(kItem / 2 - 8), u(3), u(16)}, u(1.5f), kRed);
            for (int i = 0; i < kPages; ++i)
            {
                const Rectangle r = snap({area.x + u(kInset), first + float(i) * pitch, area.width - u(2 * kInset), u(kItem)});
                const std::string_view name = tr(items[i].name);
                const Color ink = mix(kMute, kText, std::max(glow(name, hot(r)), g.nextPage == i ? 1.0f : 0.0f));
                const float middle = r.y + r.height / 2;
                const Vector2 mid{std::round(compact ? r.x + r.width / 2 : r.x + u(26)), std::round(middle)};
                icon(items[i].symbol, mid, ink);
                if (compact)
                    tip(r, name);
                else
                    print(F(fText), name, r.x + u(46), middle, ink);
                if (i == kUpdates && g.state["updates"]["behind"].yes())
                    disc(compact ? Vector2{mid.x + u(11), mid.y - u(9)} : Vector2{r.x + r.width - u(18), middle}, u(3.5f), kRed);
                if (hit(r))
                    go(Page(i));
            }
            if (busy())
                drawStatus(area, compact);
            if (const std::string &version = g.state["version"].text; !version.empty())
            {
                const std::string shown = compact ? version : tr("Version {}", version);
                print(F(fSmall), shown, compact ? area.x + (area.width - measure(F(fSmall), shown)) / 2 : area.x + u(24), area.y + area.height - u(24), kFaint);
            }
        }

        void drawPage(Rectangle view)
        {
            const float w = std::min(view.width - 2 * u(kMargin), u(kPage)), x = view.x + std::round((view.width - w) / 2);
            if (!g.have)
            {
                const std::string text = g.stopped >= 0 ? tr("The launcher stopped (exit code {}). Close this window and start it again.", std::to_string(g.stopped))
                                                        : std::string(tr("Starting the launcher..."));
                paragraph(F(fText), text, x, view.y + view.height / 2 - u(10), w, kMute, true);
                return;
            }
            g_fade = ease("page", 1, 0.06f);
            const float around = u(kMargin), late = std::round((1 - g_fade) * u(10)); // it comes in from a little lower
            if (g.page == kConsole)
                consolePage(x, view.y + around + late, w, view.y + view.height - around + late);
            else
            {
                auto &[scroll, content] = g_view[g.page];
                if (in.free && in.wheel != 0 && CheckCollisionPointRec(in.mouse, view))
                    scroll -= in.wheel * u(80);
                scroll = std::clamp(scroll, 0.0f, std::max(0.0f, content - view.height));
                const std::string id = "scroll " + std::to_string(g.page);
                if (dragging(id))
                    jump(id, scroll);
                const float top = view.y + around + late - std::round(ease(id, scroll));
                pushClip(view);
                const float height = g.page == kPlay ? playPage(x, top, w) : g.page == kSettings ? settingsPage(x, top, w)
                                   : g.page == kMods ? modsPage(x, top, w) : updatesPage(x, top, w);
                popClip();
                content = around + height + around;
                scrollbar(id, view, content, scroll);
            }
            g_fade = 1;
        }

        // One message at the bottom of the page: that the launcher is lost for as long as it is, else the last one.
        void drawToast(Rectangle view)
        {
            const bool lost = g.have && !g.connected;
            const double left = g_toast.until - GetTime();
            if (!lost && (g_toast.text.empty() || left <= 0))
                return;
            const std::string text = !lost            ? g_toast.text
                                     : g.stopped >= 0 ? tr("The launcher stopped (exit code {}): close this window and start it again.", std::to_string(g.stopped))
                                                      : std::string(tr("Reconnecting to the launcher..."));
            const Icon symbol = lost ? iAlert : g_toast.symbol;
            const std::vector<std::string_view> lines = wrap(F(fText), text, std::min(view.width - u(120), u(560)));
            float w = 0;
            for (const std::string_view line : lines)
                w = std::max(w, measure(F(fText), line));
            const float h = u(26) + lineHeight(F(fText)) * float(lines.size());
            g_fade = lost ? 1.0f : ease("toast", left < 0.25 ? 0.0f : 1.0f, 0.06f);
            const Rectangle r = snap({view.x + (view.width - w - u(62)) / 2, view.y + view.height - u(24) - h + (1 - g_fade) * u(12), w + u(62), h});
            box(r, u(kCardCorner), kRaised);
            outline(r, u(kCardCorner), kTrack);
            const Vector2 mark{std::round(r.x + u(25)), std::round(r.y + r.height / 2)};
            disc(mark, u(10), symbol == iAlert ? kRed : kTrack);
            icon(symbol, mark, WHITE, 14);
            paragraph(F(fText), text, r.x + u(45), r.y + u(13), w + 1, kText);
            g_fade = 1;
            if (!lost)
                again(std::max(1, int((left > 0.25 ? left - 0.24 : left) * 1000)));
        }
    }

    void frame()
    {
        const float W = float(GetScreenWidth()), H = float(GetScreenHeight());
        const bool compact = W < u(kCompactBelow);
        const float side = std::round(u(compact ? kCompact : kSidebar));
        const Rectangle page{side, 0, W - side, H};
        beginMotion();
        beginInput();
        takeBinding();
        BeginDrawing();
        ClearBackground(kBack);
        drawPage(page);
        drawNavigation({0, 0, side, H}, compact);
        drawToast(page);
        endInput();
        g.page = g.nextPage; // after the frame: a field on the page it leaves commits its edit first
        if (const int due = endMotion(); due && !IsWindowMinimized())
            g.link->wakeAt(Clock::now() + std::chrono::milliseconds(due));
        EndDrawing();
    }
}
