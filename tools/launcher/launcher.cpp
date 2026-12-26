// The launcher's window, for Windows, Linux and macOS. tools/launcher.py does the work: this program starts it (or
// finds the one already running for this folder), sends it the player's clicks and draws what it answers.
// BurnoutDominator.exe holds it on Windows; BurnoutDominator.py builds it on Linux and macOS. tools/launcher.html is
// the same thing as a page, for a Git checkout.
//
//   json      what goes over the connection          draw      text, boxes and icons
//   link      the connection to launcher.py          widgets   the mouse, the keyboard and the controls
//   system    what differs between systems           window    the state, the commands, what is around the pages
//   theme     colours, sizes and durations           page_*    one file a page
//   motion    what moves from one frame to the next
//
//   bdr_launcher --python <python> --script <tools/launcher.py>
//   bdr_launcher --check       its own tests: exit code 0 when they pass
//
// Exit codes: 0 closed, 1 the launcher could not start, 2 no window could open, 3 an update changed this program:
// start it again (BurnoutDominator.py builds it first).
#include "motion.h"
#include "system.h"
#include "window.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

extern "C" GLFWwindow *glfwGetCurrentContext(void); // GLFW, inside raylib

namespace launcher
{
    namespace
    {
        namespace fs = std::filesystem;

        bool selfCheck()
        {
            const Json j = parseJson(R"({"a": [1, "x\u00e9\ud83d\ude00", true], "b": {"c": null}, "n": 1730000000123456789, "s": "\"q\"\n"})");
            Console console;
            console.append("one\r\ntw");
            console.append("o\n\nthree");
            return j["a"][1].text == "x\xC3\xA9\xF0\x9F\x98\x80" && j["a"][2].yes() && j["b"]["c"].kind == Json::Null &&
                   j["n"].integer() == 1730000000123456789LL && j["s"].text == "\"q\"\n" && parseJson("[1").items.size() == 1 &&
                   parseJson("{\"a\": ").fields.size() == 1 && quote("a\"\\\n") == "\"a\\\"\\\\\\u000a\"" &&
                   body({{"a", "1"}, {"b", "\""}}) == R"({"a": "1", "b": "\""})" &&
                   keyLabel("LEFT_SHIFT") == "Left Shift" && keyLabel("KP_1") == "Keypad 1" && keyLabel("MOUSE_WHEEL_UP") == "Wheel Up" &&
                   keyLabel("F1") == "F1" && runs("a **b** `c d`").size() == 4 && words("A  NONE B") == std::vector<std::string>{"A", "B"} &&
                   console.lines == std::vector<std::string>{"one", "two", "", "three"};
        }

        std::string hashName(const std::string &text)
        {
            unsigned long long hash = 14695981039346656037ull; // FNV-1a
            for (const unsigned char c : text)
                hash = (hash ^ c) * 1099511628211ull;
            char out[17];
            std::snprintf(out, sizeof(out), "%016llx", hash);
            return out;
        }

        // Brings the window already open for this folder to the front; it may still be starting.
        void showOther(Link &link, const fs::path &session)
        {
            sys::allowForeground();
            for (int tries = 0; tries < 20; ++tries)
            {
                if (link.readSession(session) && link.post("front", "{}", 5000)["error"].text.empty())
                    return;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
        }

        // tools/launcher.py for this folder: the one still running (the game outlives the window), or a new one.
        bool startBackend(Link &link, const fs::path &session, const std::string &python, const std::string &script)
        {
            // One that has ended refuses the connection at once. One that is slow to answer, on a busy PC after an update,
            // is starting the installation: a second one would not.
            if (link.readSession(session) && link.post("state", "{}", 60000)["error"].text.empty())
                return true;
            link.useNewAddress();
            const std::u8string file = session.u8string();
            g.backend = sys::spawn({python, script, "--port", std::to_string(link.port()), "--token", link.token(), "--session", std::string(file.begin(), file.end())});
            return g.backend != 0;
        }

        // False once the launcher this window started could not start: it said why itself.
        bool backendAlive()
        {
            if (!g.backend || g.connected || g.stopped >= 0)
                return true;
            g.stopped = sys::exitCode(g.backend);
            if (g.stopped == 0) // it handed over to a new launcher after an update
                g.backend = 0, g.stopped = -1;
            return g.stopped != 2;
        }

        float screenScale()
        {
#ifdef __APPLE__
            return 1; // sizes are in points there
#else
            return std::max(1.0f, GetWindowScaleDPI().x);
#endif
        }

        // 1280 x 720 CSS pixels, centred on the screen and inside it.
        void placeWindow()
        {
            const int monitor = GetCurrentMonitor(), screenW = GetMonitorWidth(monitor), screenH = GetMonitorHeight(monitor);
            const int width = std::min(int(u(1280)), screenW * 9 / 10), height = std::min(int(u(720)), screenH * 9 / 10);
            const Vector2 corner = GetMonitorPosition(monitor);
            SetWindowSize(width, height);
            SetWindowPosition(int(corner.x) + (screenW - width) / 2, int(corner.y) + (screenH - height) / 2);
            SetWindowMinSize(int(u(720)), int(u(480)));
        }

        void loadIcons(const fs::path &tools)
        {
            const auto load = [&](const char *name) {
                std::ifstream png(tools / name, std::ios::binary);
                const std::vector<unsigned char> data((std::istreambuf_iterator<char>(png)), std::istreambuf_iterator<char>());
                return LoadImageFromMemory(".png", data.data(), int(data.size()));
            };
#ifndef _WIN32
            // The window's icon is the grey B, the page shows the red one. Windows takes BurnoutDominator.exe's own icon.
            Image grey = load("launcher_icon.png");
            if (grey.data)
                SetWindowIcon(grey);
            UnloadImage(grey);
#endif
            Image red = load("launcher.png");
            if (!red.data)
                return;
            g.icon = LoadTextureFromImage(red);
            GenTextureMipmaps(&g.icon);
            SetTextureFilter(g.icon, TEXTURE_FILTER_TRILINEAR);
            UnloadImage(red);
        }

        int run(const std::string &python, const std::string &script)
        {
            // One window per folder. The launcher it talks to writes its address in `session`, and removes it when it ends.
            const std::string name = "bdr-launcher-window-" + hashName(script);
            std::error_code error;
            const fs::path session = fs::temp_directory_path(error) / (name + ".json");
            Link &link = *(g.link = new Link); // never freed: its threads run until the process ends
            if (!sys::claim(name))
            {
                showOther(link, session);
                return 0;
            }
            SetTraceLogLevel(LOG_WARNING);
            SetConfigFlags(FLAG_WINDOW_RESIZABLE | FLAG_WINDOW_HIDDEN | FLAG_MSAA_4X_HINT);
            InitWindow(1280, 720, "Burnout Dominator Reversed");
            if (!IsWindowReady()) // no OpenGL 3.3: the caller opens the page instead
            {
                sys::release();
                return 2;
            }
            if (!startBackend(link, session, python, script))
            {
                CloseWindow();
                sys::release();
                return 1;
            }
            g.program = sys::programPath();
            if (!g.program.empty())
                g.programTime = fs::last_write_time(pathOf(g.program), error);
            SetExitKey(KEY_NULL); // Escape is a key to bind, not a way out
            g_scale = screenScale();
            g_still = !sys::animations();
            placeWindow();
            sys::darkTitleBar(GetWindowHandle());
            loadIcons(pathOf(script).parent_path());
            loadFaces();
            watchInput(glfwGetCurrentContext());
            link.start(events());

            frame(); // drawn before it shows
            ClearWindowState(FLAG_WINDOW_HIDDEN);
            EnableEventWaiting();
            while (!WindowShouldClose() && !g.restart)
            {
                link.runDelivered();
                if (!backendAlive())
                    break;
                if (const float scale = screenScale(); scale != g_scale) // moved to a screen with another scale
                {
                    g_scale = scale;
                    loadFaces();
                }
                frame();
            }
            link.close();
            CloseWindow();
            sys::release(); // before an update's new program starts and claims this folder
            return g.restart ? 3 : 0;
        }
    }
}

int launcherMain(int argc, char **argv)
{
    if (argc == 2 && std::strcmp(argv[1], "--check") == 0)
        return launcher::selfCheck() ? 0 : 1;
    std::string python, script;
    for (int i = 1; i + 1 < argc; ++i)
    {
        if (std::strcmp(argv[i], "--python") == 0)
            python = argv[++i];
        else if (std::strcmp(argv[i], "--script") == 0)
            script = argv[++i];
    }
    if (python.empty() || script.empty())
    {
        std::fprintf(stderr, "Usage: %s --python <python> --script <tools/launcher.py>\n", argc > 0 ? argv[0] : "bdr_launcher");
        return 1;
    }
    return launcher::run(python, script);
}

#ifndef _WIN32
int main(int argc, char **argv)
{
    return launcherMain(argc, argv);
}
#endif
