#include "runtime/ps2_pad.h"
#include "ps2_host_backend.h"
#include "runtime/gamepad_rumble.h"
#include "runtime/host_settings.h"
#include "runtime/input_device.h"
#include "runtime/settings_menu.h"
#include "runtime/vblank_rate.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#if defined(PS2X_HAS_SDL2)
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <iostream>
#endif

namespace
{
    constexpr uint8_t kPadAnalogMarker = 0x73;
    constexpr uint8_t kPadStickCenter = 0x80;

    constexpr uint16_t PAD_LEFT = 0x0080u;
    constexpr uint16_t PAD_DOWN = 0x0040u;
    constexpr uint16_t PAD_RIGHT = 0x0020u;
    constexpr uint16_t PAD_UP = 0x0010u;
    constexpr uint16_t PAD_START = 0x0008u;
    constexpr uint16_t PAD_R3 = 0x0004u;
    constexpr uint16_t PAD_L3 = 0x0002u;
    constexpr uint16_t PAD_SELECT = 0x0001u;
    constexpr uint16_t PAD_SQUARE = 0x8000u;
    constexpr uint16_t PAD_CROSS = 0x4000u;
    constexpr uint16_t PAD_CIRCLE = 0x2000u;
    constexpr uint16_t PAD_TRIANGLE = 0x1000u;
    constexpr uint16_t PAD_R1 = 0x0800u;
    constexpr uint16_t PAD_L1 = 0x0400u;
    constexpr uint16_t PAD_R2 = 0x0200u;
    constexpr uint16_t PAD_L2 = 0x0100u;
    // In padButtonNames() order (host_settings.h).
    constexpr uint16_t kPadMasks[16] = {PAD_UP, PAD_DOWN, PAD_LEFT, PAD_RIGHT, PAD_CROSS, PAD_CIRCLE,
                                        PAD_SQUARE, PAD_TRIANGLE, PAD_L1, PAD_R1, PAD_L2, PAD_R2,
                                        PAD_START, PAD_SELECT, PAD_L3, PAD_R3};

    // Sticks in -1..1 and the gamepad's own buttons, bit i for gamepadButtonNames()[i].
    struct GamepadInput
    {
        uint32_t pressed = 0u;
        float lx = 0.0f, ly = 0.0f, rx = 0.0f, ry = 0.0f;
        float leftTrigger = 0.0f, rightTrigger = 0.0f; // 0 to 1
        bool guide = false;
        ps2x::InputDevice kind = ps2x::InputDevice::Xbox;
    };

    std::atomic<ps2x::InputDevice> g_lastDevice{ps2x::InputDevice::Keyboard};
    std::atomic<bool> g_deviceUsed{false};

#if defined(PS2X_HAS_SDL2)
    SDL_GameController *g_controller = nullptr;

    // SDL2 game controllers: Xbox, PlayStation 3/4/5, Switch and the SDL_GameControllerDB
    // pads, over USB or Bluetooth, with or without Steam. Opened and pumped by the thread
    // that reads the pad.
    bool readGamepad(GamepadInput &input)
    {
        static const bool ready = []
        {
            SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
            // Without SDL video nothing pumps window messages on this thread: SDL handles
            // device and raw input messages on its own thread, and Xbox pads are polled
            // through XInput instead of raw input.
            SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
            SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
            // SDL would turn SIGINT and SIGTERM into an SDL_QUIT event that nothing reads.
            SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
            SDL_SetMainReady();
            if (SDL_Init(SDL_INIT_GAMECONTROLLER) != 0)
            {
                std::cerr << "[pad] SDL game controllers unavailable: " << SDL_GetError() << std::endl;
                return false;
            }
            if (!ps2x::hostSettings().gamepadMappings.empty())
                SDL_GameControllerAddMappingsFromFile(ps2x::hostSettings().gamepadMappings.c_str());
            return true;
        }();
        SDL_GameController *&controller = g_controller;
        if (!ready)
            return false;
        // SDL 3, also through sdl2-compat, polls udev for hotplug only in the event pump. Nothing
        // reads the queue: the window is GLFW's.
        SDL_PumpEvents();
        SDL_GameControllerUpdate();
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
        if (controller && !SDL_GameControllerGetAttached(controller))
        {
            std::cerr << "[pad] gamepad disconnected" << std::endl;
            SDL_GameControllerClose(controller);
            controller = nullptr;
        }
        for (int index = 0; !controller && index < SDL_NumJoysticks(); ++index)
            if (SDL_IsGameController(index) && (controller = SDL_GameControllerOpen(index)))
                std::cerr << "[pad] gamepad: " << SDL_GameControllerName(controller) << std::endl;
        if (!controller)
            return false;

        // In gamepadButtonNames() order; the triggers, axes in SDL, are read below.
        static constexpr SDL_GameControllerButton kButtons[16] = {
            SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
            SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B,
            SDL_CONTROLLER_BUTTON_X, SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
            SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_INVALID, SDL_CONTROLLER_BUTTON_INVALID,
            SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_LEFTSTICK,
            SDL_CONTROLLER_BUTTON_RIGHTSTICK};
        for (int i = 0; i < 16; ++i)
            if (SDL_GameControllerGetButton(controller, kButtons[i]))
                input.pressed |= 1u << i;
        input.guide = SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_GUIDE) != 0;
        auto axis = [&](SDL_GameControllerAxis which)
        { return std::max(-1.0f, SDL_GameControllerGetAxis(controller, which) / 32767.0f); };
        constexpr float kTriggerPressed = 8000.0f / 32767.0f;
        input.leftTrigger = axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        input.rightTrigger = axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        if (input.leftTrigger > kTriggerPressed)
            input.pressed |= 1u << 10;
        if (input.rightTrigger > kTriggerPressed)
            input.pressed |= 1u << 11;
        input.lx = axis(SDL_CONTROLLER_AXIS_LEFTX);
        input.ly = axis(SDL_CONTROLLER_AXIS_LEFTY);
        input.rx = axis(SDL_CONTROLLER_AXIS_RIGHTX);
        input.ry = axis(SDL_CONTROLLER_AXIS_RIGHTY);
        switch (SDL_GameControllerGetType(controller))
        {
        case SDL_CONTROLLER_TYPE_PS3:
        case SDL_CONTROLLER_TYPE_PS4:
        case SDL_CONTROLLER_TYPE_PS5:
            input.kind = ps2x::InputDevice::PlayStation;
            break;
        default:
            break;
        }
        static bool reported = false;
        if (!reported && input.pressed != 0u)
        {
            reported = true;
            std::cerr << "[pad] gamepad buttons received" << std::endl;
        }
        return true;
    }
#else
    // Without SDL2: raylib's gamepads (GLFW and its built-in SDL_GameControllerDB subset).
    bool readGamepad(GamepadInput &input)
    {
        int gamepad = -1;
        for (int index = 0; index < 4 && gamepad < 0; ++index)
            if (IsGamepadAvailable(index))
                gamepad = index;
        if (gamepad < 0)
            return false;
        // In gamepadButtonNames() order.
        static constexpr int kButtons[16] = {
            GAMEPAD_BUTTON_LEFT_FACE_UP, GAMEPAD_BUTTON_LEFT_FACE_DOWN, GAMEPAD_BUTTON_LEFT_FACE_LEFT,
            GAMEPAD_BUTTON_LEFT_FACE_RIGHT, GAMEPAD_BUTTON_RIGHT_FACE_DOWN, GAMEPAD_BUTTON_RIGHT_FACE_RIGHT,
            GAMEPAD_BUTTON_RIGHT_FACE_LEFT, GAMEPAD_BUTTON_RIGHT_FACE_UP, GAMEPAD_BUTTON_LEFT_TRIGGER_1,
            GAMEPAD_BUTTON_RIGHT_TRIGGER_1, GAMEPAD_BUTTON_LEFT_TRIGGER_2, GAMEPAD_BUTTON_RIGHT_TRIGGER_2,
            GAMEPAD_BUTTON_MIDDLE_RIGHT, GAMEPAD_BUTTON_MIDDLE_LEFT, GAMEPAD_BUTTON_LEFT_THUMB,
            GAMEPAD_BUTTON_RIGHT_THUMB};
        for (int i = 0; i < 16; ++i)
            if (IsGamepadButtonDown(gamepad, kButtons[i]))
                input.pressed |= 1u << i;
        input.guide = IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_MIDDLE);
        const std::string name = GetGamepadName(gamepad);
        if (name.find("PS") != std::string::npos || name.find("Dual") != std::string::npos)
            input.kind = ps2x::InputDevice::PlayStation;
        input.lx = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_X);
        input.ly = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_Y);
        input.rx = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_X);
        input.ry = GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_Y);
        input.leftTrigger = (GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_LEFT_TRIGGER) + 1.0f) / 2.0f; // -1 at rest
        input.rightTrigger = (GetGamepadAxisMovement(gamepad, GAMEPAD_AXIS_RIGHT_TRIGGER) + 1.0f) / 2.0f;
        return true;
    }
#endif

    // The game thread reads the pad while the game runs, the settings menu (window thread) also
    // while it is paused: one read at a time, and the menu reuses a read a few milliseconds old.
    std::mutex g_padMutex;
    GamepadInput g_lastPad;
    bool g_lastConnected = false;
    std::chrono::steady_clock::time_point g_lastRead;

    bool pollGamepad(GamepadInput &input)
    {
        std::lock_guard<std::mutex> lock(g_padMutex);
        g_lastConnected = readGamepad(input);
        g_lastPad = input;
        g_lastRead = std::chrono::steady_clock::now();
        return g_lastConnected;
    }
}

bool PSPadBackend::readState(int /*port*/, int /*slot*/, uint8_t *data, size_t size)
{
    if (!data || size < 32)
        return false;

    std::memset(data, 0, 32);
    data[0] = 0x01;
    data[1] = kPadAnalogMarker;
    data[2] = 0xFF;
    data[3] = 0xFF;
    data[4] = data[5] = data[6] = data[7] = kPadStickCenter;

    uint16_t btns = 0xFFFFu;
    auto clearBit = [&btns](uint16_t mask)
    { btns &= ~mask; };

    // The first connected gamepad and the keyboard both drive the DualShock 2, at any time.
    GamepadInput pad;
    const bool gamepad = pollGamepad(pad);
    ps2x::TriggerPedals &pedals = ps2x::triggerPedals();
    pedals = {};
    bool gamepadUsed = false, keyboardUsed = false;
    if (gamepad)
    {
        // Not while the settings menu has the pad: a button that closed it may still be held.
        const bool captured = ps2x::settingsMenuCapturesInput();
        const uint32_t pressed = captured ? 0u : ps2x::mapGamepad(pad.pressed);
        if (ps2x::hostSettings().analogTriggers && !captured)
            pedals = {ps2x::triggerPedal(pad.rightTrigger), ps2x::triggerPedal(pad.leftTrigger)};
        for (int i = 0; i < 16; ++i)
            if (pressed >> i & 1u)
                clearBit(kPadMasks[i]);
        gamepadUsed = pad.pressed != 0u || std::max({std::fabs(pad.lx), std::fabs(pad.ly), std::fabs(pad.rx),
                                                     std::fabs(pad.ry)}) > 0.5f;

        // Radial dead zone, then the remaining range spread over 0..255.
        const float deadzone = ps2x::hostSettings().stickDeadzone;
        auto stick = [&](float x, float y, uint8_t &outX, uint8_t &outY)
        {
            const float length = std::sqrt(x * x + y * y);
            const float scale = length <= deadzone ? 0.0f
                                                   : std::min(1.0f, (length - deadzone) / (1.0f - deadzone)) / length;
            auto toByte = [](float v)
            { return static_cast<uint8_t>(std::clamp(std::lround(128.0f + v * 127.5f), 0l, 255l)); };
            outX = toByte(x * scale);
            outY = toByte(y * scale);
        };
        stick(pad.lx, pad.ly, data[6], data[7]);
        stick(pad.rx, pad.ry, data[4], data[5]);
    }

    // Keyboard and mouse, as bound in settings.ini (padButtonNames() order); not while the
    // settings menu has them.
    if (!ps2x::settingsMenuCapturesInput())
    {
        const bool alt = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
        // A wheel notch holds its binding for 50 ms of the game's time, then leaves it released as
        // long: the menus look at the pad 25 or 30 times a second.
        const int wheelHold = static_cast<int>(ps2x::padReadRate() / 20u);
        static int wheelReads = 0, wheelDirection = 0; // left of both, and the notch
        if (wheelReads > 0)
            --wheelReads;
        if (wheelReads == 0 && (wheelDirection = ps2x::takeMouseWheelNotch()) != 0)
            wheelReads = 2 * wheelHold;
        const int wheelInput = wheelReads > wheelHold
                                   ? (wheelDirection > 0 ? ps2x::kMouseWheelUp : ps2x::kMouseWheelDown)
                                   : 0;
        const auto &keys = ps2x::hostSettings().keys;
        for (size_t button = 0; button < keys.size(); ++button)
            for (const int input : keys[button])
            {
                const bool down = input == ps2x::kMouseWheelUp || input == ps2x::kMouseWheelDown
                                      ? input == wheelInput
                                  : input >= ps2x::kMouseInput ? IsMouseButtonDown(input - ps2x::kMouseInput)
                                  : input == KEY_ENTER       ? IsKeyDown(input) && !alt // Alt+Enter: full screen
                                  : input == KEY_ESCAPE      ? IsKeyDown(input) && !ps2x::escapeAsksToQuit()
                                  : input > 0                ? IsKeyDown(input)
                                                             : false;
                if (down)
                {
                    clearBit(kPadMasks[button]);
                    keyboardUsed = true;
                }
            }
    }

    // Prompts follow the last device used; both at once keep the current one.
    if (gamepadUsed != keyboardUsed)
        ps2x::noteInputDevice(gamepadUsed ? pad.kind : ps2x::InputDevice::Keyboard);
    else if (!g_deviceUsed && gamepad)
        g_lastDevice = pad.kind;

    data[2] = static_cast<uint8_t>(btns & 0xFF);
    data[3] = static_cast<uint8_t>(btns >> 8);
    return true;
}

ps2x::TriggerPedals &ps2x::triggerPedals()
{
    static TriggerPedals pedals;
    return pedals;
}

float ps2x::triggerPedal(float trigger)
{
    return std::clamp((trigger - 0.1f) / 0.8f, 0.0f, 1.0f);
}

ps2x::HostGamepad ps2x::readHostGamepad()
{
    GamepadInput pad;
    HostGamepad out;
    {
        std::unique_lock<std::mutex> lock(g_padMutex);
        if (std::chrono::steady_clock::now() - g_lastRead < std::chrono::milliseconds(15))
            pad = g_lastPad, out.connected = g_lastConnected;
        else
        {
            lock.unlock();
            out.connected = pollGamepad(pad);
        }
    }
    out.playStation = pad.kind == ps2x::InputDevice::PlayStation;
    out.lx = pad.lx;
    out.ly = pad.ly;
    out.buttons = pad.pressed | (pad.guide ? 1u << kGuideButton : 0u);
    return out;
}

void ps2x::noteInputDevice(InputDevice device)
{
    g_deviceUsed = true;
    g_lastDevice = device;
}

ps2x::InputDevice ps2x::buttonPromptDevice()
{
    const std::string &prompts = hostSettings().buttonPrompts;
    return prompts == "playstation" ? InputDevice::PlayStation
           : prompts == "xbox"      ? InputDevice::Xbox
           : prompts == "keyboard"  ? InputDevice::Keyboard
                                    : g_lastDevice.load();
}

void ps2x::setGamepadRumble(bool small, uint8_t large)
{
#if defined(PS2X_HAS_SDL2)
    std::lock_guard<std::mutex> lock(g_padMutex); // the menu's reads may close a lost pad
    if (!g_controller || !ps2x::hostSettings().vibration)
        return;
    // The game sets the motors when they change; a long duration keeps them running until then.
    const Uint16 low = static_cast<Uint16>(large * 257u);
    const Uint16 high = small ? 0xFFFFu : 0u;
    SDL_GameControllerRumble(g_controller, low, high, low || high ? 10000u : 0u);
#else
    (void)small;
    (void)large;
#endif
}
