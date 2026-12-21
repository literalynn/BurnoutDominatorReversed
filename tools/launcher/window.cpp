#include "window.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <system_error>

namespace launcher
{
    Window g;

    namespace
    {
        constexpr size_t kConsoleLines = 20000; // kept; the oldest 4,000 go when there are more

        std::string g_toast;
        double g_toastUntil = 0;
        struct
        {
            float scroll = 0, content = 0;
        } g_view[kPages];
    }

    // --- The state ------------------------------------------------------------------

    void toast(const std::string &text)
    {
        g_toast = text;
        g_toastUntil = GetTime() + 5;
    }

    bool busy() { return !g.state["running"].text.empty(); }
    int progress()
    {
        const Json &percent = g.state["progress"];
        return busy() && percent.kind == Json::Number ? int(std::clamp(percent.integer(), -1ll, 100ll)) : -1;
    }
    bool narrow() { return float(GetScreenWidth()) <= u(940); }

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
            g.note.clear();
        }
    }

    void api(const std::string &command, const std::string &body, Link::Answer then)
    {
        g.link->send(command, body, [then = std::move(then)](const Json &answer) {
            if (!answer["error"].text.empty())
                toast(std::string(tr(answer["error"].text))); // launcher.py's are translated already, this program's not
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

    float hint(std::string_view text, float x, float y, float w) { return paragraph(F(fSmall), text, x, y, w, u(18.75f), kMute); }

    namespace
    {
        constexpr float kMargin = 28, kTabs = 64, kTabHeight = 41, kFooter = 33;

        void drawHeader(float W)
        {
            const float middle = u(34);
            if (g.icon.id)
                DrawTexturePro(g.icon, {0, 0, float(g.icon.width), float(g.icon.height)}, snap({u(kMargin), u(18), u(32), u(32)}), {0, 0}, 0, WHITE);
            const float nameX = print(F(fName), "Burnout Dominator", u(72), middle, kText);
            print(F(fNameLight), "Reversed", nameX + advanceOf(F(fNameLight), ' '), middle, kMute);
            if (g.state["version"].text.empty())
                return;
            const std::string version = "v" + g.state["version"].text;
            const float w = std::round(measure(F(fTiny), version) + u(22)), x = W - u(kMargin) - w;
            box({x, u(22), w, u(24)}, u(12), kLine, kNone);
            print(F(fTiny), version, x + u(11), middle, kMute);
        }

        void drawTabs()
        {
            static const char *const names[kPages] = {"Play", "Console", "Settings", "Updates"};
            float x = u(kMargin);
            for (int i = 0; i < kPages; ++i)
            {
                const std::string_view name = tr(names[i]);
                const bool dot = i == kUpdates && g.state["updates"]["behind"].yes();
                const Rectangle r = snap({x, u(kTabs), std::round(measure(F(fText), name) + u(28) + (dot ? u(13) : 0)), u(kTabHeight)});
                const float middle = r.y + u(18.5f);
                print(F(fText), name, r.x + u(14), middle, g.page == i || hot(r) ? kText : kMute);
                if (dot)
                    DrawCircleV({r.x + r.width - u(17), middle}, u(3), kRed);
                if (g.page == i)
                    box({r.x + u(14), r.y + r.height - u(2), r.width - u(28), u(2)}, u(1), kNone, kRed);
                if (hit(r))
                {
                    g.nextPage = Page(i);
                    if (i == kConsole)
                        g.console.atEnd = true;
                }
                x += r.width + u(4);
            }
        }

        // The line under the tabs moves while something runs. Returns where it ends.
        float drawProgress(float W)
        {
            const Rectangle line = snap({0, u(kTabs + kTabHeight), W, u(2)});
            DrawRectangleRec(line, kLine);
            if (const int done = progress(); done >= 0)
                DrawRectangleRec(snap({0, line.y, W * float(done) / 100, line.height}), kRed);
            else if (busy())
            {
                float t = float(std::fmod(GetTime(), 1.4) / 1.4);
                t = t < 0.5f ? 2 * t * t : 1 - 2 * (1 - t) * (1 - t);
                DrawRectangleRec(overlap(snap({(-0.3f + t * 1.32f) * W, line.y, 0.3f * W, line.height}), line), kRed);
                if (IsWindowFocused() && !IsWindowMinimized())
                    g.link->wakeAt(Clock::now() + std::chrono::milliseconds(33));
            }
            return line.y + line.height;
        }

        void drawPage(Rectangle view)
        {
            const float w = std::min(view.width - 2 * u(kMargin), u(1180)), x = std::round((view.width - w) / 2);
            if (!g.have)
            {
                const std::string text = g.stopped >= 0 ? tr("The launcher stopped (exit code {}). Close this window and start it again.", std::to_string(g.stopped))
                                                        : std::string(tr("Starting the launcher..."));
                paragraph(F(fText), text, x, view.y + view.height / 2 - u(10.5f), w, u(21), kMute, true);
                return;
            }
            const float above = u(22), below = u(26);
            if (g.page == kConsole)
                return consolePage(x, view.y + above, w, view.y + view.height - below);
            auto &[scroll, content] = g_view[g.page];
            if (in.free && in.wheel != 0 && CheckCollisionPointRec(in.mouse, view))
                scroll -= in.wheel * u(60);
            scroll = std::clamp(scroll, 0.0f, std::max(0.0f, content - view.height));
            const float top = view.y + above - std::round(scroll);
            pushClip(view);
            const float height = g.page == kPlay ? playPage(x, top, w, view) : g.page == kSettings ? settingsPage(x, top, w) : updatesPage(x, top, w);
            popClip();
            content = above + height + below;
            scrollbar("page", view, content, scroll);
        }

        void drawFooter(float W, float H)
        {
            const float footer = std::round(u(kFooter)), middle = H - footer / 2;
            DrawRectangleRec(snap({0, H - footer, W, hairline()}), kLine);
            if (g.have)
            {
                pushClip({0, H - footer, W * 0.65f, footer});
                print(F(fTiny), tr("Work folder: {}", g.state["work"].text), u(kMargin), middle, kMute);
                popClip();
            }
            const bool lost = g.have && !g.connected;
            const std::string status = lost && g.stopped >= 0 ? tr("The launcher stopped (exit code {}): close this window and start it again.", std::to_string(g.stopped))
                                       : lost                 ? std::string(tr("Reconnecting to the launcher..."))
                                       : busy()               ? tr("{} running", g.state["running"].text)
                                                              : std::string();
            print(F(fTiny), status, W - u(kMargin) - measure(F(fTiny), status), middle, lost ? kRed : kMute);
        }

        void drawToast(float W, float H)
        {
            const double left = g_toastUntil - GetTime();
            if (g_toast.empty() || left <= 0)
                return;
            const std::vector<std::string_view> lines = wrap(F(fText), g_toast, W * 0.8f - u(35));
            float w = 0;
            for (const std::string_view line : lines)
                w = std::max(w, measure(F(fText), line));
            const float h = u(22) + u(21) * float(lines.size());
            const Rectangle r = snap({(W - w - u(35)) / 2, H - u(44) - h, w + u(35), h});
            box(r, u(10), kLine, kRaised);
            DrawRectangleRec(snap({r.x, r.y + u(5), u(3), r.height - u(10)}), kRed);
            paragraph(F(fText), g_toast, r.x + u(19), r.y + u(11), w + 1, u(21), kText);
            g.link->wakeAt(Clock::now() + std::chrono::milliseconds(int(left * 1000) + 10));
        }
    }

    void frame()
    {
        const float W = float(GetScreenWidth()), H = float(GetScreenHeight());
        beginInput();
        takeBinding();
        BeginDrawing();
        ClearBackground(kBg);
        drawHeader(W);
        drawTabs();
        const float top = drawProgress(W);
        drawPage({0, top, W, H - std::round(u(kFooter)) - top});
        drawFooter(W, H);
        drawToast(W, H);
        endInput();
        g.page = g.nextPage; // after the frame: a field on the page it leaves commits its edit first
        EndDrawing();
    }
}
