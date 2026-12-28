#include "runtime/host_settings.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace ps2x
{
    HostSettings &hostSettings()
    {
        static HostSettings settings;
        return settings;
    }

    namespace
    {
        std::filesystem::path g_settingsFile;

        // raylib's key codes (GLFW's) with the names settings.ini uses.
        struct NamedInput
        {
            int code;
            const char *name;
        };
        constexpr NamedInput kNamedInputs[] = {
            {32, "SPACE"}, {39, "APOSTROPHE"}, {44, "COMMA"}, {45, "MINUS"}, {46, "PERIOD"}, {47, "SLASH"},
            {59, "SEMICOLON"}, {61, "EQUAL"}, {91, "LEFT_BRACKET"}, {92, "BACKSLASH"}, {93, "RIGHT_BRACKET"},
            {96, "GRAVE"}, {256, "ESCAPE"}, {257, "ENTER"}, {258, "TAB"}, {259, "BACKSPACE"}, {260, "INSERT"},
            {261, "DELETE"}, {262, "RIGHT"}, {263, "LEFT"}, {264, "DOWN"}, {265, "UP"}, {266, "PAGE_UP"},
            {267, "PAGE_DOWN"}, {268, "HOME"}, {269, "END"}, {280, "CAPS_LOCK"}, {281, "SCROLL_LOCK"},
            {282, "NUM_LOCK"}, {283, "PRINT_SCREEN"}, {284, "PAUSE"}, {320, "KP_0"}, {321, "KP_1"},
            {322, "KP_2"}, {323, "KP_3"}, {324, "KP_4"}, {325, "KP_5"}, {326, "KP_6"}, {327, "KP_7"},
            {328, "KP_8"}, {329, "KP_9"}, {330, "KP_DECIMAL"}, {331, "KP_DIVIDE"}, {332, "KP_MULTIPLY"},
            {333, "KP_SUBTRACT"}, {334, "KP_ADD"}, {335, "KP_ENTER"}, {336, "KP_EQUAL"}, {340, "LEFT_SHIFT"},
            {341, "LEFT_CONTROL"}, {342, "LEFT_ALT"}, {343, "LEFT_SUPER"}, {344, "RIGHT_SHIFT"},
            {345, "RIGHT_CONTROL"}, {346, "RIGHT_ALT"}, {347, "RIGHT_SUPER"}, {348, "MENU"},
            {kMouseInput + 0, "MOUSE_LEFT"}, {kMouseInput + 1, "MOUSE_RIGHT"}, {kMouseInput + 2, "MOUSE_MIDDLE"},
            {kMouseInput + 3, "MOUSE_SIDE"}, {kMouseInput + 4, "MOUSE_EXTRA"}, {kMouseInput + 5, "MOUSE_FORWARD"},
            {kMouseInput + 6, "MOUSE_BACK"}, {kMouseWheelUp, "MOUSE_WHEEL_UP"}, {kMouseWheelDown, "MOUSE_WHEEL_DOWN"},
        };

        std::string keysValue(const std::array<int, 3> &inputs)
        {
            std::string value;
            for (const int input : inputs)
                if (input != 0)
                    value += (value.empty() ? "" : " ") + inputName(input);
            return value.empty() ? "NONE" : value;
        }

        bool parseKeys(const std::string &value, std::array<int, 3> &out)
        {
            std::array<int, 3> inputs{};
            size_t count = 0;
            std::string name;
            std::istringstream words(value);
            while (words >> name)
            {
                const int input = inputFromName(name);
                if (input < 0 || count == inputs.size())
                    return false;
                if (input != 0)
                    inputs[count++] = input;
            }
            out = inputs;
            return true;
        }

        std::string lowerCase(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return text;
        }

        bool parseGamepad(const std::string &value, int &out)
        {
            for (size_t i = 0; i < gamepadButtonNames().size(); ++i)
                if (lowerCase(value) == lowerCase(gamepadButtonNames()[i]))
                    return out = int(i), true;
            return false;
        }

        std::string trim(const std::string &text)
        {
            const size_t begin = text.find_first_not_of(" \t\r");
            if (begin == std::string::npos)
                return {};
            return text.substr(begin, text.find_last_not_of(" \t\r") - begin + 1);
        }

        bool parseBool(const std::string &value, bool &out)
        {
            const std::string lower = lowerCase(value);
            if (lower == "1" || lower == "true" || lower == "yes" || lower == "on")
                return out = true, true;
            if (lower == "0" || lower == "false" || lower == "no" || lower == "off")
                return out = false, true;
            return false;
        }

        bool parseInt(const std::string &value, int low, int high, int &out)
        {
            try
            {
                size_t used = 0;
                const int parsed = std::stoi(value, &used);
                if (used != value.size() || parsed < low || parsed > high)
                    return false;
                out = parsed;
                return true;
            }
            catch (...)
            {
                return false;
            }
        }

        bool apply(HostSettings &s, const std::string &key, const std::string &value)
        {
            if (key == "window_width")
                return parseInt(value, 320, 16384, s.windowWidth);
            if (key == "window_height")
                return parseInt(value, 240, 16384, s.windowHeight);
            if (key == "fullscreen")
                return parseBool(value, s.fullscreen);
            if (key == "vsync")
                return parseBool(value, s.vsync);
            if (key == "fps_limit")
                return parseInt(value, 0, 10000, s.fpsLimit);
            if (key == "aspect")
                return (value == "4:3" || value == "16:9" || value == "stretch") && (s.aspect = value, true);
            if (key == "smooth_scaling")
                return parseBool(value, s.smoothScaling);
            if (key == "renderer")
                return (value == "accurate" || value == "fast") && (s.renderer = value, true);
            if (key == "direct_display")
                return parseBool(value, s.directDisplay);
            if (key == "super_sampling")
            {
                int n = 0;
                return parseInt(value, 1, 16, n) && (n & (n - 1)) == 0 && (s.superSampling = n, true);
            }
            if (key == "progressive_scan")
                return parseBool(value, s.progressiveScan);
            if (key == "high_resolution")
                return parseBool(value, s.highResolution);
            if (key == "adaptive_resolution")
                return parseBool(value, s.adaptiveResolution);
            if (key == "fxaa")
                return parseBool(value, s.fxaa);
            if (key == "hud_smoothing")
                return parseBool(value, s.hudSmoothing);
            if (key == "car_lights")
                return parseInt(value, 100, 200, s.carLights);
            if (key == "stretched_hud")
                return parseBool(value, s.stretchedHud);
            if (key == "field_of_view")
                return parseInt(value, 90, 120, s.fieldOfView);
            if (key == "detail_distance")
                return parseInt(value, 100, 400, s.detailDistance);
            if (key == "bloom")
                return parseBool(value, s.bloom);
            if (key == "motion_blur")
                return parseBool(value, s.motionBlur);
            if (key == "dithering")
                return parseBool(value, s.dithering);
            if (key == "smooth_crashes")
                return parseBool(value, s.smoothCrashes);
            if (key == "gs_thread")
                return parseBool(value, s.gsThread);
            if (key == "fast_loading")
                return parseBool(value, s.fastLoading);
            if (key == "video_skip")
                return parseBool(value, s.videoSkip);
            if (key == "keep_speed")
                return parseBool(value, s.keepSpeed);
            if (key == "vibration")
                return parseBool(value, s.vibration);
            if (key == "analog_triggers")
                return parseBool(value, s.analogTriggers);
            if (key == "swap_triggers") // 1.7.0's: now two of the gamepad's buttons
            {
                bool swap = false;
                if (!parseBool(value, swap))
                    return false;
                if (swap)
                    s.assignGamepad(8, 10), s.assignGamepad(9, 11); // L1 is LT, R1 is RT
                return true;
            }
            if (key == "stick_deadzone")
            {
                int percent = 0;
                return parseInt(value, 0, 90, percent) && (s.stickDeadzone = float(percent) / 100.0f, true);
            }
            if (key == "gamepad_mappings")
                return s.gamepadMappings = value, true;
            if (key == "button_prompts")
                return (value == "auto" || value == "playstation" || value == "xbox" || value == "keyboard") &&
                       (s.buttonPrompts = value, true);
            if (key == "language")
                return (value == "english" || value == "french" || value == "german" || value == "spanish" ||
                        value == "italian" || value == "japanese") &&
                       (s.language = value, true);
            if (key == "volume")
                return parseInt(value, 0, 100, s.volume);
            if (key == "refresh_rate")
            {
                int rate = 0;
                return (value == "50" || value == "unlimited" || parseInt(value, 60, 1000, rate)) &&
                       (s.refreshRate = rate ? std::to_string(rate) : value, true);
            }
            if (key == "show_fps")
                return parseBool(value, s.showFps);
            for (size_t i = 0; i < s.keys.size(); ++i)
                if (key == std::string("key_") + padButtonNames()[i])
                    return parseKeys(value, s.keys[i]);
            for (size_t i = 0; i < s.gamepad.size(); ++i)
                if (key == std::string("pad_") + padButtonNames()[i])
                    return parseGamepad(value, s.gamepad[i]);
            return false;
        }
    }

    void HostSettings::assignGamepad(size_t button, int input)
    {
        for (int &other : gamepad)
            if (other == input)
                other = gamepad[button];
        gamepad[button] = input;
    }

    std::array<int, 16> gamepadInUse()
    {
        std::array<int, 16> gamepad = hostSettings().gamepad;
        if (hostSettings().analogTriggers)
            for (const int trigger : {10, 11}) // LT and L2, RT and R2
            {
                std::replace(gamepad.begin(), gamepad.end(), trigger, gamepad[size_t(trigger)]);
                gamepad[size_t(trigger)] = trigger;
            }
        return gamepad;
    }

    uint32_t mapGamepad(uint32_t buttons)
    {
        const std::array<int, 16> gamepad = gamepadInUse();
        if (hostSettings().analogTriggers)
            buttons &= ~(1u << 10 | 1u << 11); // LT and RT
        uint32_t pressed = 0u;
        for (size_t i = 0; i < gamepad.size(); ++i)
            pressed |= (buttons >> gamepad[i] & 1u) << i;
        return pressed;
    }

    std::array<std::array<int, 3>, 16> HostSettings::defaultKeys()
    {
        // A driving layout: W accelerates (cross), Space brakes (square), A and D steer, Left Ctrl
        // boosts (R1). Escape goes back (triangle). The arrows also move through the menus, and so
        // does the mouse: wheel up and down, left click selects (cross), right click goes back.
        return {{{265, kMouseWheelUp}, {264, 'S', kMouseWheelDown}, {263, 'A'}, {262, 'D'},
                 {'W', kMouseInput + 0}, {'C', 321}, {32}, {'V', 256, kMouseInput + 1},
                 {340}, {341}, {'E'}, {'Q'}, {257}, {258}, {}, {}}};
    }

    const std::array<const char *, 16> &padButtonNames()
    {
        static const std::array<const char *, 16> names = {"up", "down", "left", "right", "cross", "circle",
                                                           "square", "triangle", "l1", "r1", "l2", "r2",
                                                           "start", "select", "l3", "r3"};
        return names;
    }

    const std::array<const char *, 16> &gamepadButtonNames()
    {
        static const std::array<const char *, 16> names = {"Up", "Down", "Left", "Right", "A", "B", "X", "Y",
                                                           "LB", "RB", "LT", "RT", "Start", "Back", "LS", "RS"};
        return names;
    }

    std::string inputName(int input)
    {
        if (input == 0)
            return "NONE";
        if ((input >= 'A' && input <= 'Z') || (input >= '0' && input <= '9'))
            return std::string(1, char(input));
        if (input >= 290 && input <= 301)
            return "F" + std::to_string(input - 289);
        for (const NamedInput &named : kNamedInputs)
            if (named.code == input)
                return named.name;
        return "KEY_" + std::to_string(input);
    }

    int inputFromName(const std::string &name)
    {
        std::string upper = name;
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return char(std::toupper(c)); });
        if (upper == "NONE")
            return 0;
        if (upper.size() == 1 && ((upper[0] >= 'A' && upper[0] <= 'Z') || (upper[0] >= '0' && upper[0] <= '9')))
            return upper[0];
        if (upper.size() >= 2 && upper.size() <= 3 && upper[0] == 'F' && std::isdigit(static_cast<unsigned char>(upper[1])))
        {
            const int number = std::atoi(upper.c_str() + 1);
            if (number >= 1 && number <= 12)
                return 289 + number;
        }
        for (const NamedInput &named : kNamedInputs)
            if (upper == named.name)
                return named.code;
        if (upper.rfind("KEY_", 0) == 0 && upper.size() > 4 && std::isdigit(static_cast<unsigned char>(upper[4])))
            return std::atoi(upper.c_str() + 4);
        return -1;
    }

    const std::filesystem::path &hostSettingsFile()
    {
        return g_settingsFile;
    }

    bool loadHostSettings(const std::filesystem::path &path, std::string &errors)
    {
        g_settingsFile = path;
        std::ifstream file(path);
        if (!file)
            return false;
        HostSettings &settings = hostSettings();
        std::string line;
        for (int number = 1; std::getline(file, line); ++number)
        {
            line = trim(line.substr(0, line.find('#')));
            if (line.empty())
                continue;
            const size_t equals = line.find('=');
            if (equals == std::string::npos ||
                !apply(settings, trim(line.substr(0, equals)), trim(line.substr(equals + 1))))
                errors += path.filename().string() + ":" + std::to_string(number) + ": ignored '" + line + "'\n";
        }
        return true;
    }

    bool writeHostSettings(const std::filesystem::path &path)
    {
        const HostSettings &s = hostSettings();
        if (g_settingsFile.empty())
            g_settingsFile = path;
        std::ofstream file(path);
        file << "# Burnout Dominator Reversed settings. Lines are \"key = value\"; '#' starts a comment.\n"
                "\n"
                "# Window size in pixels at start-up (the window can be resized). F11 or Alt+Enter toggles full screen.\n"
                "window_width = " << s.windowWidth << "\n"
                "window_height = " << s.windowHeight << "\n"
                "fullscreen = " << (s.fullscreen ? "true" : "false") << "\n"
                "\n"
                "# vsync = true waits for the monitor refresh. fps_limit caps the display loop (0 = no cap).\n"
                "# The game itself runs at 50 frames per second (PAL), 60 or more: see refresh_rate.\n"
                "vsync = " << (s.vsync ? "true" : "false") << "\n"
                "fps_limit = " << s.fpsLimit << "\n"
                "# direct_display lets Vulkan show the picture itself (Windows): more frames a second. Turn it off if a\n"
                "# recording program or an overlay does not see the game. A change applies from the game's next start.\n"
                "direct_display = " << (s.directDisplay ? "true" : "false") << "\n"
                "\n"
                "# Picture shape: 16:9, 4:3 or stretch (the picture fills the window). With 16:9 the console\n"
                "# tells the game that the screen is 16:9 and the game draws a wider view. The game asks once,\n"
                "# when it starts, and a save state keeps the view it was saved with: a change applies from the\n"
                "# game's next start, and until then the window keeps the shape the game draws. The game has no\n"
                "# widescreen option of its own.\n"
                "aspect = " << s.aspect << "\n"
                "# Smooth (bilinear) enlargement instead of sharp pixels.\n"
                "smooth_scaling = " << (s.smoothScaling ? "true" : "false") << "\n"
                "\n"
                "# renderer draws the PS2's graphics: accurate (the console's picture) or fast (close to it, for a\n"
                "# graphics card the first is too much for). A change applies from the game's next start.\n"
                "renderer = " << s.renderer << "\n"
                "# Rendering quality. super_sampling renders 1, 2, 4, 8 or 16 samples per pixel: smoother edges,\n"
                "# more GPU work. progressive_scan shows whole frames instead of interlaced fields (no line combing).\n"
                "super_sampling = " << s.superSampling << "\n"
                "progressive_scan = " << (s.progressiveScan ? "true" : "false") << "\n"
                "# high_resolution builds a higher resolution from the samples: twice the PS2's (1280 pixels\n"
                "# wide) with super_sampling 4 or 8 (8 smooths the edges), four times (2560) with 16.\n"
                "# F1 > Resolution changes both.\n"
                "high_resolution = " << (s.highResolution ? "true" : "false") << "\n"
                "# adaptive_resolution lowers the resolution (4x to 2x to the PS2's) while the graphics card\n"
                "# cannot keep up, and raises it again once the card has room.\n"
                "adaptive_resolution = " << (s.adaptiveResolution ? "true" : "false") << "\n"
                "# fxaa smooths the edges of the finished picture; hud_smoothing makes the HUD and menu art\n"
                "# smooth instead of blocky at 2x and 4x.\n"
                "fxaa = " << (s.fxaa ? "true" : "false") << "\n"
                "hud_smoothing = " << (s.hudSmoothing ? "true" : "false") << "\n"
                "# car_lights makes the glow of every car's headlights, tail lights and indicators\n"
                "# brighter, in percent: 100 is the original, 150 and 200 show traffic from further away.\n"
                "car_lights = " << s.carLights << "\n"
                "# stretched_hud shows the race display and the menus' texts a third wider in 16:9, as the PS2 does.\n"
                "stretched_hud = " << (s.stretchedHud ? "true" : "false") << "\n"
                "# field_of_view is that of the camera behind your car, in degrees of a 4:3 picture (16:9 shows\n"
                "# about 10 more): 90 (original) to 120.\n"
                "field_of_view = " << s.fieldOfView << "\n"
                "# detail_distance keeps the detailed models of cars and scenery further away, in percent:\n"
                "# 100 is the original, 200 and 400 ask more of the graphics card.\n"
                "detail_distance = " << s.detailDistance << "\n"
                "# bloom is the glow around bright parts of the picture, motion_blur the blur at speed.\n"
                "bloom = " << (s.bloom ? "true" : "false") << "\n"
                "motion_blur = " << (s.motionBlur ? "true" : "false") << "\n"
                "# dithering shows the picture in 16-bit colours under a pattern of dots, as the PS2 does, instead of\n"
                "# the 24-bit colours it is drawn in.\n"
                "dithering = " << (s.dithering ? "true" : "false") << "\n"
                "# smooth_crashes draws your crashes at the frame rate of the race. The PS2 halves it there.\n"
                "smooth_crashes = " << (s.smoothCrashes ? "true" : "false") << "\n"
                "\n"
                "# gs_thread runs the PS2 graphics units (VIF1, VU1, GS) on a second CPU core.\n"
                "gs_thread = " << (s.gsThread ? "true" : "false") << "\n"
                "# fast_loading runs loading screens (silent, mostly idle) faster than real time.\n"
                "fast_loading = " << (s.fastLoading ? "true" : "false") << "\n"
                "# video_skip: holding Start (or its key) for a second skips any video, even one the game\n"
                "# does not let you skip, and those that follow while it is held: the game goes on at once.\n"
                "video_skip = " << (s.videoSkip ? "true" : "false") << "\n"
                "# keep_speed keeps the game's speed when the graphics cannot keep up: the game runs more\n"
                "# simulation steps per drawn frame instead of slowing down. It starts with the next race.\n"
                "keep_speed = " << (s.keepSpeed ? "true" : "false") << "\n"
                "\n"
                "# Gamepads: any Xbox, PlayStation 4/5 or SDL-compatible pad works next to the keyboard.\n"
                "# stick_deadzone is a percentage. gamepad_mappings may name an extra gamecontrollerdb.txt file.\n"
                "stick_deadzone = " << int(s.stickDeadzone * 100.0f + 0.5f) << "\n"
                "gamepad_mappings = " << s.gamepadMappings << "\n"
                "# vibration passes the game's pad vibration on to the gamepad.\n"
                "vibration = " << (s.vibration ? "true" : "false") << "\n"
                "# analog_triggers: the right trigger accelerates and the left one brakes, as far as they are\n"
                "# pressed, and they press no PS2 button. The PS2 game takes any press of its buttons for a full one.\n"
                "analog_triggers = " << (s.analogTriggers ? "true" : "false") << "\n"
                "# button_prompts draws the game's button symbols for a device: auto (the one you pressed\n"
                "# something on last, which changes as you play), playstation, xbox or keyboard (the first\n"
                "# key bound to each button).\n"
                "button_prompts = " << s.buttonPrompts << "\n"
                "\n"
                "# The game's language: english, french, german, spanish or italian on the European disc, the disc's\n"
                "# own on the others (english or japanese). The console tells the game\n"
                "# its language, which the game reads once, when it starts: a change applies from the game's next\n"
                "# start, and a save state keeps the language it was saved with.\n"
                "language = " << s.language << "\n"
                "\n"
                "# Sound volume in percent, and a frames-per-second counter in the window corner.\n"
                "volume = " << s.volume << "\n"
                "show_fps = " << (s.showFps ? "true" : "false") << "\n"
                "# refresh_rate 60 or 50 answers the game's 50/60 Hz question at start-up.\n"
                "# 120, 144, 240... (up to 1000) answers 60 and runs the whole game that many frames a second:\n"
                "# smoother, at the same speed, with more CPU work. A change applies at the next menu page.\n"
                "# unlimited follows what the PC can draw: a guess from the menus for the first race, then what it\n"
                "# could do in the last one; the game always keeps its speed. The window shows every frame with\n"
                "# vsync = false and fps_limit = 0.\n"
                "refresh_rate = " << s.refreshRate << "\n"
                "\n"
                "# Keyboard and mouse controls, three inputs at most per button: letters, digits, F1-F12,\n"
                "# SPACE, ENTER, ESCAPE, TAB, UP, LEFT_SHIFT, KP_0, MOUSE_LEFT, MOUSE_RIGHT, MOUSE_WHEEL_UP...\n"
                "# or NONE.\n"
                "# F1 opens the settings menu, which also changes them.\n";
        for (size_t i = 0; i < s.keys.size(); ++i)
            file << "key_" << padButtonNames()[i] << " = " << keysValue(s.keys[i]) << '\n';
        file << "\n"
                "# The gamepad's button for each PS2 button, by its Xbox name: Up, Down, Left, Right, A, B, X, Y,\n"
                "# LB, RB, LT, RT, Start, Back, LS, RS. On a PlayStation pad A, B, X and Y are cross, circle,\n"
                "# square and triangle, and LB to RT are L1, R1, L2 and R2.\n";
        for (size_t i = 0; i < s.gamepad.size(); ++i)
            file << "pad_" << padButtonNames()[i] << " = " << gamepadButtonNames()[size_t(s.gamepad[i])] << '\n';
        return static_cast<bool>(file);
    }
}
