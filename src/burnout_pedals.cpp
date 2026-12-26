// A gamepad's triggers as pedals (settings.ini analog_triggers): the right one accelerates and the
// left one brakes, as far as they are pressed. The game reads how hard its accelerate and brake
// buttons are pressed, then takes any press for a full one; its car takes amounts all the same,
// from the right stick (FINDINGS.md E033). With both triggers released, the game's own reading
// stands: buttons, keyboard and right stick.
#include "burnout_pedals.h"

#include "burnout_wrap.h"
#include "ps2_runtime_macros.h"
#include "runtime/gamepad_rumble.h"

#include <cstdint>
#include <cstring>

namespace burnout {
namespace {
PS2Runtime::RecompiledFunction g_accelerator = nullptr;
PS2Runtime::RecompiledFunction g_brake = nullptr;
PS2Runtime::RecompiledFunction g_drive = nullptr;

float g_pressed = 0.0f; // the accelerator the trigger gave last

// The two readers' ends: the time of the player's last input, and the amount in f0.
void giveBack(uint8_t* rdram, R5900Context* ctx, float amount) {
    constexpr uint32_t kNow = 0x4915C0;
    std::memcpy(rdram + ((GPR_U32(ctx, 4) + 0x164u) & (PS2_RAM_SIZE - 4)), rdram + kNow, sizeof(uint32_t));
    ctx->f[0] = amount;
    ctx->pc = GPR_U32(ctx, 31);
}

// 0x214FC8(a0 = the player's controls) returns the accelerator, 0 to 1, and 0x215090 the brake.
void accelerator(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    g_pressed = ps2x::triggerPedals().accelerator;
    if (g_pressed > 0.0f)
        giveBack(rdram, ctx, g_pressed);
    else
        g_accelerator(rdram, ctx, runtime);
}

void brake(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (const float pressed = ps2x::triggerPedals().brake; pressed > 0.0f)
        giveBack(rdram, ctx, pressed);
    else
        g_brake(rdram, ctx, runtime);
}

// 0x27D748(a0 = a car's physics) drives a car, the player's or another. +0x13A4 is its accelerator
// as read above and +0x138C the throttle: four times as much, up to 1, for the right stick, which
// counts to the fourth power. A trigger would be at full throttle from a quarter of its way.
void drive(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto at = [&](uint32_t offset) { return rdram + ((GPR_U32(ctx, 4) + offset) & (PS2_RAM_SIZE - 4)); };
    if (g_pressed > 0.0f && std::memcmp(at(0x13A4), &g_pressed, sizeof(g_pressed)) == 0) {
        std::memcpy(at(0x138C), &g_pressed, sizeof(g_pressed));
        g_pressed = 0.0f; // the other cars' throttles are theirs
    }
    g_drive(rdram, ctx, runtime);
}
} // namespace

void installPedals(PS2Runtime& runtime) {
    wrap(runtime, 0x214FC8, g_accelerator, accelerator);
    wrap(runtime, 0x215090, g_brake, brake);
    wrap(runtime, 0x27D748, g_drive, drive);
}
} // namespace burnout
