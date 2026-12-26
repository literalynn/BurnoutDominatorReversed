// How the game draws its races (settings.ini smooth_crashes, detail_distance, bloom, motion_blur,
// field_of_view), through the engine's own switches and numbers (FINDINGS.md E031). The settings
// are read at every frame, so a change made in F1 shows as soon as the menu closes, and a save
// state made with others takes the current ones. At the console's values (false, 100, true, true,
// 90) the wrappers write what the game already has there.
#include "burnout_scene.h"

#include "burnout_wrap.h"
#include "ps2_runtime_macros.h"
#include "runtime/host_settings.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace burnout {
namespace {
constexpr uint32_t kHalfRateWanted = 0x51B927; // byte, set by the event's logic
constexpr uint32_t kGovernorType = 0x51B92C;   // 0: a fixed number of steps a frame, 1: catches up
constexpr uint32_t kSteps = 0x51B944;          // simulation steps of the frame
constexpr uint32_t kStepTime = 0x4915BC;       // float, seconds in one of them
constexpr uint32_t kPlayers = 0x1E87A10;       // players in the event
constexpr uint32_t kBloomSwitch = 0x43E818;    // bytes of the graphics manager 0x43E7C0
constexpr uint32_t kBlurSwitch = 0x43E81A;
constexpr uint32_t kCarDistances = 0x43E820;   // 5 floats, metres: 3 for race cars, 2 for traffic
constexpr uint32_t kStockCarDistances = 0x412A48;
constexpr int kCarDistanceCount = 5;

PS2Runtime::RecompiledFunction g_preSimulation = nullptr;
PS2Runtime::RecompiledFunction g_renderRace = nullptr;
PS2Runtime::RecompiledFunction g_renderFrontEnd = nullptr;
PS2Runtime::RecompiledFunction g_beginInstances = nullptr;
PS2Runtime::RecompiledFunction g_updateShake = nullptr;
PS2Runtime::RecompiledFunction g_updateDucker = nullptr;
PS2Runtime::RecompiledFunction g_setAngleOfView = nullptr;

bool g_halfRateLifted = false; // this frame, of a crash the console draws at half the rate

// In 64ths, so that 100 is exactly 1: the game thread rounds toward zero, and /fp:fast makes a
// division by 100 a multiplication by 0.01.
float detailScale() {
    return static_cast<float>(ps2x::hostSettings().detailDistance * 64 / 100) / 64.0f;
}

// 0x208FA8(a0 = the game 0x491540) runs once a frame, before the steps, and hands the half rate
// wanted by the event to the frame governor and to RenderWare. While a player's car is wrecked, the
// logic of a one-player event asks for it with governor type 0, and afterwards takes both back
// (0, type 1): the crash gets here what the race around it has. In split screen the event asks for
// it from start to end, for the console's sake: that stays.
void preSimulation(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    int32_t players = 0;
    std::memcpy(&players, rdram + kPlayers, sizeof(players));
    g_halfRateLifted = ps2x::hostSettings().smoothCrashes && rdram[kHalfRateWanted] && players < 2;
    if (g_halfRateLifted) {
        constexpr uint32_t kCatchesUp = 1;
        rdram[kHalfRateWanted] = 0;
        std::memcpy(rdram + kGovernorType, &kCatchesUp, sizeof(kCatchesUp));
    }
    g_preSimulation(rdram, ctx, runtime);
}

// What the game moves by one step a frame, whatever the steps in it, goes half as fast in a crash on
// the console, where a frame has two: its share of a step.
float consoleShare(const uint8_t* rdram) {
    int32_t steps = 0;
    std::memcpy(&steps, rdram + kSteps, sizeof(steps));
    return g_halfRateLifted ? static_cast<float>(steps) * 0.5f : 1.0f;
}

// 0x157948(a0 = a camera's shake, f12 = one step) unless [a0 + 0x28] asks for the time of the frame.
void updateShake(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    uint32_t frameTime = 0;
    std::memcpy(&frameTime, rdram + ((GPR_U32(ctx, 4) + 0x28u) & (PS2_RAM_SIZE - 4)), sizeof(frameTime));
    if (frameTime == 0)
        ctx->f[12] *= consoleShare(rdram);
    g_updateShake(rdram, ctx, runtime);
}

// 0x2BCA58 brings the sound back after a crashbreaker, by the step time it reads itself.
void updateDucker(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    float stepTime = 0.0f;
    std::memcpy(&stepTime, rdram + kStepTime, sizeof(stepTime));
    const float share = stepTime * consoleShare(rdram);
    std::memcpy(rdram + kStepTime, &share, sizeof(share));
    g_updateDucker(rdram, ctx, runtime);
    std::memcpy(rdram + kStepTime, &stepTime, sizeof(stepTime));
}

// Before the world is drawn: the switches its passes read, and the distances at which race cars and
// traffic change to simpler models, from the game's own table.
void applyScene(uint8_t* rdram) {
    const ps2x::HostSettings& settings = ps2x::hostSettings();
    rdram[kBloomSwitch] = settings.bloom ? 1 : 0;
    rdram[kBlurSwitch] = settings.motionBlur ? 1 : 0;
    float distances[kCarDistanceCount];
    std::memcpy(distances, rdram + kStockCarDistances, sizeof(distances));
    for (float& distance : distances)
        distance *= detailScale();
    std::memcpy(rdram + kCarDistances, distances, sizeof(distances));
}

// 0x31B888 draws a race for one player, 0x31BE58 the world behind the front end's pages.
void renderRace(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    applyScene(rdram);
    g_renderRace(rdram, ctx, runtime);
}

void renderFrontEnd(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    applyScene(rdram);
    g_renderFrontEnd(rdram, ctx, runtime);
}

// 0x1AEF98 starts drawing the copies of one model of the track (trees, lamp posts, cones...):
// f12 is the distance where its detailed mesh gives way to the simple one, f13 where it ends. The
// track's loop (0x31B0D8) drops the detailed copies of a whole block past the unscaled f13.
void beginInstances(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    ctx->f[12] = std::min(ctx->f[12] * detailScale(), std::max(ctx->f[12], ctx->f[13]));
    ctx->f[13] *= detailScale();
    g_beginInstances(rdram, ctx, runtime);
}

// How much of what a camera shows comes from the view behind the car, 0 to 1. A player's cameras
// have a manager, which holds the camera of the picture and, one bit each, the views in use: 9 and
// 10 are behind the car, 24 goes from a view to another in a given time (at the start of a race, to
// a takedown), others are the bumper's, a crash's... Nothing is in use in the front end.
float shareBehindCar(const uint8_t* rdram, uint32_t camera) {
    constexpr uint32_t kManagers = 0x4BAA30, kManagerSize = 0x1EF0, kPictureCamera = 0x4D0, kInUse = 0x1EB0;
    constexpr uint32_t kBlendStart = 0x1AD8, kBlendTime = 0x1ADC, kBlendNow = 0x1AE4, kBlendFrom = 0x1AE8, kBlendTo = 0x1AEC;
    constexpr uint64_t kBehindCar = 3ull << 9, kBlend = 1ull << 24;
    for (uint32_t player = 0; player < 2; ++player) {
        const uint8_t* const manager = rdram + kManagers + player * kManagerSize;
        if (camera != kManagers + player * kManagerSize + kPictureCamera)
            continue;
        uint64_t inUse = 0;
        std::memcpy(&inUse, manager + kInUse, sizeof(inUse));
        if (!(inUse & kBlend))
            return (inUse & kBehindCar) ? 1.0f : 0.0f;
        float start = 0.0f, time = 0.0f, now = 0.0f;
        uint32_t from = 0, to = 0;
        std::memcpy(&start, manager + kBlendStart, sizeof(start));
        std::memcpy(&time, manager + kBlendTime, sizeof(time));
        std::memcpy(&now, manager + kBlendNow, sizeof(now));
        std::memcpy(&from, manager + kBlendFrom, sizeof(from));
        std::memcpy(&to, manager + kBlendTo, sizeof(to));
        const float t = time > 0.0f ? std::clamp((now - start) / time, 0.0f, 1.0f) : 1.0f;
        return ((from == 9 || from == 10) ? 1.0f - t : 0.0f) + ((to == 9 || to == 10) ? t : 0.0f);
    }
    return 0.0f;
}

// 0x1F60E0(f12 = the angle of view in degrees, a0 = a viewport, +0x68: its camera). Behind the car
// it is 90, more at speed.
void setAngleOfView(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const int wanted = ps2x::hostSettings().fieldOfView;
    if (wanted != 90) {
        uint32_t camera = 0;
        std::memcpy(&camera, rdram + ((GPR_U32(ctx, 4) + 0x68u) & (PS2_RAM_SIZE - 4)), sizeof(camera));
        if (const float share = shareBehindCar(rdram, camera); share > 0.0f) {
            constexpr float kHalfDegree = 0.00872664626f; // half of one, in radians
            const float wider = 1.0f + (std::tan(static_cast<float>(wanted) * kHalfDegree) - 1.0f) * share;
            ctx->f[12] = std::atan(std::tan(ctx->f[12] * kHalfDegree) * wider) / kHalfDegree;
        }
    }
    g_setAngleOfView(rdram, ctx, runtime);
}
} // namespace

void installScene(PS2Runtime& runtime) {
    wrap(runtime, 0x208FA8, g_preSimulation, preSimulation);
    wrap(runtime, 0x31B888, g_renderRace, renderRace);
    wrap(runtime, 0x31BE58, g_renderFrontEnd, renderFrontEnd);
    wrap(runtime, 0x1AEF98, g_beginInstances, beginInstances);
    wrap(runtime, 0x157948, g_updateShake, updateShake);
    wrap(runtime, 0x2BCA58, g_updateDucker, updateDucker);
    wrap(runtime, 0x1F60E0, g_setAngleOfView, setAngleOfView);
}
} // namespace burnout
