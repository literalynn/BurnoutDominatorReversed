// Burnout Dominator at more frames a second than the console's 60, continued from
// burnout_frame_rate.cpp: most of the game moves by the time of a step, but some of its code changes
// a value by a fixed amount at each one (FINDINGS.md E037). At 480 steps a second a slam then gave an
// eighth of its push, a wreck stopped tumbling eight times sooner and traffic braked eight times
// harder. The wrappers below give those places the console's pace:
// - a factor or an amount read from memory is scaled while the function that reads it runs;
// - a damping of f a step becomes f^k, k being the console's rate over ours: the function still
//   multiplies by f, so the value is multiplied by f^(k - 1) before;
// - a change of a value that its code limits is limited again afterwards, k times as tight;
// - what counts steps or draws lots at each one runs on console steps only, 60 a second.
// The scheduler may stop a game function midway and resume it without its wrapper: that one call then
// does a console step's worth, and what a wrapper put in memory is put back all the same.
#include "burnout_steps.h"

#include "burnout_frame_rate.h"
#include "burnout_wrap.h"
#include "ps2_runtime_macros.h"
#include "runtime/vblank_rate.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

namespace burnout {
namespace {
constexpr uint32_t kStepCount = 0x3C4C10;    // steps, +1 each
constexpr uint32_t kFrameSteps = 0x51B944;   // the steps of this frame
constexpr uint32_t kStepSeconds = 0x4915BC; // dt, float
constexpr uint32_t kWorldStep = 0x1D1CBE0;   // the world's dt, float
constexpr uint32_t kGameClass = 0x4C1B70;    // the race's kind, by its class
constexpr uint32_t kDecision50Hz = 0x43E7CE; // byte: the traffic decides every 5 steps instead of 6

// A car or another body: its type, whether it is wrecked, its velocity (x, y, z, then the speed), its
// angular momentum, whether it touches another body or the ground, its mass, its wheels.
constexpr uint32_t kType = 0x205;
constexpr uint32_t kWrecked = 0x1FF;
constexpr uint32_t kVelocity = 0xA0;
constexpr uint32_t kSpeed = 0xAC;
constexpr uint32_t kSpin = 0xD0;
constexpr uint32_t kMatrix = 0x1F4; // pointer
constexpr uint32_t kContact = 0x200;
constexpr uint32_t kMass = 0x1E0;
constexpr uint32_t kWheelCount = 0x10BA;
constexpr uint32_t kWheelSpin = 0x5BC;    // + 0xC0 a wheel
constexpr uint32_t kWheelTouches = 0x614; // byte, + 0xC0 a wheel
constexpr uint32_t kDamage = 0xA08;       // pointer; + 0x6FC: a byte a wheel, 3 when it is lost

template <typename T>
T read(const uint8_t* rdram, uint32_t address) {
    T value{};
    std::memcpy(&value, rdram + (address & (PS2_RAM_SIZE - sizeof(T))), sizeof(value));
    return value;
}

template <typename T>
void write(uint8_t* rdram, uint32_t address, T value) {
    std::memcpy(rdram + (address & (PS2_RAM_SIZE - sizeof(T))), &value, sizeof(value));
}

void scale(uint8_t* rdram, uint32_t address, float factor, uint32_t count = 1) {
    for (uint32_t i = 0; i < count; ++i)
        write(rdram, address + 4 * i, read<float>(rdram, address + 4 * i) * factor);
}

// A value of the game that is another one while one of its functions runs.
template <typename T>
class During {
public:
    During(uint8_t* rdram, uint32_t address, T value) : m_rdram(rdram), m_address(address), m_own(read<T>(rdram, address)) {
        write(rdram, address, value);
    }
    ~During() { write(m_rdram, m_address, m_own); }
    During(const During&) = delete;
    During& operator=(const During&) = delete;

private:
    uint8_t* m_rdram;
    uint32_t m_address;
    T m_own;
};

During<float> scaled(uint8_t* rdram, uint32_t address, float factor) {
    return {rdram, address, read<float>(rdram, address) * factor};
}

// The console's step rate over ours, 1 without a VBlank rate.
float pace(const uint8_t* rdram) {
    const uint32_t rate = ps2x::vblankRate();
    return rate ? static_cast<float>(consoleRate(rdram)) / static_cast<float>(rate) : 1.0f;
}

// Whether one of the console's steps ended in the last `steps` of ours.
bool consoleStepIn(const uint8_t* rdram, int32_t steps) {
    const int64_t rate = ps2x::vblankRate();
    const int64_t console = consoleRate(rdram), now = read<int32_t>(rdram, kStepCount);
    return !rate || now * console / rate != (now - steps) * console / rate;
}
bool consoleStep(const uint8_t* rdram) { return consoleStepIn(rdram, 1); }
bool consoleFrame(const uint8_t* rdram) {
    const int32_t steps = read<int32_t>(rdram, kFrameSteps);
    return steps <= 0 || consoleStepIn(rdram, steps); // a frame without a step: the count stands still
}

// The exponent of a damping before the game's own (see above).
float decay(float factor, float k) { return std::pow(factor, k - 1.0f); }

// A value that may leave `last` by `away` a console step, away from zero, and come back by `back`.
float limited(float value, float last, float away, float back, float k) {
    const float up = last > 0.0f ? away : back, down = last > 0.0f ? back : away;
    return std::clamp(value, last - down * k, last + up * k);
}

using Function = PS2Runtime::RecompiledFunction;

// Runs the original on the console's steps, or frames, only.
template <Function& original, bool (*due)(const uint8_t*)>
void onlyWhen(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (due(rdram))
        original(rdram, ctx, runtime);
    else
        ctx->pc = GPR_U32(ctx, 31);
}

// Runs the original with the float at a0 + offset, or at a fixed address, k times as large.
template <Function& original, uint32_t offset>
void scaledField(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto field = scaled(rdram, GPR_U32(ctx, 4) + offset, pace(rdram));
    original(rdram, ctx, runtime);
}
template <Function& original, uint32_t address>
void scaledGlobal(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto global = scaled(rdram, address, pace(rdram));
    original(rdram, ctx, runtime);
}

// ---- Traffic ----

Function g_trafficDecides = nullptr, g_trafficAdvance = nullptr, g_trafficSpeed = nullptr, g_trafficBody = nullptr;

// Steps between two decisions of the traffic: the console's, and as long at our rate.
struct Decisions {
    int32_t console, ours;
};
Decisions decisions(const uint8_t* rdram, float k) {
    const int32_t console = read<uint32_t>(rdram, kGameClass) == 0x4C3950u ? 1 : rdram[kDecision50Hz] ? 5 : 6;
    return {console, std::max<int32_t>(1, std::lround(console / k))};
}

// 0x30F7E8() says whether the traffic decides at this step (its speeds, lanes, junctions and signals):
// every sixth since the race began.
void trafficDecides(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (!ps2x::vblankRate()) {
        g_trafficDecides(rdram, ctx, runtime);
        return;
    }
    const int32_t since = read<int32_t>(rdram, kStepCount) - read<int32_t>(rdram, 0x1D1CBD8) - read<int32_t>(rdram, 0x1D1CBCC);
    SET_GPR_U32(ctx, 2, since % decisions(rdram, pace(rdram)).ours == 0 ? 1u : 0u);
    ctx->pc = GPR_U32(ctx, 31);
}

// 0x308FF0(f12 = the seconds between two decisions, six times the world's dt; a0 = a vehicle) moves its
// place in its lane, at each decision.
void trafficAdvance(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const Decisions every = decisions(rdram, pace(rdram));
    ctx->f[12] *= static_cast<float>(every.ours) / static_cast<float>(every.console);
    g_trafficAdvance(rdram, ctx, runtime);
}

// 0x309FC0(a0 = a vehicle) adds the change of speed decided, +0x14, to its speed, +0x28, at each step
// between two decisions: five times on the console.
void trafficSpeed(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const Decisions every = decisions(rdram, pace(rdram));
    if (every.ours > every.console) {
        const uint32_t vehicle = GPR_U32(ctx, 4);
        const float share = static_cast<float>(every.console - 1) / static_cast<float>(every.ours - 1);
        write(rdram, vehicle + 0x28, read<float>(rdram, vehicle + 0x28) - read<float>(rdram, vehicle + 0x14) * (1.0f - share));
    }
    g_trafficSpeed(rdram, ctx, runtime);
}

// 0x314790(a0 = a traffic car) steers it towards a point ahead, as far as it goes in 10 steps of
// 1 / 60 s or more, by at most 0.01 a step (0.03 back), then leans it: +0xB4 to the side, by its turn in
// this step, and +0xBC forward, by its change of speed.
void trafficBody(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    constexpr uint32_t kLookAhead = 0x134, kSteering = 0x140, kRoll = 0xB4, kPitch = 0xBC, kRollGain = 0x164, kPitchGain = 0x168;
    const float k = pace(rdram);
    if (k == 1.0f) {
        g_trafficBody(rdram, ctx, runtime);
        return;
    }
    const uint32_t car = GPR_U32(ctx, 4), returnAddress = GPR_U32(ctx, 31);
    const float roll = std::pow(0.9f, k), pitch = std::pow(0.95f, k), steering = read<float>(rdram, car + kSteering);
    if (!(read<uint8_t>(rdram, car + 0x188) & 4)) {
        scale(rdram, car + kRoll, roll / 0.9f);
        scale(rdram, car + kPitch, pitch / 0.95f);
    }
    const auto lookAhead = scaled(rdram, car + kLookAhead, k);
    const auto rollGain = scaled(rdram, car + kRollGain, (1.0f - roll) / (0.1f * k)); // its turn is k times as small
    const auto pitchGain = scaled(rdram, car + kPitchGain, (1.0f - pitch) / 0.05f);
    g_trafficBody(rdram, ctx, runtime);
    if (ctx->pc == returnAddress)
        write(rdram, car + kSteering, limited(read<float>(rdram, car + kSteering), steering, 0.01f, 0.03f, k));
}

// ---- The rivals ----

Function g_farRival = nullptr, g_rivalSteering = nullptr, g_offTrack = nullptr, g_underRoad = nullptr;

// 0x2CDDA8(a0 = a rival far from the player) counts its steps in one section of the track (byte +0x3650):
// after 120 it is put back on the road. It turns by 0x1EB4924 degrees a step at most.
void farRival(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t count = GPR_U32(ctx, 4) + 0x3650;
    if (const uint8_t steps = read<uint8_t>(rdram, count); steps && !consoleStep(rdram))
        write<uint8_t>(rdram, count, steps - 1);
    const auto turn = scaled(rdram, 0x1EB4924, pace(rdram));
    g_farRival(rdram, ctx, runtime);
}

// 0x2D0070(a0 = a rival's driver) gives the angle it steers by, +0x730, within 2.4 degrees of the last,
// +0x73C, or 8.1 on the way back.
void rivalSteering(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t driver = GPR_U32(ctx, 4), returnAddress = GPR_U32(ctx, 31);
    const float last = read<float>(rdram, driver + 0x73C);
    g_rivalSteering(rdram, ctx, runtime);
    if (ps2x::vblankRate() && ctx->pc == returnAddress) {
        const float angle = limited(read<float>(rdram, driver + 0x730), last, 2.4f, 8.1f, pace(rdram));
        write(rdram, driver + 0x730, angle);
        write(rdram, driver + 0x73C, angle);
    }
}

// 0x2FE070(a0 = a car) counts its steps off the track (+0x2CF8) over the race: a rival is put back after 200.
void offTrack(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t count = GPR_U32(ctx, 4) + 0x2CF8;
    const int32_t steps = read<int32_t>(rdram, count);
    g_offTrack(rdram, ctx, runtime);
    if (!consoleStep(rdram))
        write(rdram, count, steps);
}

// 0x2CF008(a0 = a car) counts its steps in a row far under the road (+0x3644): put back after 60.
void underRoad(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t count = GPR_U32(ctx, 4) + 0x3644;
    if (const int32_t steps = read<int32_t>(rdram, count); steps > 0 && !consoleStep(rdram))
        write(rdram, count, steps - 1);
    g_underRoad(rdram, ctx, runtime);
}

// ---- Cars that drive ----

Function g_armPush = nullptr, g_push = nullptr, g_drive = nullptr, g_engine = nullptr, g_wheelForces = nullptr;

// The push of a slam or a shunt: 0x266C30(a0 = the car hit, a1 = its direction, f12 = its force,
// f14 = share) stores it. At each step 0x27D160(a0 = the car) pushes by that share of the force, which
// it takes off it, until 30000 are left; a shunt then starts again as a braking. The car moves by force
// x dt: with a share of 1 - (1 - share)^k the force lasts as long as on the console, and the direction
// makes up for the rest.
constexpr uint32_t kPushDirection = 0x14B0, kPushForce = 0x14D4, kBrakeForce = 0x14D8, kPushShare = 0x14DC;
constexpr uint32_t kBrakeNext = 0x14FA; // byte
constexpr float kPushEnd = 30000.0f;

float pushStrength(float share, float k) {
    const float ours = 1.0f - std::pow(1.0f - share, k);
    return ours * (1.0f - share) / (k * share * (1.0f - ours));
}

void armPush(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const float share = ctx->f[14];
    if (ps2x::vblankRate() && share > 0.0f && share < 1.0f) {
        float direction[4];
        std::memcpy(direction, &ctx->r[5], sizeof(direction));
        for (int i = 0; i < 3; ++i)
            direction[i] *= pushStrength(share, pace(rdram));
        std::memcpy(&ctx->r[5], direction, sizeof(direction));
    }
    g_armPush(rdram, ctx, runtime);
}

void push(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t car = GPR_U32(ctx, 4);
    const float share = read<float>(rdram, car + kPushShare), k = pace(rdram);
    if (k != 1.0f && share > 0.0f && share < 1.0f) {
        float force = read<float>(rdram, car + kPushForce);
        if (force <= kPushEnd && rdram[(car + kBrakeNext) & (PS2_RAM_SIZE - 1)] && read<float>(rdram, car + kBrakeForce) > kPushEnd) {
            force = read<float>(rdram, car + kBrakeForce);
            const uint32_t forward = read<uint32_t>(rdram, car + kMatrix) + 0x20;
            for (uint32_t i = 0; i < 4; ++i)
                write(rdram, car + kPushDirection + 4 * i, -read<float>(rdram, forward + 4 * i) * pushStrength(share, k));
            write<uint8_t>(rdram, car + kBrakeNext, 0);
            write(rdram, read<uint32_t>(rdram, car + 0x1500) + 0x2924, -1.0f);
        }
        // The game takes its share off: what is left is then (1 - share)^k of the force.
        if (force > kPushEnd)
            write(rdram, car + kPushForce, force * decay(1.0f - share, k));
    }
    g_push(rdram, ctx, runtime);
}

// 0x27D748(a0 = a car) drives it: its steering, +0x1394, stays within +0x1308 of the last step's, +0x13B4.
void drive(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (ps2x::vblankRate()) {
        const uint32_t car = GPR_U32(ctx, 4);
        const float last = read<float>(rdram, car + 0x13B4), most = std::fabs(read<float>(rdram, car + 0x1308));
        write(rdram, car + 0x1394, limited(read<float>(rdram, car + 0x1394), last, most, most, pace(rdram)));
    }
    g_drive(rdram, ctx, runtime);
}

// 0x282DA8(a0 = an engine, a1 = whether it boosts) moves its revs, +0x5C in rad/s, towards the wheels':
// by 15 a step at most (45 with boost, 22.5 or 45 in neutral, by the target at +0x38), 8 down (9.6 or
// 16), and 20 down at the limiter.
void engine(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t motor = GPR_U32(ctx, 4), returnAddress = GPR_U32(ctx, 31);
    const bool boost = GPR_U64(ctx, 5) != 0;
    const float last = read<float>(rdram, motor + 0x5C);
    g_engine(rdram, ctx, runtime);
    const float k = pace(rdram);
    if (k == 1.0f || ctx->pc != returnAddress)
        return;
    const bool neutral = read<int32_t>(rdram, motor + 0x74) == 0, slow = read<float>(rdram, motor + 0x38) < 6000.0f;
    const float up = neutral ? (slow ? 22.5f : 45.0f) : boost ? 45.0f : 15.0f;
    const float change = read<float>(rdram, motor + 0x5C) - last;
    const float down = change < -16.5f ? 20.0f : neutral ? (slow ? 9.6f : 16.0f) : 8.0f;
    write(rdram, motor + 0x5C, last + std::clamp(change, -down * k, up * k));
}

// 0x265960(a0 = a car): at low speed it takes the share +0x1338 x (+0x1334 - its steering, +0x1394) of its turn away at
// each step, while the tyres add to it: ours leaves the same steady turn.
// shortcut: takes the tyres' turn as constant, so half steering under 10 m/s turns up to 20% faster at 480; model the tyres if felt.
void wheelForces(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t car = GPR_U32(ctx, 4);
    const float share = read<float>(rdram, car + 0x1338), k = pace(rdram);
    const float taken = share * (read<float>(rdram, car + 0x1334) - std::fabs(read<float>(rdram, car + 0x1394)));
    const During<float> ours(rdram, car + 0x1338, k == 1.0f ? share : share * k / (1.0f - taken + k * taken));
    g_wheelForces(rdram, ctx, runtime);
}

// ---- Wrecks, props and loose parts ----

Function g_aftertouch = nullptr, g_wreckMoves = nullptr, g_partWear = nullptr, g_touch = nullptr, g_wreckWheels = nullptr;
Function g_part = nullptr, g_pileUp = nullptr, g_pileUpGrip = nullptr;

// 0x27EAB0(a0 = a wreck) lets the stick move it, +0x137C times as much at each step.
constexpr uint32_t kAftertouch = 0x137C;
// 0x290178 wears the parts of a wreck by its spin, times this, at each step: they come loose, then off.
constexpr uint32_t kPartWear = 0x432F9C;

// 0x284630 moves a wreck, in two halves of a step in Crash mode: with no wheel on the ground (byte +0x10B8) it damps
// the spin by 0.98, or the velocity when another body holds it, and counts the steps at rest (byte
// +0x12D4): after 30 the wreck stays where it is. It then calls 0x2842E0(a0 = the wreck), only called there.
void wreckMoves(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const float k = pace(rdram);
    if (k != 1.0f) {
        const uint32_t car = GPR_U32(ctx, 4), rest = car + 0x12D4;
        if (read<uint8_t>(rdram, car + 0x10B8)) {
            if (read<uint8_t>(rdram, car + kContact))
                scale(rdram, car + kVelocity, decay(0.98f, k), 4);
            else
                scale(rdram, car + kSpin, decay(0.98f, k), 3);
        }
        if (const int8_t steps = read<int8_t>(rdram, rest); steps > 0 && !consoleStep(rdram))
            write<int8_t>(rdram, rest, steps - 1);
    }
    g_wreckMoves(rdram, ctx, runtime);
}

// 0x25D048(a0 = a body, a2 = the velocity of the point that touches, a3 = the normal there) gives the force of a
// contact. Its callers slow the body down at each step of the contact.
// 0x25C250, the ground, after the call: a prop by 0.7 and 0.95, a loose part by 0.9 and 0.95, a wreck of the traffic by
// 0.875, unless the point slides fast for the weight, and the spin by 0.95; and the spin of any that lies flat and slow
// by 0.95.
// 0x27C508 and 0x2802D8, a wall and a car that drives, before the call: by up to 3% when the nose points into the wall
// (f21 = the cosine), and a rival by 0.99.
void touch(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const float k = pace(rdram);
    const uint32_t body = GPR_U32(ctx, 4), returnAddress = GPR_U32(ctx, 31);
    if (k != 1.0f && (returnAddress == 0x27CCD8u || returnAddress == 0x280730u)) {
        float velocity = 1.0f - std::max(ctx->f[21] - 0.707f, 0.0f) * 0.1f;
        if (read<uint32_t>(rdram, read<uint32_t>(rdram, body + 0x1500) + 0x2D78) && !read<uint8_t>(rdram, body + 0x14F6))
            velocity *= 0.99f;
        scale(rdram, body + kVelocity, decay(velocity, k), 4);
    } else if (k != 1.0f && returnAddress == 0x25C3C0u) {
        float point[4], ground[4], slide = 0.0f;
        std::memcpy(point, &ctx->r[6], sizeof(point));
        std::memcpy(ground, &ctx->r[7], sizeof(ground));
        const float into = point[0] * ground[0] + point[1] * ground[1] + point[2] * ground[2];
        for (uint32_t i = 0; i < 3; ++i)
            slide += (point[i] - into * ground[i]) * (point[i] - into * ground[i]);
        const uint8_t type = read<uint8_t>(rdram, body + kType);
        const float speed = read<float>(rdram, body + kSpeed);
        const bool prop = type == 7, part = type == 8, car = type >= 1 && type <= 3;
        float velocity = prop || part ? 0.95f : 1.0f, spin = velocity;
        if (!car && 0.6f * read<float>(rdram, body + kMass) * std::sqrt(slide) <= 1200.0f)
            velocity *= prop ? 0.7f : part ? 0.9f : 0.875f;
        if (speed < 5.0f) {
            const uint32_t normal = body + 0x160, axes = read<uint32_t>(rdram, body + kMatrix);
            for (uint32_t axis = 0; axis < 3; ++axis) {
                float cosine = 0.0f;
                for (uint32_t i = 0; i < 3; ++i)
                    cosine += read<float>(rdram, normal + 4 * i) * read<float>(rdram, axes + 0x10 * axis + 4 * i);
                if (std::fabs(cosine) > 0.966f) {
                    spin *= 0.95f;
                    break;
                }
            }
        }
        if (velocity != 1.0f)
            scale(rdram, body + kVelocity, decay(velocity, k), 4);
        if (spin != 1.0f)
            scale(rdram, body + kSpin, decay(spin, k), 3);
    }
    g_touch(rdram, ctx, runtime);
}

// 0x285830(f12 = dt, a0 = a car) turns its wheels: a wreck's slow down by 0.99 a step, and by 0.8 more on
// the ground. In a pile-up (byte +0x10BC) 0x287A00 has just set the spin of its sound wheels on the ground.
void wreckWheels(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const float k = pace(rdram);
    const uint32_t car = GPR_U32(ctx, 4);
    const uint8_t type = read<uint8_t>(rdram, car + kType);
    if (k != 1.0f && (read<uint8_t>(rdram, car + kWrecked) || !((type >= 1 && type <= 3) || type == 6))) {
        const int32_t wheels = read<int8_t>(rdram, car + kWheelCount);
        const uint32_t damage = read<uint32_t>(rdram, car + kDamage);
        const bool pileUp = read<uint8_t>(rdram, car + 0x10BC) != 0;
        for (int32_t i = 0; i < wheels; ++i) {
            const uint8_t state = read<uint8_t>(rdram, damage + 0x6FC + i);
            const bool ground = read<uint8_t>(rdram, car + kWheelTouches + 0xC0 * i) != 0;
            if (state != 3 && !(pileUp && ground && state == 0))
                scale(rdram, car + kWheelSpin + 0xC0 * i, decay(ground ? 0.99f * 0.8f : 0.99f, k));
        }
    }
    g_wreckWheels(rdram, ctx, runtime);
}

// 0x2569D8(f12 = dt, a0 = a part come off a car) moves it: in the air its spin loses 2% a step.
void part(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t body = GPR_U32(ctx, 4);
    const auto byte = [&](uint32_t offset) { return read<uint8_t>(rdram, body + offset); };
    const float k = pace(rdram);
    if (k != 1.0f && !byte(0x471) && byte(0x206) != 0xFF && !byte(0x1FD) && byte(0x2CA) && !byte(kContact) && !byte(0x201))
        scale(rdram, body + kSpin, decay(0.98f, k), 4);
    g_part(rdram, ctx, runtime);
}

// 0x261668 drives a wrecked car at the ones already there (byte +0x10BC is 1): it steers, +0x10B4, by
// 0x3C6208 or 0x3C620C degrees a step or comes back by 0.95, and gains up to 0.5 m/s a step.
void pileUp(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const float k = pace(rdram);
    const uint32_t car = GPR_U32(ctx, 6), returnAddress = GPR_U32(ctx, 31);
    if (k == 1.0f || read<uint8_t>(rdram, car + 0x10BC) != 1) {
        g_pileUp(rdram, ctx, runtime);
        return;
    }
    const float steering = read<float>(rdram, car + 0x10B4), speed = read<float>(rdram, car + kSpeed);
    const auto fast = scaled(rdram, 0x3C6208, k), slow = scaled(rdram, 0x3C620C, k);
    g_pileUp(rdram, ctx, runtime);
    if (ctx->pc != returnAddress)
        return;
    if (std::fabs(read<float>(rdram, car + 0x10B4) - steering * 0.95f) <= std::fabs(steering) * 1e-5f)
        write(rdram, car + 0x10B4, steering * std::pow(0.95f, k));
    if (const float now = read<float>(rdram, car + kSpeed); now > speed && now - speed <= 0.6f)
        scale(rdram, car + kVelocity, (speed + (now - speed) * k) / now, 4);
}

// 0x287A00(a0 = the same car) divides the grip of its tyres by 60 x the world's dt: for 50 steps a second
// on the console, and to be the same at any rate, it is that of a console step.
void pileUpGrip(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto step = scaled(rdram, kWorldStep, 1.0f / pace(rdram));
    g_pileUpGrip(rdram, ctx, runtime);
}

// ---- Smoke, sparks and debris ----

Function g_nearWreckSparks = nullptr, g_roadside = nullptr, g_slideEffects = nullptr, g_slideEffects2 = nullptr, g_slideSmoke = nullptr,
         g_slideSparks = nullptr, g_emit = nullptr;
constexpr uint32_t kParticleStep = 0x23664; // the particles' copy of the world's dt

// 0x2E3DE0(a0 = the particles) gives a car close to its end 120 to 210 sparks a second: so many times the
// dt, cut to a whole number, so none above 210 steps a second.
void nearWreckSparks(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (!consoleStep(rdram)) {
        ctx->pc = GPR_U32(ctx, 31);
        return;
    }
    const auto step = scaled(rdram, GPR_U32(ctx, 4) + kParticleStep, 1.0f / pace(rdram));
    g_nearWreckSparks(rdram, ctx, runtime);
}

// 0x2EB428 and 0x2EC498(a0 = the particles) draw what a wreck or another body that slides leaves behind. How thick the
// smoke is comes from the way slid in a step, 0.1 m for the most and none under 5 mm: that of a console step. The two
// functions they give the amounts to have the real dt back.
template <Function& original>
void slideEffects(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto step = scaled(rdram, GPR_U32(ctx, 4) + kParticleStep, 1.0f / pace(rdram));
    original(rdram, ctx, runtime);
}

// 0x2EE0D0(a0 = the particles) gives sparks, so many a second.
void slideSparks(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t returnAddress = GPR_U32(ctx, 31);
    const bool slides = returnAddress == 0x2EC1ECu || returnAddress == 0x2ECE3Cu;
    const auto step = scaled(rdram, GPR_U32(ctx, 4) + kParticleStep, slides ? pace(rdram) : 1.0f);
    g_slideSparks(rdram, ctx, runtime);
}

// 0x2E6660(f12 = metres moved, a0 = the particles) leaves smoke and debris along them: 0.3 m a step for what slides.
void slideSmoke(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    float k = 1.0f;
    switch (GPR_U32(ctx, 31)) {
    case 0x2EB96C: case 0x2EBD2C: case 0x2EC0C0: case 0x2EC114:
    case 0x2EC910: case 0x2ECC6C: case 0x2ECD70:
        k = pace(rdram);
    }
    ctx->f[12] *= k;
    const auto step = scaled(rdram, GPR_U32(ctx, 4) + kParticleStep, k);
    g_slideSmoke(rdram, ctx, runtime);
}

// 0x2E6DB8 emits particles: at each step, at least one, for the scene behind the menus (0x2DE2F0).
void emit(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    if (GPR_U32(ctx, 31) == 0x2DE388u && !consoleStep(rdram))
        ctx->pc = 0x2DE388u;
    else
        g_emit(rdram, ctx, runtime);
}

// ---- Sounds, updated once a frame ----

// Their timers count one step a frame: the steps of this frame above the console's rate.
float frameSteps(const uint8_t* rdram) {
    return ps2x::vblankRate() ? static_cast<float>(std::max(read<int32_t>(rdram, kFrameSteps), 1)) : 1.0f;
}

Function g_trafficSounds = nullptr, g_hitTrafficSounds = nullptr, g_screech = nullptr, g_scrape = nullptr, g_scrapes = nullptr, g_airWind = nullptr,
         g_roadWind = nullptr, g_turbo = nullptr, g_gearWobble = nullptr, g_airEngine = nullptr, g_flashSound = nullptr;

// 0x2C0370(a0 = the scrape of a car along a wall) raises its volume, +0x34, by 0.33 for each step of contact;
// 0x2BA860 lowers it by 0.17 a frame.
void scrapes(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t volume = GPR_U32(ctx, 4) + 0x34;
    const float last = read<float>(rdram, volume);
    g_scrapes(rdram, ctx, runtime);
    write(rdram, volume, std::min(read<float>(rdram, volume), last + 0.33f * pace(rdram)));
}

// 0x2B5538 makes the revs tremble after a gear change, by the sine of the step count, for a time counted by the
// world's dt.
void gearWobble(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t rate = ps2x::vblankRate();
    const int64_t count = read<int32_t>(rdram, kStepCount);
    const During<int32_t> steps(rdram, kStepCount, static_cast<int32_t>(rate ? count * consoleRate(rdram) / rate : count));
    const auto step = scaled(rdram, kWorldStep, frameSteps(rdram));
    g_gearWobble(rdram, ctx, runtime);
}

// 0x2B5730(a0 = an engine's sound) lets it fade in a jump of a quarter of a second (byte +0x6EA1), counted by dt.
void airEngine(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t sound = GPR_U32(ctx, 4);
    const float k = pace(rdram) * frameSteps(rdram);
    if (k < 1.0f && read<uint8_t>(rdram, sound + 0x6EA1)) {
        scale(rdram, sound + 0x6E84, decay(0.9f, k));
        scale(rdram, sound + 0x6EA4, decay(0.9f, k));
        scale(rdram, sound + 0x6EA8, decay(0.99f, k));
    }
    const auto step = scaled(rdram, kStepSeconds, frameSteps(rdram));
    g_airEngine(rdram, ctx, runtime);
}

// 0x2C0558(a0 = a one-off sound) counts down the frames before it may play again (byte +0x28), 15. The sound of a
// flash of the screen is asked for at every frame of its first eighth of a second.
void flashSound(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t wait = GPR_U32(ctx, 4) + 0x28;
    if (const uint8_t frames = read<uint8_t>(rdram, wait); frames && !consoleFrame(rdram))
        write<uint8_t>(rdram, wait, frames + 1);
    g_flashSound(rdram, ctx, runtime);
}

// ---- The picture ----

Function g_viewLight = nullptr, g_keepGlow = nullptr, g_addGlow = nullptr;

// 0x149038(a0 = the light of the views, a1 = a player) brings a view's brightness and glow, +0x20 to +0x28, nearer to
// those of its part of the track at each step: by 0.6 of the way at first (+0x3C is 1), then by 0.03 (2). A cut of the
// camera gives them at once (0).
void viewLight(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t view = GPR_U32(ctx, 4) + GPR_U32(ctx, 5) * 0x70;
    const float last[3] = {read<float>(rdram, view + 0x20), read<float>(rdram, view + 0x24), read<float>(rdram, view + 0x28)};
    const float k = pace(rdram);
    g_viewLight(rdram, ctx, runtime);
    const uint32_t mode = read<uint32_t>(rdram, view + 0x3C);
    if (k == 1.0f || (mode != 1 && mode != 2))
        return;
    const float way = mode == 1 ? 0.6f : 0.03f, share = (1.0f - std::pow(1.0f - way, k)) / way;
    for (uint32_t i = 0; i < 3; ++i)
        write(rdram, view + 0x20 + 4 * i, last[i] + (read<float>(rdram, view + 0x20 + 4 * i) - last[i]) * share);
}

// Above 100 mph lights leave trails. 0x1AD968(a0 = the glow's values, a1 and a2 = the picture's size, a3 and t0 = its
// place, t1 and t2 = the page and the width of the new glow's buffer, t3 = paused, stack: a cut) adds to the new glow
// what is left of the one kept from the picture before, +0x8 x 118 of its 128 parts, and keeps the sum; 0x1ADBD8, with
// the same arguments but for the last two, adds it to the picture. For trails as long as the console's, the sum is kept
// at the console's rate only. In the pictures between, the kept glow is added to the new one in the new one's buffer,
// and that goes to the picture: the packets made by the two functions, with their buffers exchanged. The filtered copy
// moves the new glow half a texel to the right and down on its way to the kept one; here both move it on their way to
// the picture, so the kept one, already moved, goes half a texel the other way first.
bool g_glowKept = true;
constexpr uint32_t kPacket = 0x432B48;    // pointer: where the packet goes on, in the scratchpad
constexpr uint32_t kGlowBlock = 0x43ECE0; // the kept glow's buffer, 192 pixels wide
constexpr uint64_t kGlowTexture = 0x6A8000000ull; // TEX0: 32 bits, 1024x1024, times the vertex colour

// REGION_CLAMP to the glow, a quarter of the picture's size, at (x, y).
uint64_t glowClamp(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
    return 10u | uint64_t(x) << 4 | uint64_t(x + width / 4 - 1) << 14 | uint64_t(y) << 24 | uint64_t(y + height / 4 - 1) << 34;
}

void keepGlow(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t values = GPR_U32(ctx, 4), width = GPR_U32(ctx, 5), height = GPR_U32(ctx, 6), x = GPR_U32(ctx, 7), y = GPR_U32(ctx, 8);
    const uint64_t page = GPR_U32(ctx, 9), pages = GPR_U32(ctx, 10), left = static_cast<uint32_t>(read<float>(rdram, values + 8) * 118.0f);
    const bool cut = READ8(GPR_U32(ctx, 29)) != 0, paused = GPR_U64(ctx, 11) != 0;
    const uint32_t packet = read<uint32_t>(rdram, kPacket), end = GPR_U32(ctx, 31);
    g_keepGlow(rdram, ctx, runtime);
    g_glowKept = cut || paused || !read<uint8_t>(rdram, values + 0xC) || !left || ctx->pc != end || consoleFrame(rdram);
    if (g_glowKept)
        return;
    WRITE64(packet + 0x10, page | pages << 16 | 0xFFull << 56);                                         // FRAME
    WRITE64(packet + 0x20, read<uint32_t>(rdram, kGlowBlock) | 3u << 14 | kGlowTexture);                // TEX0
    WRITE64(packet + 0x30, glowClamp(x / 4, y / 4, width, height));                                     // CLAMP
    WRITE64(packet + 0x60, 0x8000000068ull);                                                            // ALPHA: Cs + Cd
    WRITE64(packet + 0x70, left | left << 8 | left << 16 | 0x3F80000000000000ull);                      // RGBAQ
    for (uint32_t vertex = packet + 0x90; vertex < read<uint32_t>(rdram, kPacket); vertex += 0x10) { // UV, then XYZ2
        const uint64_t from = READ64(vertex);
        WRITE64(vertex, READ64(vertex + 8) + (16u | 16u << 16));
        WRITE64(vertex + 8, from);
    }
}

void addGlow(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t width = GPR_U32(ctx, 5), height = GPR_U32(ctx, 6), x = GPR_U32(ctx, 7), y = GPR_U32(ctx, 8);
    const uint64_t page = GPR_U32(ctx, 9), pages = GPR_U32(ctx, 10);
    const uint32_t packet = read<uint32_t>(rdram, kPacket), end = GPR_U32(ctx, 31);
    g_addGlow(rdram, ctx, runtime);
    if (std::exchange(g_glowKept, true) || ctx->pc != end)
        return;
    WRITE64(packet + 0x20, page << 5 | pages << 14 | kGlowTexture);  // TEX0
    WRITE64(packet + 0x40, glowClamp(0, 0, width, height));          // CLAMP
    for (uint32_t vertex = packet + 0x90; vertex < read<uint32_t>(rdram, kPacket); vertex += 0x10)
        WRITE64(vertex, READ64(vertex) - ((x * 4 + 8) | (y * 4 + 8) << 16)); // UV
}
} // namespace

void installSteps(PS2Runtime& runtime) {
    wrap(runtime, 0x30F7E8, g_trafficDecides, trafficDecides);
    wrap(runtime, 0x308FF0, g_trafficAdvance, trafficAdvance);
    wrap(runtime, 0x309FC0, g_trafficSpeed, trafficSpeed);
    wrap(runtime, 0x314790, g_trafficBody, trafficBody);

    wrap(runtime, 0x2CDDA8, g_farRival, farRival);
    wrap(runtime, 0x2D0070, g_rivalSteering, rivalSteering);
    wrap(runtime, 0x2FE070, g_offTrack, offTrack);
    wrap(runtime, 0x2CF008, g_underRoad, underRoad);

    wrap(runtime, 0x266C30, g_armPush, armPush);
    wrap(runtime, 0x27D160, g_push, push);
    wrap(runtime, 0x27D748, g_drive, drive);
    wrap(runtime, 0x282DA8, g_engine, engine);
    wrap(runtime, 0x265960, g_wheelForces, wheelForces);

    wrap(runtime, 0x27EAB0, g_aftertouch, scaledField<g_aftertouch, kAftertouch>);
    wrap(runtime, 0x2842E0, g_wreckMoves, wreckMoves);
    wrap(runtime, 0x290178, g_partWear, scaledGlobal<g_partWear, kPartWear>);
    wrap(runtime, 0x25D048, g_touch, touch);
    wrap(runtime, 0x285830, g_wreckWheels, wreckWheels);
    wrap(runtime, 0x2569D8, g_part, part);
    wrap(runtime, 0x261668, g_pileUp, pileUp);
    wrap(runtime, 0x287A00, g_pileUpGrip, pileUpGrip);

    wrap(runtime, 0x2E3DE0, g_nearWreckSparks, nearWreckSparks);
    wrap(runtime, 0x1C3600, g_roadside, onlyWhen<g_roadside, consoleStep>); // dust and debris at the roadside
    wrap(runtime, 0x2EB428, g_slideEffects, slideEffects<g_slideEffects>);
    wrap(runtime, 0x2EC498, g_slideEffects2, slideEffects<g_slideEffects2>);
    wrap(runtime, 0x2E6660, g_slideSmoke, slideSmoke);
    wrap(runtime, 0x2EE0D0, g_slideSparks, slideSparks);
    wrap(runtime, 0x2E6DB8, g_emit, emit);

    wrap(runtime, 0x2B1070, g_trafficSounds, onlyWhen<g_trafficSounds, consoleFrame>);       // horns, cars passed
    wrap(runtime, 0x2B1290, g_hitTrafficSounds, onlyWhen<g_hitTrafficSounds, consoleFrame>); // cars hit that slide
    wrap(runtime, 0x2A6A78, g_screech, onlyWhen<g_screech, consoleFrame>);                   // tyres
    wrap(runtime, 0x2BA860, g_scrape, onlyWhen<g_scrape, consoleFrame>);                     // a car along a wall
    wrap(runtime, 0x2C0370, g_scrapes, scrapes);
    wrap(runtime, 0x2A0A50, g_airWind, onlyWhen<g_airWind, consoleFrame>);                   // wind in a jump
    wrap(runtime, 0x2A06D0, g_roadWind, onlyWhen<g_roadWind, consoleFrame>);                 // wind and road
    wrap(runtime, 0x2A7C10, g_turbo, onlyWhen<g_turbo, consoleFrame>);
    wrap(runtime, 0x2B5538, g_gearWobble, gearWobble);
    wrap(runtime, 0x2B5730, g_airEngine, airEngine);
    wrap(runtime, 0x2C0558, g_flashSound, flashSound);

    wrap(runtime, 0x149038, g_viewLight, viewLight);
    wrap(runtime, 0x1AD968, g_keepGlow, keepGlow);
    wrap(runtime, 0x1ADBD8, g_addGlow, addGlow);
}
} // namespace burnout
