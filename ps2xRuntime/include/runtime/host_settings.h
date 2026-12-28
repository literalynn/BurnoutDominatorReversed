#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace ps2x
{
    // Player-facing display and input settings, read from a settings.ini file
    // ("key = value" lines, '#' comments) before the runtime starts.
    struct HostSettings
    {
        int windowWidth = 1280;
        int windowHeight = 720; // 16:9, like the default aspect
        bool fullscreen = false;   // borderless window on the current monitor
        bool vsync = true;         // presentation waits for the monitor refresh
        int fpsLimit = 0;          // presentation loop limit, 0 = none (monitor refresh with vsync)
        std::string aspect = "16:9"; // 16:9 (in-game widescreen), 4:3 or stretch
        bool smoothScaling = true; // bilinear filtering when the image is enlarged
        // accurate (paraLLEl-GS, the picture of the console) or fast (the hardware renderer, much less work for
        // the GPU, a picture that is close to it). Read when the game starts.
        std::string renderer = "accurate";
        int superSampling = 4;     // paraLLEl-GS SSAA: 1, 2, 4, 8 or 16
        bool progressiveScan = true; // whole frames instead of interlaced fields (no line combing)
        bool highResolution = true;  // 2x the PS2 resolution from 4 or 8 samples a pixel, 4x from 16
        // Lower the resolution while the GPU cannot keep up (runtime/adaptive_resolution.h). Off for
        // settings files written before it existed; the runner turns it on for a new file.
        bool adaptiveResolution = false;
        bool fxaa = false;           // FXAA on the frame before it is scaled to the window
        bool hudSmoothing = true;    // the HUD's bilinear art interpolated per sample at 2x and 4x (no menu row)
        int carLights = 100;         // brightness of the cars' light glows in percent: 100 (original), 150 or 200
        bool stretchedHud = false;   // in 16:9, the race's display and the menus' texts a third wider, as on a console
        int fieldOfView = 90;        // of the camera behind the car, in degrees: 90 (original) to 120
        int detailDistance = 100;    // where cars and scenery change to simpler models, in percent: 100 (original), 200 or 400
        bool bloom = true;           // the glow around bright parts of the picture
        bool motionBlur = true;      // the picture's edges blurred at speed
        bool directDisplay = true;   // Vulkan shows the frames itself (runtime/direct_display.h); false: the window's OpenGL
        bool dithering = false;      // the finished picture in 16-bit colours under a pattern of dots, as on a console
        bool smoothCrashes = true;   // crashes at the race's frame rate; false: half of it, as on a console
        bool gsThread = true;        // VIF1, VU1 and GS submission on a second thread
        bool fastLoading = true;     // run faster than real time while the game is silent and idle
        bool videoSkip = true;       // holding Start skips any video (runtime/video_skip.h)
        bool keepSpeed = true;       // COP0 Count runs: the game steps more when frames come late
        float stickDeadzone = 0.12f;
        bool vibration = true;       // the game's pad vibration on the host gamepad
        bool analogTriggers = false; // the triggers are pedals (triggerPedals()) and press no DualShock 2 button
        std::string gamepadMappings; // extra SDL_GameControllerDB mappings file
        // The game's button symbols: auto (the last device used), playstation, xbox or keyboard.
        std::string buttonPrompts = "auto";
        // The console's system language, which a game reads at boot: english, french, german, spanish, italian or japanese.
        std::string language = "english";
        int volume = 100;            // sound volume in percent
        // "60" or "50": the answer to the game's boot question. 61 to 1000 answers 60
        // and runs the game that many frames a second, "unlimited" as many as the host can
        // (Burnout: src/burnout_frame_rate.cpp).
        std::string refreshRate = "60";
        bool showFps = false;        // frames per second in a corner of the window
        // Keyboard and mouse controls: up to three inputs for each DualShock 2 button, in the
        // order of padButtonNames(). An input is a raylib key code, kMouseInput + a raylib
        // mouse button, or a wheel direction; 0 is none.
        std::array<std::array<int, 3>, 16> keys = defaultKeys();

        static std::array<std::array<int, 3>, 16> defaultKeys();
        // The host gamepad's button, a gamepadButtonNames() index, that presses each DualShock 2
        // button, in the order of padButtonNames(): the one in the same place.
        std::array<int, 16> gamepad{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        // Gives a DualShock 2 button another gamepad button. The one that had it takes the old one,
        // so that none is left without.
        void assignGamepad(size_t button, int input);
    };

    constexpr int kMouseInput = 1000;
    constexpr int kMouseWheelUp = kMouseInput + 10;   // a notch presses the button briefly
    constexpr int kMouseWheelDown = kMouseInput + 11;

    // The DualShock 2 buttons keys can be bound to: up, down, left, right, cross, circle,
    // square, triangle, L1, R1, L2, R2, start, select, L3, R3.
    const std::array<const char *, 16> &padButtonNames();
    // The buttons in the same places on a host gamepad, by their Xbox names: Up, Down, Left, Right,
    // A, B, X, Y, LB, RB, LT, RT, Start, Back, LS, RS.
    const std::array<const char *, 16> &gamepadButtonNames();
    // HostSettings::gamepad as it is played: with analogTriggers LT and RT are pedals, so what they would press takes
    // the buttons of L2 and R2, which the pedals leave without one.
    std::array<int, 16> gamepadInUse();
    // What a gamepad's buttons (bit i: gamepadButtonNames()[i]) press on the DualShock 2 (bit i:
    // padButtonNames()[i]), by gamepadInUse.
    uint32_t mapGamepad(uint32_t buttons);
    // "X", "LEFT_SHIFT", "MOUSE_LEFT"... and back; an unknown name is -1, "NONE" is 0.
    std::string inputName(int input);
    int inputFromName(const std::string &name);

    HostSettings &hostSettings();
    // The file the settings were loaded from (or written to first), for saving changes.
    const std::filesystem::path &hostSettingsFile();

    // Applies the keys of an existing file; errors lists malformed or unknown lines.
    bool loadHostSettings(const std::filesystem::path &path, std::string &errors);
    // Writes the current settings with explanations, for a first launch.
    bool writeHostSettings(const std::filesystem::path &path);
}
