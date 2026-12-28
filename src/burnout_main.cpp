// Project runner: original disc sectors, local saves and bounded diagnostics.
#include "burnout_button_prompts.h"
#include "burnout_frame_rate.h"
#include "burnout_menu_art.h"
#include "burnout_pedals.h"
#include "burnout_profile.h"
#include "burnout_hud.h"
#include "burnout_scene.h"
#include "burnout_steps.h"
#include "burnout_texts.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/car_lights.h"
#include "runtime/ee_idle_loops.h"
#include "runtime/ee_scheduler.h"
#include "runtime/run_marks.h"
#include "runtime/settings_menu.h"
#include "runtime/host_settings.h"
#include "runtime/texture_pack.h"
#include "runtime/vblank_rate.h"
#include "runtime/video_skip.h"
#include "runtime/ps2_vu1_native.h"
#include "runtime/ps2_vu1_stats.h"

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
// Laptops with two GPUs: run the window's OpenGL on the dedicated one, where Vulkan already runs
// paraLLEl-GS (Granite picks the discrete GPU), so frames stay on that GPU instead of a CPU copy
// per frame to the integrated one (NVIDIA Optimus, AMD PowerXpress read these exports).
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {
struct Options {
    std::filesystem::path elf, iso, disc, saves, dumpFrames;
    std::filesystem::path state, loadState;  // save states: F5/F7 slot, state restored at start
    std::filesystem::path settings;          // settings.ini (display, quality, gamepads)
    uint64_t saveStateAt = 0;                // VSync at which to save to the slot (headless use)
    std::vector<uint32_t> traceCalls, traceWatch;
    bool headless = false;
    int seconds = 0;          // 0: unbounded (windowed only)
    int statusMs = 0;         // 0: no periodic status line
    int dumpEveryMs = 1000;
};

constexpr const char* kUsage =
    "Usage: burnout_dominator <ELF> [--iso <ISO>] --disc <directory> --save <directory>\n"
    "       [--headless] [--seconds N] [--status-ms N] [--dump-frames <directory> [--dump-every-ms N]]\n"
    "       [--trace-calls 0xADDR,...] [--trace-watch 0xADDR,...]\n"
    "       [--state <file>] [--load-state <file>] [--save-state-at VSYNC] [--settings <file>]\n"
    "Save states: F5 saves to --state (default <save>/../states/quick.bdrstate), F7 loads it.";

int parseInt(const std::string& key, const char* text, int low, int high) {
    std::size_t consumed = 0;
    const int value = std::stoi(text, &consumed);
    if (consumed != std::string(text).size() || value < low || value > high)
        throw std::runtime_error(key + " must be " + std::to_string(low) + ".." + std::to_string(high));
    return value;
}

Options parse(int argc, char** argv) {
    if (argc < 2) throw std::runtime_error(kUsage);
    Options options;
    options.elf = std::filesystem::absolute(argv[1]);
    options.disc = options.elf.parent_path();
    options.saves = std::filesystem::current_path() / "local" / "saves";
    for (int i = 2; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--headless") { options.headless = true; continue; }
        if (++i == argc) throw std::runtime_error("Missing value for " + key);
        if (key == "--iso") options.iso = std::filesystem::absolute(argv[i]);
        else if (key == "--disc") options.disc = std::filesystem::absolute(argv[i]);
        else if (key == "--save") options.saves = std::filesystem::absolute(argv[i]);
        else if (key == "--seconds") options.seconds = parseInt(key, argv[i], 1, 86400);
        else if (key == "--status-ms") options.statusMs = parseInt(key, argv[i], 10, 600000);
        else if (key == "--dump-frames") options.dumpFrames = std::filesystem::absolute(argv[i]);
        else if (key == "--dump-every-ms") options.dumpEveryMs = parseInt(key, argv[i], 16, 600000);
        else if (key == "--state") options.state = std::filesystem::absolute(argv[i]);
        else if (key == "--load-state") options.loadState = std::filesystem::absolute(argv[i]);
        else if (key == "--settings") options.settings = std::filesystem::absolute(argv[i]);
        else if (key == "--save-state-at") options.saveStateAt = static_cast<uint64_t>(parseInt(key, argv[i], 1, 100000000));
        else if (key == "--trace-calls" || key == "--trace-watch") {
            auto& target = key == "--trace-calls" ? options.traceCalls : options.traceWatch;
            std::stringstream list(argv[i]);
            for (std::string item; std::getline(list, item, ',');)
                target.push_back(static_cast<uint32_t>(std::stoul(item, nullptr, 16)));
        }
        else throw std::runtime_error("Unknown option " + key + "\n" + kUsage);
    }
    if (options.headless && options.seconds == 0) options.seconds = 10;
    if (options.state.empty()) options.state = options.saves.parent_path() / "states" / "quick.bdrstate";
    if (options.settings.empty()) options.settings = options.saves.parent_path() / "settings.ini";
    if (!options.loadState.empty() && !std::filesystem::is_regular_file(options.loadState))
        throw std::runtime_error("Save state not found: " + options.loadState.string());
    if (!std::filesystem::is_regular_file(options.elf))
        throw std::runtime_error("Original guest ELF must exist. Use tools/project.py to verify its identity.");
    // Without --iso, the runtime serves disc sectors from a virtual image of
    // --disc: a diagnostic mode for machines that only hold part of the disc.
    if (!options.iso.empty() && !std::filesystem::is_regular_file(options.iso))
        throw std::runtime_error("ISO not found: " + options.iso.string());
    if (!std::filesystem::is_directory(options.disc))
        throw std::runtime_error("Extracted disc directory does not exist");
    return options;
}

// --trace-calls: wrap guest functions in the dispatch table to log each call
// (caller, a0-a3) and each normal return (v0). Observation only.
std::unordered_map<uint32_t, PS2Runtime::RecompiledFunction> g_traced;
std::vector<uint32_t> g_watched;  // --trace-watch: 32-bit words printed with each trace line
std::mutex g_traceMutex;

void printWatched(const uint8_t* rdram) {
    for (const uint32_t address : g_watched) {
        uint32_t value = 0;
        std::memcpy(&value, rdram + (address & (PS2_RAM_SIZE - 1) & ~3u), sizeof(value));
        std::cout << " [0x" << address << "]=0x" << value;
    }
}

void tracedCall(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t pc = ctx->pc;
    const uint32_t ra = getRegU32(ctx, 31);
    {
        std::lock_guard<std::mutex> lock(g_traceMutex);
        std::cout << std::hex << "[trace] call 0x" << pc << " ra=0x" << ra << " a0=0x" << getRegU32(ctx, 4)
                  << " a1=0x" << getRegU32(ctx, 5) << " a2=0x" << getRegU32(ctx, 6) << " a3=0x"
                  << getRegU32(ctx, 7);
        printWatched(rdram);
        std::cout << std::dec << std::endl;
    }
    g_traced.at(pc)(rdram, ctx, runtime);
    if (ctx->pc == ra) {
        std::lock_guard<std::mutex> lock(g_traceMutex);
        std::cout << std::hex << "[trace] return 0x" << pc << " v0=0x" << getRegU32(ctx, 2);
        printWatched(rdram);
        std::cout << std::dec << std::endl;
    }
}

void traceCalls(PS2Runtime& runtime, const std::vector<uint32_t>& addresses) {
    for (const uint32_t address : addresses) {
        const uint32_t slot = (address - g_ps2RecompiledFunctionTableBase) >> 2;
        if (address < g_ps2RecompiledFunctionTableBase || slot >= g_ps2RecompiledFunctionTableSlotCount ||
            !g_ps2RecompiledFunctionTable[slot] || g_ps2RecompiledFunctionTable[slot] == &tracedCall) {
            std::cerr << "[trace] no function at 0x" << std::hex << address << std::dec << '\n';
            continue;
        }
        g_traced[address] = g_ps2RecompiledFunctionTable[slot];
        runtime.replaceFunction(address, &tracedCall);
    }
}

// BDR_STOP_AT_VSYNC=from,to: stop the run at VSync `to` and print the wall time and
// the CPU time of the game, GS worker and GS submission threads since VSync
// `from`. With BDR_DETERMINISTIC=1 a replay does the same work every time, so the
// CPU times compare builds better than VSyncs per second do.
class StopAtVsync {
public:
    explicit StopAtVsync(PS2Runtime& runtime) : m_runtime(runtime) {
        const char* value = std::getenv("BDR_STOP_AT_VSYNC");
        if (!value || std::sscanf(value, "%llu,%llu", &m_from, &m_to) != 2 || m_to <= m_from)
            return;
        m_thread = std::thread([this] { run(); });
    }
    ~StopAtVsync() {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
    }

private:
    static constexpr std::array<const char*, 4> kThreads{"GameThread", "GsWorker", "GsSubmit", "GsRender"};

    void run() {
        const auto reach = [this](unsigned long long vsync) {
            while (!m_stop && m_runtime.memory().gs().vsyncTick.load(std::memory_order_acquire) < vsync)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return !m_stop;
        };
        if (!reach(m_from))
            return;
        std::array<double, kThreads.size()> start{};
        for (size_t i = 0; i < kThreads.size(); ++i)
            start[i] = bdr_profile::threadCpuSeconds(kThreads[i]);
        // Read from another thread: close enough for a count.
        const uint64_t compiled = m_runtime.vu1().compiledPairsExecuted();
        const uint64_t interpreted = m_runtime.vu1().interpretedPairsExecuted();
        ps2_vu_stats::reset();
        const auto begin = std::chrono::steady_clock::now();
        if (!reach(m_to))
            return;
        std::printf("[bench] vsync %llu to %llu: %.3f s", m_from, m_to,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count());
        for (size_t i = 0; i < kThreads.size(); ++i)
            std::printf(", %s %.3f s", kThreads[i], bdr_profile::threadCpuSeconds(kThreads[i]) - start[i]);
        std::printf(", VU1 pairs %llu compiled, %llu interpreted\n",
                    static_cast<unsigned long long>(m_runtime.vu1().compiledPairsExecuted() - compiled),
                    static_cast<unsigned long long>(m_runtime.vu1().interpretedPairsExecuted() - interpreted));
        // PS2_VU_PROGRAM_STATS=1: the same window, VU1 microprogram by microprogram.
        if (ps2_vu_stats::enabled())
            std::fputs(ps2_vu_stats::report().c_str(), stdout);
        // PS2_VU_NATIVE=shadow: native VU1 programs against the microcode since the start.
        std::fputs(ps2_vu_native::report().c_str(), stdout);
        std::fflush(stdout);
        m_runtime.requestStop();
    }

    PS2Runtime& m_runtime;
    unsigned long long m_from = 0, m_to = 0;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

int exitCode(const PS2Runtime& runtime, const PS2Runtime::RunResult& result) {
    std::cout << "[BDR] result: deadline=" << result.deadlineReached
              << " finished=" << result.gameThreadFinished
              << " failed=" << result.gameThreadFailed
              << " missing_function=" << runtime.hasReportedMissingFunction()
              << " frames_dumped=" << result.framesDumped
              << " pc=0x" << std::hex << runtime.m_debugPc.load() << std::dec << '\n';
    if (result.gameThreadFailed) return 1;
    if (runtime.hasReportedMissingFunction()) return 3;
    // A time-limited stop is a bounded observation, never a successful game test.
    if (result.deadlineReached) return 124;
    return 0;
}
// Logs jumps of the race camera, in windowed play (with F9 marks they locate what a player
// saw) or with BDR_CAMERA_WATCH=1; BDR_CAMERA_WATCH=0 turns it off. 0x43EE10 holds the race camera's position
// and 0x43ED30 the player car's (followed over consecutive race frames). Sampled every 2 ms
// from the host; a camera that moves much further than the car between two samples is
// reported, and so is a car that jumps (a reset after a crash).
// The game asks 50 or 60 Hz at boot (front-end page SU_Frequency). The page is skipped: the runner
// does what the page's SetFrequency native (0x18B700) does for settings.ini refresh_rate, then
// goes to the page that follows it, SU_Movie.
// 0x1838A8 is the page manager's go-to-page (a0 = manager 0x43A6D0, a1 = page name), called by
// the GoToPage native 0x1893C0.
//
// A save state keeps the rate it was taken at. When the game is in the front end (game state
// 0x51B908 = 0x4C1B38) and its video mode (0x43E7C0 + 0x4A8: 0 = 60 Hz, 2 = 50 Hz) is not the
// setting, the next page change does the same, plus the front-end simulation step that the game
// sets on entering the front end (0x208E50: 0x1E6668(2 frames, 0, 0x51B7D0)); the race step
// follows the mode when the next race starts.
//
// refresh_rate above 60 answers 60 Hz, and the runtime's VBlank rate is set to it just before the
// game sets its rate (src/burnout_frame_rate.cpp scales the rest). The boot keeps the console's
// VBlanks: with VBlanks at 61 a second from the start, the EE waited forever for the reply to its
// first RWA command (0x3729C8). A state taken at another frame rate keeps it until the next page
// change in the front end.
//
// The steps are guest calls made from native code. The EE scheduler may stop one of them
// midway and later resume the guest code alone, without this native frame; so each step returns
// to a continuation registered in a free function-table slot, and whichever way a step ends,
// the continuation runs the next one.
PS2Runtime::RecompiledFunction g_goToPage = nullptr;
uint32_t g_continuation = 0; // guest address of continueFrequencySkip

struct FrequencySkip {
    int step = 0;
    uint32_t mode = 0;      // 0 = 60 Hz, 2 = 50 Hz (PAL)
    __m128i a0, a1, ra;     // the go-to-page call being completed
    bool frontEndStep = false;
    uint32_t frameRate = 0; // refresh_rate above 60, else 0 (the console's VBlanks)
} g_skip;

void setArg(R5900Context* ctx, int reg, uint32_t value) {
    ctx->r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(value)));
}

// Calls a guest function returning to a continuation; false if the scheduler stopped it.
bool callGuest(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime, uint32_t function, uint32_t a0, uint32_t a1,
               uint32_t a2 = 0, uint32_t a3 = 0, uint32_t continuation = g_continuation) {
    setArg(ctx, 4, a0);
    setArg(ctx, 5, a1);
    setArg(ctx, 6, a2);
    setArg(ctx, 7, a3);
    setArg(ctx, 31, continuation);
    ctx->pc = function;
    runtime->lookupFunction(function)(rdram, ctx, runtime);
    return ctx->pc == continuation && !runtime->eeClock.returning;
}

void continueFrequencySkip(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    for (;;) {
        const int step = g_skip.step++;
        bool finished = true;
        if (step == 3) { // the frame rate is set
            burnout::rescaleWorldClock(rdram);
            // When the stick last moved the car choice's camera, by the state's clock, which 0x215978 set back to 0.
            // 0.0: not lately (0x2DC8E8).
            std::memset(rdram + 0x1CF8084u, 0, sizeof(float));
        }
        if (step == 0) // the video mode and the flag at 0x432E98 that the frame step reads
            finished = callGuest(rdram, ctx, runtime, 0x1B4B90u, 0x43E7C0u, g_skip.mode);
        else if (step == 1) {
            const uint32_t fifty = g_skip.mode == 2 ? 1u : 0u;
            std::memcpy(rdram + 0x1CA61C4u, &fifty, sizeof(fifty));
            finished = callGuest(rdram, ctx, runtime, 0x245CE8u, 0x1CA5370u, 0u);
        } else if (step == 2) { // the frame rate
            ps2x::setVBlankRate(g_skip.frameRate);
            finished = callGuest(rdram, ctx, runtime, 0x215978u, 0x491540u, 1u);
        }
        else if (step == 3 && g_skip.frontEndStep) {
            const float frames2 = g_skip.mode == 2 ? 40.0f : 100.0f / 3.0f; // ms, as 0x208E50
            const float zero = 0.0f;
            std::memcpy(&ctx->f[12], &frames2, sizeof(frames2));
            std::memcpy(&ctx->f[13], &zero, sizeof(zero));
            finished = callGuest(rdram, ctx, runtime, 0x1E6668u, 0x51B7D0u, 0u);
        } else if (step == 3)
            continue;
        else {
            ctx->r[4] = g_skip.a0;
            ctx->r[5] = g_skip.a1;
            ctx->r[31] = g_skip.ra;
            ctx->pc = 0x1838A8u;
            g_goToPage(rdram, ctx, runtime);
            return;
        }
        if (!finished)
            return;
    }
}

void goToPage(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const std::string& rate = ps2x::hostSettings().refreshRate;
    const uint32_t name = getRegU32(ctx, 5) & (PS2_RAM_SIZE - 1);
    static const bool tracePages = std::getenv("BDR_TRACE_PAGES") != nullptr; // the pages the game goes to
    if (tracePages)
        std::printf("[page] %.40s\n", reinterpret_cast<const char*>(rdram + name));
    const auto isPage = [&](const char* page) {
        for (size_t i = 0;; ++i) {
            if (name + i >= PS2_RAM_SIZE || std::tolower(rdram[name + i]) != page[i])
                return false;
            if (page[i] == 0)
                return true;
        }
    };
    const uint32_t wanted = rate == "50" ? 2u : 0u; // 60 Hz for higher frame rates too
    static bool unlimited = false;
    if (unlimited != (rate == "unlimited")) { // at a fixed rate the GPU's time may not have been measured
        unlimited = !unlimited;
        burnout::forgetCapacity();
    }
    const uint32_t asked = rate == "unlimited" ? burnout::unlimitedRate(burnout::raceCapacity(), burnout::menuCapacity(), ps2x::vblankRate()) : static_cast<uint32_t>(std::atoi(rate.c_str()));
    const uint32_t frameRate = asked > 60 ? asked : 0u;
    const auto hz = [](uint32_t mode, uint32_t perSecond) {
        return perSecond ? std::to_string(perSecond) : std::string(mode == 2 ? "50" : "60");
    };
    if (g_continuation != 0 && isPage("su_frequency")) {
        std::memcpy(rdram + name, "SU_Movie", 9); // the name buffer held "SU_Frequency"
        g_skip = FrequencySkip{0, wanted, ctx->r[4], ctx->r[5], ctx->r[31], false, frameRate};
        std::printf("[game] skipped the 50/60 Hz question: %s Hz\n", hz(wanted, frameRate).c_str());
        continueFrequencySkip(rdram, ctx, runtime);
        return;
    }
    uint32_t mode = 0, gameState = 0;
    std::memcpy(&mode, rdram + 0x43EC68u, sizeof(mode));
    std::memcpy(&gameState, rdram + 0x51B908u, sizeof(gameState));
    const bool startUp = std::tolower(rdram[name]) == 's' && std::tolower(rdram[name + 1]) == 'u' && rdram[name + 2] == '_';
    if (g_continuation != 0 && !startUp && gameState == 0x4C1B38u && (mode == 0 || mode == 2) &&
        (mode != wanted || ps2x::vblankRate() != frameRate)) {
        g_skip = FrequencySkip{0, wanted, ctx->r[4], ctx->r[5], ctx->r[31], true, frameRate};
        std::printf("[game] switched from %s to %s Hz\n", hz(mode, ps2x::vblankRate()).c_str(),
                    hz(wanted, frameRate).c_str());
        continueFrequencySkip(rdram, ctx, runtime);
        return;
    }
    g_goToPage(rdram, ctx, runtime);
}

// Holding Start ends a video (runtime/video_skip.h) the way its last frame does. Every video is
// played by the front end's one video object, 0x43E000, which the front end's frame (0x206C08)
// updates with 0x19E6A0(a0 = the object, f12 = the frame's time). When that update finds the
// stream at its end (0x1FA350), it calls the clip's _FunctionOnFinish, whose name is at +0x1A4
// ("none" for none), with 0x101AC0(name, 0, 0x2480B0(2), 0), an Apt call without arguments, then
// stops the video with 0x19F018 (+0x1D4 = 0x1D); the next updates close it. Every clip that does
// not loop names ContinueFlow (ContinueRewardsFlow on the rewards page): the page's way on.
// While the player holds Start past the hint, the runner makes the same calls right after the
// update of a frame where a video plays (+0x1D4 = 0x1C), is drawn (+0x1E0, set by its draw
// callback 0x19F408 and cleared after each frame by 0x209248) and does not loop (+0x1C8), as if
// its stream had ended there. Like the 50/60 Hz answer, each call returns to a continuation.
PS2Runtime::RecompiledFunction g_videoUpdate = nullptr;
uint32_t g_videoContinuation = 0; // guest address of continueVideoEnd

struct VideoEnd {
    int step = 0;
    __m128i a0, ra; // the update's call
} g_videoEnd;

bool videoPlays(const uint8_t* rdram) {
    uint32_t state = 0;
    std::memcpy(&state, rdram + 0x43E1D4u, sizeof(state));
    return state == 0x1Cu;
}

bool videoShown(const uint8_t* rdram) {
    return videoPlays(rdram) && rdram[0x43E1E0u] != 0u && rdram[0x43E1C8u] == 0u;
}

void continueVideoEnd(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    for (;;) {
        const int step = g_videoEnd.step++;
        bool finished = true;
        if (step == 0) { // the frame's update
            ctx->r[4] = g_videoEnd.a0;
            setArg(ctx, 31, g_videoContinuation);
            ctx->pc = 0x19E6A0u;
            g_videoUpdate(rdram, ctx, runtime);
            finished = ctx->pc == g_videoContinuation && !runtime->eeClock.returning;
        } else if (step == 1 && !videoShown(rdram)) // it ended or stopped by itself
            g_videoEnd.step = 5;
        else if (step == 1 && std::strcmp(reinterpret_cast<const char*>(rdram + 0x43E1A4u), "none") == 0)
            g_videoEnd.step = 3;
        else if (step == 1)
            finished = callGuest(rdram, ctx, runtime, 0x2480B0u, 2u, 0u, 0u, 0u, g_videoContinuation);
        else if (step == 2)
            finished = callGuest(rdram, ctx, runtime, 0x101AC0u, 0x43E1A4u, 0u, getRegU32(ctx, 2), 0u, g_videoContinuation);
        else if (step == 3)
            finished = callGuest(rdram, ctx, runtime, 0x19F018u, 0x43E000u, 0u, 0u, 0u, g_videoContinuation);
        else {
            if (step == 4)
                std::printf("[game] ended the video %.32s\n", reinterpret_cast<const char*>(rdram + 0x43E184u));
            ctx->r[4] = g_videoEnd.a0;
            ctx->r[31] = g_videoEnd.ra;
            ctx->pc = getRegU32(ctx, 31);
            return;
        }
        if (!finished)
            return;
    }
}

void videoUpdate(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    // A video advances by the frame time read when it opened (+0x7C, 0x19F070). The menus' background plays on
    // across a change of refresh_rate, too fast or too slow: it takes this frame's (f12) instead.
    if (videoPlays(rdram))
        std::memcpy(rdram + 0x43E07Cu, &ctx->f[12], sizeof(ctx->f[12]));
    if (g_videoContinuation == 0 || !ps2x::videoSkipping() || !videoShown(rdram)) {
        g_videoUpdate(rdram, ctx, runtime);
        return;
    }
    g_videoEnd = VideoEnd{0, ctx->r[4], ctx->r[31]};
    continueVideoEnd(rdram, ctx, runtime);
}

// settings.ini car_lights (runtime/car_lights.h). 0x2EDC58 adds one light glow to the corona list
// at a0 + 0x10 (the effects manager 0x1CF9080's first list), whose write pointer is at a0 + 0x30.
// A car's light groups (front, rear, brake, reverse, indicators) call it from 0x2ED9B8 and
// 0x2EDAE0, which end where it starts; the traffic signals from 0x311868. The track's lamps go to
// the same list from 0x1BB988.
PS2Runtime::RecompiledFunction g_carLight = nullptr;

void carLight(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t returnAddress = getRegU32(ctx, 31);
    if (ps2x::hostSettings().carLights == 100 || returnAddress < 0x2ED9B8u || returnAddress >= 0x2EDC58u) {
        g_carLight(rdram, ctx, runtime);
        return;
    }
    const uint32_t pointer = (getRegU32(ctx, 4) + 0x30u) & (PS2_RAM_SIZE - 1) & ~3u;
    uint32_t before = 0, after = 0;
    std::memcpy(&before, rdram + pointer, sizeof(before));
    g_carLight(rdram, ctx, runtime);
    std::memcpy(&after, rdram + pointer, sizeof(after));
    if (after == before + 0x40u && (before & (PS2_RAM_SIZE - 1)) <= PS2_RAM_SIZE - 0x40u)
        ps2x::noteCarLight(rdram + (before & (PS2_RAM_SIZE - 1)));
}

// The Supercharge's refill arrows (GitHub issue 17). 0x21F8B8 stores at +0x52C of the boost HUD
// (a0) the refill, car + 0x24E0, times 1 / the bar's size, car + 0x2470 (car = [a0 + 0x740]; DIV.S
// at 0x21F928, MUL.S at 0x21FD04), then calls 0x220820, the only reader, which lights
// min(32 x, 16) of the 16 arrows rounded down to an even number. The refill stops at half the
// size: there the console's divider makes 1 / 720 0x3AB60B61 and x 0.5, 16 arrows, while the
// host's division rounded toward zero (DIV.S by default, FINDINGS E024) makes it 0x3AB60B60 and x
// 0x3EFFFFFF, 14: the last two arrows never lit (FINDINGS E030). Here x gets the console's
// quotient, when it holds the host's product of the same operands.
// shortcut: only this DIV.S gets the console's quotient; PS2X_EE_EXACT_DIVIDER=1 gives it to all.
PS2Runtime::RecompiledFunction g_boostArrows = nullptr;

void boostArrows(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const auto word = [rdram](uint32_t address) {
        uint32_t value = 0;
        std::memcpy(&value, rdram + (address & (PS2_RAM_SIZE - 1) & ~3u), sizeof(value));
        return value;
    };
    const uint32_t hud = getRegU32(ctx, 4), car = word(hud + 0x740u);
    const float size = ps2_bits_float(word(car + 0x2470u)), refill = ps2_bits_float(word(car + 0x24E0u));
    if (ps2_float_bits(ps2_fmul(refill, ps2_ee_fdiv(1.0f, size))) == word(hud + 0x52Cu)) {
        const uint32_t x = ps2_float_bits(ps2_fmul(refill, ps2_ee_divider_div(1.0f, size)));
        std::memcpy(rdram + ((hud + 0x52Cu) & (PS2_RAM_SIZE - 1) & ~3u), &x, sizeof(x));
    }
    g_boostArrows(rdram, ctx, runtime);
}

class CameraWatch {
public:
    CameraWatch(PS2Runtime& runtime, bool windowed) : m_runtime(runtime) {
        const char* value = std::getenv("BDR_CAMERA_WATCH");
        if (value ? (*value && *value != '0') : windowed) {
            s_instance = this;
            ps2x::setMarkListener([](uint64_t) { if (s_instance) s_instance->printHistory(); });
            m_thread = std::thread([this] { run(); });
        }
    }
    ~CameraWatch() {
        m_stop = true;
        if (m_thread.joinable())
            m_thread.join();
        ps2x::setMarkListener(nullptr);
        s_instance = nullptr;
    }

private:
    struct Vec { float x, y, z; };
    // One game frame as the watch saw it: when the camera or the car moved.
    struct Sample {
        float ms;
        uint32_t vsync;
        Vec camera, car;
    };

    Vec read(uint32_t address) const {
        Vec v{};
        std::memcpy(&v, m_runtime.memory().getRDRAM() + address, sizeof(v));
        return v;
    }
    static float distance(const Vec& a, const Vec& b) {
        return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
    }

    // F9: the last three seconds of camera and car positions, a line per game frame.
    void printHistory() {
        std::lock_guard<std::mutex> lock(m_mutex);
        const size_t count = std::min(m_count, m_history.size());
        std::printf("[mark] camera history, %zu frames (ms since the first, vsync, camera, car, camera to car):\n", count);
        for (size_t i = 0; i < count; ++i) {
            const Sample& sample = m_history[(m_count - count + i) % m_history.size()];
            std::printf("[mark-cam] %.1f %u cam %.2f %.2f %.2f car %.2f %.2f %.2f dist %.2f\n",
                        sample.ms - m_history[(m_count - count) % m_history.size()].ms, sample.vsync, sample.camera.x,
                        sample.camera.y, sample.camera.z, sample.car.x, sample.car.y, sample.car.z,
                        distance(sample.camera, sample.car));
        }
        std::fflush(stdout);
    }

    void run() {
        const auto start = std::chrono::steady_clock::now();
        Vec camera = read(0x43EE10u), car = read(0x43ED30u);
        auto lastDrive = start - std::chrono::hours(1);
        int movingFrames = 0;
        while (!m_stop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const Vec nextCamera = read(0x43EE10u), nextCar = read(0x43ED30u);
            const float cameraStep = distance(camera, nextCamera), carStep = distance(car, nextCar);
            const auto now = std::chrono::steady_clock::now();
            // Driving (the player's car moved in ten frames in a row, the last one less than a
            // second and a half ago): there Escape asks whether to quit. Menus, the pause menu
            // and car select (where the car is only put in place) keep it as the back button.
            if (std::isfinite(carStep) && carStep > 0.01f && carStep < 15.0f) {
                movingFrames = now - lastDrive < std::chrono::milliseconds(200) ? movingFrames + 1 : 1;
                lastDrive = now;
            }
            const bool driving = movingFrames >= 10 && now - lastDrive < std::chrono::milliseconds(1500);
            if (driving != ps2x::escapeAsksToQuit()) {
                ps2x::setEscapeAsksToQuit(driving);
                std::printf(driving ? "[game] driving\n" : "[game] not driving\n");
            }
            if (cameraStep == 0.0f && carStep == 0.0f)
                continue;
            const auto vsync = static_cast<unsigned long long>(m_runtime.eeScheduler().currentVSyncTick());
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_history[m_count++ % m_history.size()] =
                    Sample{std::chrono::duration<float, std::milli>(now - start).count(), uint32_t(vsync), nextCamera, nextCar};
            }
            if (std::isfinite(cameraStep) && cameraStep > 4.0f && cameraStep > 3.0f * carStep + 2.0f)
                std::printf("[camjump] vsync=%llu camera (%.1f %.1f %.1f) -> (%.1f %.1f %.1f) moved %.1f, car %.1f\n", vsync,
                            camera.x, camera.y, camera.z, nextCamera.x, nextCamera.y, nextCamera.z, cameraStep, carStep);
            else if (std::isfinite(carStep) && carStep > 15.0f)
                std::printf("[carjump] vsync=%llu car moved %.1f, camera %.1f\n", vsync, carStep, cameraStep);
            camera = nextCamera;
            car = nextCar;
        }
    }

    static inline CameraWatch* s_instance = nullptr;
    PS2Runtime& m_runtime;
    std::atomic<bool> m_stop{false};
    std::mutex m_mutex;
    std::array<Sample, 150> m_history{};
    size_t m_count = 0;
    std::thread m_thread;
};
} // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse(argc, argv);
        bdr_profile::keepFullSpeed();
        // The window, the GS backend and the pad read these settings when they start.
        std::string settingsErrors;
        if (!ps2x::loadHostSettings(options.settings, settingsErrors) && !options.headless) {
            // A new installation adapts to its graphics card; files from before keep their behaviour.
            ps2x::hostSettings().adaptiveResolution = true;
            ps2x::writeHostSettings(options.settings);
        }
        std::cerr << settingsErrors;
        ps2x::modsFolder() = options.settings.parent_path() / "mods"; // where the launcher puts them (mods/README.md)
        // The save messages speak of this computer instead of the memory card and the console.
        burnout::registerPcTexts();
        PS2Runtime runtime;
        runtime.setMissingFunctionPolicy(PS2Runtime::MissingFunctionPolicy::Stop);
        const char* gsThread = std::getenv("BDR_GS_THREAD"); // BDR_GS_THREAD=0 overrides settings.ini
        runtime.setGsThread(gsThread ? *gsThread != '0' : ps2x::hostSettings().gsThread);
        if (options.headless) {
            if (!runtime.memory().initialize() || !runtime.syncCoreSubsystems())
                throw std::runtime_error("Memory/core initialization failed");
        } else if (!runtime.initialize("Burnout Dominator"))
            throw std::runtime_error("Graphics/audio initialization failed");
        if (!runtime.loadELF(options.elf.string()))
            throw std::runtime_error("ELF loading failed");
        g_watched = options.traceWatch;
        g_goToPage = runtime.lookupFunction(0x1838A8u);
        if (g_goToPage)
            runtime.replaceFunction(0x1838A8u, &goToPage);
        // A free slot right after the go-to-page entry, inside its body, for the continuation.
        for (uint32_t address = 0x1838ACu; address < 0x1838C8u && !g_continuation; address += 4)
            if (!runtime.hasFunction(address) && runtime.registerFunction(address, &continueFrequencySkip))
                g_continuation = address;
        burnout::installFrameRate(runtime);
        burnout::installSteps(runtime);
        burnout::installScene(runtime);
        burnout::installPedals(runtime);
        burnout::installHud(runtime);
        // The window keeps the shape the game draws: 16:9 while the view manager's flag (0x43E7C0
        // + 0xD) is set. The game sets it once, at boot, from the console's screen size
        // (FUN_001b48f8), and a save state keeps the flag it was saved with. Read only.
        ps2x::setGameAspectProbe([rdram = runtime.memory().getRDRAM()] {
            return rdram[0x43E7CDu] == 1u ? 16.0f / 9.0f : 4.0f / 3.0f;
        });
        burnout::installButtonPrompts();
        ps2x::MenuArt menuArt = burnout::loadMenuArt(options.disc);
        const std::string version = options.elf.filename().string().substr(0, 4);
        menuArt.circleConfirms = version != "SLES" && version != "SLUS"; // the game's own choice, by its version
        ps2x::setMenuArt(std::move(menuArt));
        g_carLight = runtime.lookupFunction(0x2EDC58u);
        if (g_carLight)
            runtime.replaceFunction(0x2EDC58u, &carLight);
        g_boostArrows = runtime.lookupFunction(0x220820u);
        if (g_boostArrows)
            runtime.replaceFunction(0x220820u, &boostArrows);
        traceCalls(runtime, options.traceCalls);
        // Frame-end wait of 0x336240 (0x336318-0x336354): it rereads the DMA list words
        // gp-0x7930/-0x792C and flag gp-0x7938, which interrupt handlers change, and stores
        // nothing itself. Its per-pass callback gp-0x7DD8 is unset or, in races, 0x1B49F0,
        // which only lowers a minimum (0x1B4A10: if (a1 < obj->min) obj->min = a1) with the
        // same a1 every pass. Either way, passes after the first only wait for an event.
        ps2x::registerIdleLoop(0x336318u, [](const uint8_t* rdram, const R5900Context& ctx) {
            uint32_t callback = 0;
            const uint32_t address = (getRegU32(&ctx, 28) - 0x7DD8u) & (PS2_RAM_SIZE - 1) & ~3u;
            std::memcpy(&callback, rdram + address, sizeof(callback));
            return callback == 0u || callback == 0x1B49F0u;
        });
        g_videoUpdate = runtime.lookupFunction(0x19E6A0u);
        if (g_videoUpdate)
            runtime.replaceFunction(0x19E6A0u, &videoUpdate);
        for (uint32_t address = 0x19E6A4u; address < 0x19E6C0u && g_videoUpdate && !g_videoContinuation; address += 4)
            if (!runtime.hasFunction(address) && runtime.registerFunction(address, &continueVideoEnd))
                g_videoContinuation = address;
        // Every video is played by the front end's one video object, 0x43E000 (set up by
        // 0x19EDD8 from a page's Video clip, played by 0x19F070/0x19E6A0, closed by 0x19F1B0):
        // +0x1D4 is 0x1C from its first frame until it ends or is stopped, and +0x1C8 is set
        // for the looping menu background (TVID\ABG.M2V), which never ends.
        ps2x::setVideoCheck([](const uint8_t* rdram) { return videoPlays(rdram) && rdram[0x43E1C8u] == 0u; });
        // loadELF configures roots; apply our explicit mount afterwards.
        auto paths = PS2Runtime::getIoPaths();
        paths.cdImage = options.iso;
        paths.cdRoot = options.disc;
        paths.hostRoot = options.disc;
        paths.mcRoot = options.saves;
        std::filesystem::create_directories(options.saves);
        PS2Runtime::setIoPaths(paths);
        if (options.iso.empty())
            std::cout << "[BDR] No ISO: disc sectors come from a virtual image of " << options.disc
                      << " (sector numbers differ from the original disc)\n";
        else
            std::cout << "[BDR] Original ISO: " << options.iso << '\n';

        bdr_profile::installCrashReport();
        bdr_profile::Sampler profile; // BDR_PROFILE=1
        CameraWatch cameraWatch(runtime, !options.headless);
        StopAtVsync stopAtVsync(runtime);
        PS2Runtime::RunOptions run;
        run.timeLimit = std::chrono::seconds(options.seconds);
        run.statusInterval = std::chrono::milliseconds(options.statusMs);
        run.frameDumpDirectory = options.dumpFrames;
        run.frameDumpInterval = std::chrono::milliseconds(options.dumpEveryMs);
        run.stateFile = options.state;
        run.loadStateFile = options.loadState;
        run.saveStateAtVsync = options.saveStateAt;
        const auto result = options.headless ? runtime.runHeadless(run) : runtime.run(run);
        return exitCode(runtime, result);
    } catch (const std::exception& error) {
        std::cerr << "[BDR] " << error.what() << '\n';
        return 1;
    }
}
