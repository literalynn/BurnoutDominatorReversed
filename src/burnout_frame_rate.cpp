// Burnout Dominator at more frames a second than the console's 60 (settings.ini refresh_rate).
//
// The game steps its simulation by dt = 1 / rate (0x1E68A0) and times race steps with a governor
// (0x1E6668, FINDINGS.md E019), at 60 or 50 steps a second, half that in the front end. With a
// VBlank rate set (runtime/vblank_rate.h), the wrappers below give both that rate instead, then
// call the original function. The few places that assume 60 or 50 steps a second and change what
// the player sees get the rate too, so the game moves as it does at 60 Hz (FINDINGS.md E021); what
// changes by a fixed amount at each step is in burnout_steps.cpp (FINDINGS.md E037). The
// front end's Apt movies keep the console's pace instead (FINDINGS.md E029).
// Without a VBlank rate every wrapper only calls the original (the governor's still measures the host, and the
// camera's rate is put back to the game's 60).
#include "burnout_frame_rate.h"

#include "burnout_wrap.h"
#include "ps2_runtime_macros.h"
#include "runtime/adaptive_resolution.h"
#include "runtime/ee_scheduler.h"
#include "runtime/gs_worker.h"
#include "runtime/vblank_rate.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace burnout {
namespace {
constexpr uint32_t kPalFlag = 0x432E98;     // byte, 1 when the game runs at 50 Hz
constexpr uint32_t kCameraRate = 0x3C18C0;  // 60.0f, read by the camera only
constexpr uint32_t kStepSeconds = 0x4915BC; // dt, float
constexpr uint32_t kRateStep = 0x432F6C;    // dt as 0x1E68A0 sets it; kStepSeconds is the copy in the game state's clock
constexpr uint32_t kStepCount = 0x3C4C10;   // steps since 0x1E68A0, which sets it back to 0
constexpr uint32_t kWorldClock = 0x1D1CBC0;
constexpr uint32_t kFrameContinuation = 0x208C8C; // of startFrame: the padding after the frame function, 0x208390
constexpr uint32_t kGameState = 0x51B908;   // the state's class: 0x4C1B70 in a race, 0x4C1B38 in the front end

PS2Runtime::RecompiledFunction g_setRate = nullptr;
PS2Runtime::RecompiledFunction g_setStep = nullptr;
PS2Runtime::RecompiledFunction g_camera = nullptr;
PS2Runtime::RecompiledFunction g_powf = nullptr;
PS2Runtime::RecompiledFunction g_menuBox = nullptr;
PS2Runtime::RecompiledFunction g_vblankCount = nullptr;
PS2Runtime::RecompiledFunction g_aptStep = nullptr;
PS2Runtime::RecompiledFunction g_aptInput = nullptr;
PS2Runtime::RecompiledFunction g_aptPages = nullptr;
PS2Runtime::RecompiledFunction g_governor = nullptr;
PS2Runtime::RecompiledFunction g_frame = nullptr;

// The host's time for a frame (a VBlank's) in the races and in the front end: a mean over about ten seconds.
struct FrameCost {
    double seconds = 0.0;
    uint32_t frames = 0;
    double capacity() const { return frames >= 120 ? 1.0 / seconds : 0.0; } // frames a second; 0: not measured yet
};
FrameCost g_raceCost, g_menuCost;
uint32_t g_framesWithoutGpu = 0;

// Apt's pace (aptStep): console steps since Apt last ran, in units of 1 / (steps a second).
uint32_t g_aptElapsed = 0;
uint32_t g_rateSets = 0;      // calls of setRate
bool g_aptDue = true;         // this call of 0x2462F0 is a console step: Apt's frame and page logic run
uint32_t g_aptLastInput = 0;  // the last pad input of the calls between two console steps

// 0x1E68A0(a0 = steps a second) sets dt (0x432F6C) and the step in ms (0x432F68).
void setRate(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    float cameraRate = 60.0f; // the game's own, put back when a higher rate ends
    if (const uint32_t rate = ps2x::vblankRate()) {
        const int32_t steps = static_cast<int32_t>(int64_t(GPR_S32(ctx, 4)) * rate / consoleRate(rdram));
        SET_GPR_S32(ctx, 4, steps);
        // The camera damps its motion round(60.0 * dt * steps this frame) times: once a step at
        // any rate with this, each one 60 / rate of the console's (power below).
        cameraRate = static_cast<float>(steps);
    }
    std::memcpy(rdram + kCameraRate, &cameraRate, sizeof(cameraRate));
    ++g_rateSets;
    g_aptElapsed = 0; // counted in the old rate's steps
    g_setRate(rdram, ctx, runtime);
}

// 0x1E6668(f12 = step in ms, f13 = threshold in ms, a0 = governor) sets the race governor's step.
void setStep(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (const uint32_t rate = ps2x::vblankRate()) {
        const float scale = static_cast<float>(consoleRate(rdram)) / static_cast<float>(rate);
        ctx->f[12] *= scale;
        ctx->f[13] *= scale;
    }
    g_setStep(rdram, ctx, runtime);
}

// At 50 Hz the camera (0x169998) raises its damping per step to the power 1.2 with powf
// (0x37C5A8, called from 0x169B64 and 0x169B74). That branch runs at any VBlank rate, the
// power being 60 * dt. The flag is set only while the camera runs, and put back however it
// returns: if it returns to the scheduler before it reads the flag, that frame keeps the
// damping of one console step.
void camera(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (!ps2x::vblankRate() || rdram[kPalFlag]) {
        g_camera(rdram, ctx, runtime);
        return;
    }
    rdram[kPalFlag] = 1;
    g_camera(rdram, ctx, runtime);
    rdram[kPalFlag] = 0;
}

void power(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t returnAddress = GPR_U32(ctx, 31);
    if ((returnAddress == 0x169B6Cu || returnAddress == 0x169B7Cu) && ps2x::vblankRate()) {
        float dt = 0.0f;
        std::memcpy(&dt, rdram + kStepSeconds, sizeof(dt));
        ctx->f[13] = 60.0f * dt;
    }
    g_powf(rdram, ctx, runtime);
}

// Menu boxes (0x24A260) slide for duration * 30 frames (25 at 50 Hz), the front end's frame rate:
// the duration (float at a3) is scaled to the VBlank rate while the function runs.
void menuBox(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t rate = ps2x::vblankRate();
    if (!rate) {
        g_menuBox(rdram, ctx, runtime);
        return;
    }
    const uint32_t address = GPR_U32(ctx, 7) & (PS2_RAM_SIZE - 1) & ~3u;
    float duration = 0.0f;
    std::memcpy(&duration, rdram + address, sizeof(duration));
    const float scaled = duration * static_cast<float>(rate) / static_cast<float>(consoleRate(rdram));
    std::memcpy(rdram + address, &scaled, sizeof(scaled));
    g_menuBox(rdram, ctx, runtime);
    std::memcpy(rdram + address, &duration, sizeof(duration));
}

// At each race start (0x208390) the 64-bit clock 0x1E6C30 adds a COP0 Count wrap for every 873.8
// VBlanks (728.2 at 50 Hz) since its last call, counted by the VBlank handler 0x1B1C48 and read by
// 0x1B9F80 (a leaf): the count it returns is converted to console VBlanks. The count jumps when
// the rate changes (in the front end); that race start then adds no wrap or too many, and resets
// the governor right after.
void vblankCount(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    g_vblankCount(rdram, ctx, runtime);
    if (const uint32_t rate = ps2x::vblankRate())
        SET_GPR_U32(ctx, 2, static_cast<uint32_t>(uint64_t(GPR_U32(ctx, 2)) * consoleRate(rdram) / rate));
}

// 0x1E6728(a0 = governor, a1 = 1, a2 = 4), once a frame, says how many steps it runs in a race: a1, or up to a2 when
// the frames come late. Four steps are 1/15 s on a console and much less at a higher rate, where the race would slow
// down: a2 is scaled up to 8, what the game itself asks in its other mode (a1 = 2, a2 = 8; FINDINGS.md E019).
// The game thread's work for a frame against the VBlank period, and the GPU's time for one, give how many the host
// could draw.
void governor(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t rate = ps2x::vblankRate() ? ps2x::vblankRate() : consoleRate(rdram);
    uint32_t state = 0;
    std::memcpy(&state, rdram + kGameState, sizeof(state));
    FrameCost* const cost = state == 0x4C1B70u ? &g_raceCost : state == 0x4C1B38u ? &g_menuCost : nullptr;
    const double load = cost ? runtime->eeScheduler().frameLoad() : 0.0;
    const double gpu = ps2x::g_gpuFrameSeconds;
    // The GPU's time comes after a second; some drivers never give it.
    if (load > 0.0 && (gpu > 0.0 || ++g_framesWithoutGpu > 240)) {
        const double seconds = std::max(load / rate, gpu); // a VBlank's: the front end draws a frame every other one
        ++cost->frames;
        cost->seconds += (seconds - cost->seconds) * std::max(1.0 / cost->frames, std::max(seconds, 1.0 / rate) / 10.0);
    }
    if (ps2x::vblankRate() && GPR_S32(ctx, 6) < 8)
        SET_GPR_S32(ctx, 6, std::min<int32_t>(8, GPR_S32(ctx, 6) * rate / consoleRate(rdram)));
    const uint32_t asked = std::max(1u, GPR_U32(ctx, 5));
    g_governor(rdram, ctx, runtime);
    ps2x::setFrameSteps(GPR_U32(ctx, 2), asked);
}

// The front end and the in-game menus are Apt movies (EA's Flash player, FINDINGS.md E029). Once a
// frame, 0x2462F0(f12 = dt x steps, a0 = the Apt manager 0x1CA5370) sends the pad's presses to Apt
// (0x248208), gives Apt the elapsed milliseconds (one movie frame per 33 ms) and runs the page logic
// 0x247C88, which calls the page's ActionScript Update: on a console, one movie frame and one Update
// a front-end step. Update moves things a fixed amount a call (the ticker), so above 60 Apt runs
// only on the calls that complete a console step, given that step's time and dt; the other calls
// send the presses and give Apt no time. The presses sent between two console steps go to Apt's key
// queue, read at its next frame; the last of them is also the next console step's FEInputId.
void aptStep(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t rate = ps2x::vblankRate();
    float dt = 0.0f;
    std::memcpy(&dt, rdram + kStepSeconds, sizeof(dt));
    const long steps = dt > 0.0f ? std::lround(ctx->f[12] / dt) : 0;
    if (!rate || steps <= 0) {
        g_aptDue = true;
        g_aptStep(rdram, ctx, runtime);
        return;
    }
    const uint32_t perSecond = static_cast<uint32_t>(std::lround(1.0f / dt));
    const uint32_t consolePerSecond = (perSecond * consoleRate(rdram) + rate / 2) / rate;
    g_aptElapsed += static_cast<uint32_t>(steps) * consolePerSecond;
    const uint32_t consoleSteps = g_aptElapsed / perSecond;
    g_aptElapsed %= perSecond;
    g_aptDue = consoleSteps > 0;
    const float consoleDt = 1.0f / static_cast<float>(consolePerSecond);
    ctx->f[12] = consoleDt * static_cast<float>(consoleSteps);
    if (g_aptDue)
        std::memcpy(rdram + kStepSeconds, &consoleDt, sizeof(consoleDt)); // natives Update calls count dt
    const uint32_t rateSets = g_rateSets;
    g_aptStep(rdram, ctx, runtime);
    // A page that starts in this call can change refresh_rate (goToPage in burnout_main.cpp): dt is the new rate's then.
    if (g_rateSets == rateSets)
        std::memcpy(rdram + kStepSeconds, &dt, sizeof(dt));
}

// 0x248208(a0 = FEInputId, the word Apt's pages read the pad from) clears it, then stores the
// pressed button's id and queues it as an Apt key event.
void aptInput(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t address = GPR_U32(ctx, 4) & (PS2_RAM_SIZE - 1) & ~3u;
    g_aptInput(rdram, ctx, runtime);
    if (!ps2x::vblankRate())
        return;
    uint32_t input = 0;
    std::memcpy(&input, rdram + address, sizeof(input));
    if (!g_aptDue) {
        if (input)
            g_aptLastInput = input;
        return;
    }
    if (!input)
        std::memcpy(rdram + address, &g_aptLastInput, sizeof(g_aptLastInput));
    g_aptLastInput = 0;
}

// 0x247C88(a0 = the Apt manager) loads and changes pages and calls the page's Update: only on the
// calls that complete a console step.
void aptPages(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (g_aptDue || !ps2x::vblankRate()) {
        g_aptPages(rdram, ctx, runtime);
        return;
    }
    ctx->pc = GPR_U32(ctx, 31);
}

// The game keeps two drawing lists: a frame hands over the one before it (0x337DE8) after its own simulation, and that
// one starts once the list before it is shown. A press on the pad was seen four frames later. A console needed that
// time to draw; here the processor's part of a frame takes a quarter of it, so each frame of the running phase starts
// by handing over the last list and waiting until it is shown, and its own is next: one frame (FINDINGS E039).
// The step, a0 and ra are on the game's stack, where a save state finds them.
void continueFrame(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    static constexpr uint32_t calls[] = {
        0x336458u, // adds an entry that does nothing (0, 0): the list is over once its page flip is, not before
        0x337DE8u, // hands the list over, if the last frame drew one
        0x336240u, // waits until it is over
    };
    uint32_t saved[3]; // step, a0, ra
    uint8_t* frame = rdram + (getRegU32(ctx, 29) & (PS2_RAM_SIZE - 1));
    std::memcpy(saved, frame, sizeof(saved));
    while (saved[0] < std::size(calls)) {
        const uint32_t function = calls[saved[0]++];
        // The host's own queue makes a late frame wait: here, before the pad is read, not in the middle of the frame.
        if (GsWorker* worker = runtime->memory().gsWorker(); worker && saved[0] == std::size(calls))
            worker->waitForPresents();
        std::memcpy(frame, saved, sizeof(saved[0]));
        if (!callGuest(rdram, ctx, runtime, function, kFrameContinuation))
            return;
    }
    setArg(ctx, 29, getRegU32(ctx, 29) + 16u);
    setArg(ctx, 4, saved[1]);
    setArg(ctx, 31, saved[2]);
    ctx->pc = 0x208390u;
    g_frame(rdram, ctx, runtime);
}

void startFrame(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    uint32_t phase = 0;
    std::memcpy(&phase, rdram + 0x51B950u, sizeof(phase));
    if (phase != 5u) { // loading, or between two states
        ps2x::setFrameSteps(1u, 1u);
        g_frame(rdram, ctx, runtime);
        return;
    }
    const uint32_t saved[3] = {0u, getRegU32(ctx, 4), getRegU32(ctx, 31)};
    setArg(ctx, 29, getRegU32(ctx, 29) - 16u);
    std::memcpy(rdram + (getRegU32(ctx, 29) & (PS2_RAM_SIZE - 1)), saved, sizeof(saved));
    continueFrame(rdram, ctx, runtime);
}
} // namespace

uint32_t consoleRate(const uint8_t* rdram) {
    return rdram[kPalFlag] ? 50u : 60u;
}

// Above what the host can draw, frames come late and the governor runs more steps in some of them, eight at most:
// that costs little (FINDINGS.md E023), while a rate below it wastes frames. A small change is not worth one.
// Before the first race, a guess from the menus, whose frames are lighter. The menus themselves run one step a frame,
// so they slow down under the rate: it stays within what they draw, and at the console's 60 when that is not 120.
uint32_t unlimitedRate(double race, double menu, uint32_t current) {
    if (race <= 0.0 && menu <= 0.0)
        return 120;
    if (menu > 0.0 && menu < (current ? 110.0 : 150.0))
        return 60;
    const double wanted = std::clamp(std::min(race > 0.0 ? race * 1.25 : menu * 0.75, menu > 0.0 ? menu : 1000.0), 120.0, 1000.0);
    return std::abs(wanted - current) < current * 0.15 ? current : static_cast<uint32_t>(std::lround(wanted / 10.0)) * 10u;
}

// The world behind the menus has its own clock: dt at +0, taken when the world loads (0x316DE8), the steps run at +0x10
// and the part of one at +0x14, the steps' share in slow motion at +0x1C, the time of a step at +0x20 and the seconds,
// steps x dt (0x1E6A20), at +0x24. With the new dt it goes on from the same second. It counts from the step count at
// +0x18, +0x08 steps later: both start again with that count, or the clock stands still until the count is back there.
void rescaleWorldClock(uint8_t* rdram) {
    uint8_t* const clock = rdram + kWorldClock;
    float dt = 0.0f, seconds = 0.0f;
    int32_t share = 0;
    std::memcpy(&dt, rdram + kRateStep, sizeof(dt));
    std::memcpy(&share, clock + 0x1C, sizeof(share));
    std::memcpy(&seconds, clock + 0x24, sizeof(seconds));
    if (dt <= 0.0f || share <= 0) // no world yet
        return;
    const int32_t steps = static_cast<int32_t>(std::lround(seconds / dt)), zero = 0;
    const float stepSeconds = dt / static_cast<float>(share);
    std::memcpy(clock, &dt, sizeof(dt));
    std::memcpy(clock + 0x10, &steps, sizeof(steps));
    std::memcpy(clock + 0x14, &zero, sizeof(zero));
    std::memcpy(clock + 0x08, &zero, sizeof(zero));
    std::memcpy(clock + 0x18, rdram + kStepCount, sizeof(uint32_t));
    std::memcpy(clock + 0x20, &stepSeconds, sizeof(stepSeconds));
}

void forgetCapacity() {
    g_raceCost = g_menuCost = {};
    g_framesWithoutGpu = 0;
}

double raceCapacity() { return g_raceCost.capacity(); }
double menuCapacity() { return g_menuCost.capacity(); }

void installFrameRate(PS2Runtime& runtime) {
    wrap(runtime, 0x1E68A0, g_setRate, setRate);
    wrap(runtime, 0x1E6668, g_setStep, setStep);
    wrap(runtime, 0x169998, g_camera, camera);
    wrap(runtime, 0x37C5A8, g_powf, power);
    wrap(runtime, 0x24A260, g_menuBox, menuBox);
    wrap(runtime, 0x1B9F80, g_vblankCount, vblankCount);
    wrap(runtime, 0x2462F0, g_aptStep, aptStep);
    wrap(runtime, 0x248208, g_aptInput, aptInput);
    wrap(runtime, 0x247C88, g_aptPages, aptPages);
    wrap(runtime, 0x1E6728, g_governor, governor);
    if (runtime.hasFunction(0x208390) && !runtime.hasFunction(kFrameContinuation) &&
        runtime.registerFunction(kFrameContinuation, continueFrame))
        wrap(runtime, 0x208390, g_frame, startFrame);
}
} // namespace burnout
