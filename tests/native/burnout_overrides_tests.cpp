// Checks src/burnout_overrides.cpp without the generated guest code: every
// SDK binding resolves to the intended runtime handler, and rom0:ROMVER has the
// layout the game's parser expects. Also the text replacement of src/burnout_texts.cpp, the
// frame rate wrappers of src/burnout_frame_rate.cpp and src/burnout_steps.cpp, the scene options of src/burnout_scene.cpp, the
// glow and blur of src/burnout_effects.cpp, the
// race display of src/burnout_hud.cpp, the button prompts of src/burnout_button_prompts.cpp and the
// menu art decoders of src/burnout_menu_art.cpp.
#include "../../src/burnout_button_prompts.h"
#include "../../src/burnout_effects.h"
#include "../../src/burnout_frame_rate.h"
#include "../../src/burnout_hud.h"
#include "../../src/burnout_menu_art.h"
#include "../../src/burnout_pedals.h"
#include "../../src/burnout_scene.h"
#include "../../src/burnout_steps.h"
#include "../../src/burnout_texts.h"
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_stubs.h"
#include "ps2_syscalls.h"
#include "runtime/gs/ps2_gs_psmct32.h"
#include "runtime/gs/ps2_gs_psmt4.h"
#include "runtime/gs/ps2_gs_psmt8.h"
#include "runtime/gamepad_rumble.h"
#include "runtime/host_settings.h"
#include "runtime/ps2_memory.h"
#include "runtime/vblank_rate.h"

#include <algorithm>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace {
constexpr const char* kElfName = "SLES_546.27";
constexpr uint32_t kEntry = 0x00100008;
constexpr uint32_t kElfCrc32 = 0xC804E2C1;

int g_failures = 0;

void check(bool condition, const std::string& message) {
    if (!condition) {
        ++g_failures;
        std::cerr << "FAIL " << message << '\n';
    }
}

struct Expected {
    uint32_t address;
    PS2Runtime::RecompiledFunction handler;
    const char* name;
};

// A second, independent record of src/burnout_overrides.cpp: a renamed or
// mistyped handler, or a name that resolves to another handler, fails here.
const Expected kExpected[] = {
    {0x003AF8D8, &ps2_stubs::sceSifInitCmd, "sceSifInitCmd"},
    {0x003B0020, &ps2_stubs::sceSifInitRpc, "sceSifInitRpc"},
    {0x003B0668, &ps2_stubs::sceSifBindRpc, "sceSifBindRpc"},
    {0x003B0848, &ps2_syscalls::sceSifCallRpc, "sceSifCallRpc"},
    {0x003B2320, &ps2_stubs::sceSifSyncIop, "sceSifSyncIop"},
    {0x003B2370, &ps2_stubs::sceSifRebootIop, "sceSifRebootIop"},
    {0x003AFB58, &ps2_stubs::sceSifExitCmd, "sceSifExitCmd"},
    {0x003AFB90, &ps2_stubs::sceSifSetCmdBuffer, "sceSifSetCmdBuffer"},
    {0x003AFBA8, &ps2_stubs::sceSifAddCmdHandler, "sceSifAddCmdHandler"},
    {0x003AFC20, &ps2_stubs::sceSifRemoveCmdHandler, "sceSifRemoveCmdHandler"},
    {0x003AFDA8, &ps2_syscalls::sceSifSendCmd, "sceSifSendCmd"},
    {0x003AFDE8, &ps2_syscalls::sceSifSendCmd, "isceSifSendCmd"},
    {0x003AF8B0, &ps2_stubs::sceSifGetSreg, "sceSifGetSreg"},
    {0x003B2180, &ps2_syscalls::sceSifLoadModule, "sceSifLoadModule"},
    {0x003B1EA8, &ps2_stubs::sceSifSearchModuleByName, "sceSifSearchModuleByName"},
    {0x003B4E28, &ps2_stubs::sceMcInit, "sceMcInit"},
    {0x003B5050, &ps2_stubs::sceMcEnd, "sceMcEnd"},
    {0x003B5700, &ps2_stubs::sceMcSync, "sceMcSync"},
    {0x003B5820, &ps2_stubs::sceMcGetInfo, "sceMcGetInfo"},
    {0x003B50C0, &ps2_stubs::sceMcOpen, "sceMcOpen"},
    {0x003B51E8, &ps2_stubs::sceMcMkdir, "sceMcMkdir"},
    {0x003B5220, &ps2_stubs::sceMcClose, "sceMcClose"},
    {0x003B52E0, &ps2_stubs::sceMcSeek, "sceMcSeek"},
    {0x003B5470, &ps2_stubs::sceMcRead, "sceMcRead"},
    {0x003B5588, &ps2_stubs::sceMcWrite, "sceMcWrite"},
    {0x003B5EB0, &ps2_stubs::sceMcFlush, "sceMcFlush"},
    {0x003B5B80, &ps2_stubs::sceMcChdir, "sceMcChdir"},
    {0x003B59A0, &ps2_stubs::sceMcGetDir, "sceMcGetDir"},
    {0x003B5F70, &ps2_stubs::sceMcSetFileInfo, "sceMcSetFileInfo"},
    {0x003B5D90, &ps2_stubs::sceMcDelete, "sceMcDelete"},
    {0x003B5CC0, &ps2_stubs::sceMcFormat, "sceMcFormat"},
    {0x003B1B48, &ps2_stubs::sceSifInitIopHeap, "sceSifInitIopHeap"},
    {0x003B1BD0, &ps2_stubs::sceSifAllocSysMemory, "sceSifAllocSysMemory"},
    {0x003B1C50, &ps2_stubs::sceSifFreeIopHeap, "sceSifFreeIopHeap"},
    {0x003B1468, &ps2_stubs::sceOpen, "sceOpen"},
    {0x003B16F8, &ps2_stubs::sceClose, "sceClose"},
    {0x003B1878, &ps2_stubs::sceRead, "sceRead"},
    {0x00377CA0, &ps2_stubs::sceCdInit, "sceCdInit"},
    {0x00378458, &ps2_stubs::sceCdGetDiskType, "sceCdGetDiskType"},
    {0x00378480, &ps2_stubs::sceCdMmode, "sceCdMmode"},
    {0x003781A0, &ps2_stubs::sceCdDiskReady, "sceCdDiskReady"},
    {0x00378558, &ps2_stubs::sceCdReadClock, "sceCdReadClock"},
    {0x00377F88, &ps2_stubs::sceCdDiskReady, "sceCdDiskReady (old protocol)"},
    {0x003783C0, &ps2_stubs::sceCdGetDiskType, "sceCdGetDiskType (core)"},
    {0x00377AD8, &ps2_stubs::sceCdSyncS, "sceCdSyncS"},
};

void setReg(R5900Context& ctx, int reg, uint32_t value) {
    ctx.r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(value));
}

int32_t returnValue(const R5900Context& ctx) {
    return static_cast<int32_t>(getRegU32(&ctx, 2));
}

void testBindings() {
    // PS2Runtime is ~0.5 MB: keep it off the stack (1 MB by default on Windows).
    const auto runtime = std::make_unique<PS2Runtime>();
    ps2_game_overrides::applyMatching(*runtime, std::string("disc/") + kElfName, kEntry, kElfCrc32, true);
    std::size_t bound = 0;
    for (std::size_t slot = 0x00100000 >> 2; slot < (0x003BEB28 >> 2); ++slot)
        bound += g_ps2RecompiledFunctionTable[slot] != nullptr;
    check(bound == std::size(kExpected),
          "bound " + std::to_string(bound) + " .text slots, expected " + std::to_string(std::size(kExpected)));
    for (const Expected& expected : kExpected) {
        check(g_ps2RecompiledFunctionTable[expected.address >> 2] == expected.handler,
              std::string(expected.name) + " is not bound to its runtime handler");
    }

    // The American and Japanese executables have them at the same addresses, the Asian and Korean ones in another order.
    for (const auto& [elfName, crc32, asia] : {std::tuple{"SLUS_215.96", 0xE352F1D5u, false}, std::tuple{"SLPM_667.39", 0x1BECCD76u, false},
                                             std::tuple{"SLAJ_250.94", 0x3FD6512Bu, true}, std::tuple{"SLKA_252.60", 0xD540DC1Eu, true}}) {
        std::fill(g_ps2RecompiledFunctionTable + (0x00100000 >> 2), g_ps2RecompiledFunctionTable + (0x003BEB30 >> 2), nullptr);
        ps2_game_overrides::applyMatching(*runtime, std::string("disc/") + elfName, kEntry, crc32, true);
        for (const Expected& expected : kExpected) {
            uint32_t address = expected.address;
            if (asia && address >= 0x003B47E8) address -= 76944;      // libmc
            else if (asia && address >= 0x003ACBC0) address += 7808;  // libsif, fileio, iopheap, loadfile
            check(g_ps2RecompiledFunctionTable[address >> 2] == expected.handler,
                  std::string(expected.name) + " is not bound in " + elfName);
        }
    }
}

void testRomVersion() {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "bdr-overrides-test";
    std::filesystem::create_directories(root);
    PS2Runtime::IoPaths paths;
    paths.elfDirectory = paths.hostRoot = paths.cdRoot = paths.mcRoot = root;
    PS2Runtime::setIoPaths(paths);

    const auto runtime = std::make_unique<PS2Runtime>();
    std::string error;
    check(runtime->romDevice().configure({kElfName, kEntry, kElfCrc32}, &error), "ROM0 configure: " + error);
    check(runtime->romDevice().activeProfile() == "burnout-dominator-SLES_546.27", "Burnout ROM0 profile not selected");

    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0xA5);
    constexpr uint32_t kPath = 0x1000, kBuffer = 0x2000;
    std::memcpy(rdram.data() + kPath, "rom0:ROMVER", 12);
    R5900Context ctx{};
    setReg(ctx, 4, kPath);
    setReg(ctx, 5, PS2_FIO_O_RDONLY);
    ps2_stubs::sceOpen(rdram.data(), &ctx, runtime.get());
    const int32_t fd = returnValue(ctx);
    check(fd >= 0, "sceOpen(rom0:ROMVER) failed");

    // Same access pattern as 0x379908: one byte per sceRead, up to the NUL.
    uint32_t length = 0;
    for (; length < 256; ++length) {
        setReg(ctx, 4, static_cast<uint32_t>(fd));
        setReg(ctx, 5, kBuffer + length);
        setReg(ctx, 6, 1);
        ps2_stubs::sceRead(rdram.data(), &ctx, runtime.get());
        if (returnValue(ctx) != 1) break;
        if (rdram[kBuffer + length] == 0) break;
    }
    check(length == 15, "ROMVER NUL at offset " + std::to_string(length) + ", expected 15");
    check(std::memcmp(rdram.data() + kBuffer, "0200EC20040614\n", 16) == 0, "ROMVER bytes differ");
    // 0x379908 converts the 9 bytes before the NUL and compares with 20010608.
    const long date = std::strtol(reinterpret_cast<const char*>(rdram.data() + kBuffer + length - 9), nullptr, 10);
    check(date == 20040614, "ROMVER date parsed as " + std::to_string(date));

    setReg(ctx, 4, static_cast<uint32_t>(fd));
    ps2_stubs::sceClose(rdram.data(), &ctx, runtime.get());
    check(returnValue(ctx) == 0, "sceClose(rom0:ROMVER) failed");

    const auto other = std::make_unique<PS2Runtime>();
    check(other->romDevice().configure({"SLUS_000.00", kEntry, 0}, &error) && other->romDevice().activeProfile().empty(),
          "the Burnout ROM0 profile must not apply to other ELFs");
    std::filesystem::remove_all(root);
}
void testPcTexts() {
    // Two records as in MAINUK.BIN: a two-unit hash (here with a no-break space in it), then
    // NUL-terminated UTF-16 text.
    const std::u16string records[] = {u"\x9A0D\x00A0No memory\x00A0" u"card (PS2) here.", u"\x1234\x5678Short."};
    std::vector<uint8_t> file;
    for (const std::u16string& record : records)
        for (const char16_t c : record + u'\0') {
            file.push_back(uint8_t(c & 0xFF));
            file.push_back(uint8_t(c >> 8));
        }
    const size_t size = file.size();
    const size_t changed = burnout::replaceUtf16Text(
        file, {{u"memory card (PS2)", u"save"}, {u"Short.", u"Far too long to fit."}});
    std::u16string text;
    for (size_t i = 0; i < file.size(); i += 2)
        text.push_back(char16_t(file[i] | (file[i + 1] << 8)));
    check(changed == 1 && file.size() == size, "one string changes and the file keeps its size");
    check(text.compare(0, 16, std::u16string(u"\x9A0D\x00A0No save here.") + u'\0') == 0,
          "the hash stays and a no-break space matches a space");
    check(text.find(u"Short.") != std::u16string::npos, "a replacement that does not fit is not made");
    check(text[28] == 0 && text[29] == 0x1234, "the shortened text is padded with NULs up to the next record");
}
// Stand-in for the game functions wrapped by src/burnout_frame_rate.cpp: records what the
// wrapper hands on, and returns 1200 as the VBlank counter read by 0x1B9F80.
struct Seen {
    int32_t a0 = 0, a2 = 0;
    float f12 = 0.0f, f13 = 0.0f, duration = 0.0f;
    uint8_t palFlag = 0;
};
Seen g_seen;

void recordCall(uint8_t* rdram, R5900Context* ctx, PS2Runtime*) {
    g_seen.a0 = static_cast<int32_t>(getRegU32(ctx, 4));
    g_seen.a2 = static_cast<int32_t>(getRegU32(ctx, 6));
    g_seen.f12 = ctx->f[12];
    g_seen.f13 = ctx->f[13];
    g_seen.palFlag = rdram[0x432E98];
    std::memcpy(&g_seen.duration, rdram + (getRegU32(ctx, 7) & ~3u), sizeof(float));
    setReg(*ctx, 2, 1200u);
}

bool closeTo(float value, float expected) {
    return std::fabs(value - expected) < 1e-5f;
}

// Stand-in for Apt's call 0x2462F0: records the dt it finds. When it runs the page logic (dt is a console step's), a
// page that starts can change the VBlank rate, as goToPage does: 0x215978 sets the front end's steps, then dt.
int g_pageRate = -1; // the page's rate, -1: no change
void aptCall(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    std::memcpy(&g_seen.duration, rdram + 0x4915BC, sizeof(float));
    if (g_pageRate < 0 || !closeTo(g_seen.duration, 1.0f / 30.0f))
        return;
    ps2x::setVBlankRate(static_cast<uint32_t>(g_pageRate));
    setReg(*ctx, 4, 30);
    g_ps2RecompiledFunctionTable[0x1E68A0 >> 2](rdram, ctx, runtime);
    const float dt = 1.0f / static_cast<float>(getRegU32(ctx, 4));
    std::memcpy(rdram + 0x4915BC, &dt, sizeof(dt));
    g_pageRate = -1;
}

void testFrameRate() {
    constexpr uint32_t kSetRate = 0x1E68A0, kSetStep = 0x1E6668, kCamera = 0x169998, kPowf = 0x37C5A8,
                       kMenuBox = 0x24A260, kVBlankCount = 0x1B9F80, kGovernor = 0x1E6728, kApt = 0x2462F0;
    const auto runtime = std::make_unique<PS2Runtime>();
    for (const uint32_t address : {kSetRate, kSetStep, kCamera, kPowf, kMenuBox, kVBlankCount, kGovernor})
        runtime->registerFunction(address, &recordCall);
    runtime->registerFunction(kApt, &aptCall);
    burnout::installFrameRate(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    R5900Context ctx{};
    const auto call = [&](uint32_t address) {
        g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
    };
    const auto floatAt = [&](uint32_t address) {
        float value = 0.0f;
        std::memcpy(&value, rdram.data() + address, sizeof(value));
        return value;
    };
    const auto setFloat = [&](uint32_t address, float value) {
        std::memcpy(rdram.data() + address, &value, sizeof(value));
    };

    // At the console's rate the wrappers hand everything on unchanged.
    ps2x::setVBlankRate(0);
    setReg(ctx, 4, 60);
    call(kSetRate);
    check(g_seen.a0 == 60 && floatAt(0x3C18C0) == 60.0f, "without a VBlank rate the step rate is the game's");
    call(kCamera);
    check(g_seen.palFlag == 0, "without a VBlank rate the camera keeps the 60 Hz branch");
    setReg(ctx, 6, 4);
    call(kGovernor);
    check(g_seen.a2 == 4, "without a VBlank rate a race runs four steps a frame at most");
    call(kVBlankCount);
    check(getRegU32(&ctx, 2) == 1200u, "without a VBlank rate the VBlank count is the game's");

    ps2x::setVBlankRate(120);
    for (const int pal : {0, 1}) {
        rdram[0x432E98] = static_cast<uint8_t>(pal);
        const std::string mode = pal ? " at 50 Hz" : " at 60 Hz";
        setReg(ctx, 4, pal ? 50 : 60);
        call(kSetRate);
        check(g_seen.a0 == 120 && floatAt(0x3C18C0) == 120.0f, "a race steps 120 times a second" + mode);
        setReg(ctx, 4, pal ? 25 : 30);
        call(kSetRate);
        check(g_seen.a0 == 60, "the front end steps 60 times a second" + mode);
        ctx.f[12] = pal ? 20.0f : 100.0f / 6.0f;
        ctx.f[13] = 0.0f;
        call(kSetStep);
        check(closeTo(g_seen.f12, 1000.0f / 120.0f) && g_seen.f13 == 0.0f, "the governor's step is 8.33 ms" + mode);
        call(kCamera);
        check(g_seen.palFlag == 1 && rdram[0x432E98] == pal, "the camera runs its 50 Hz branch" + mode);
        setReg(ctx, 2, 0);
        call(kVBlankCount);
        check(getRegU32(&ctx, 2) == (pal ? 500u : 600u), "1200 VBlanks count as console VBlanks" + mode);
        setFloat(0x1000, 0.5f);
        setReg(ctx, 7, 0x1000);
        call(kMenuBox);
        check(closeTo(g_seen.duration, pal ? 1.2f : 1.0f) && floatAt(0x1000) == 0.5f,
              "menu boxes slide for as many frames as the front end draws in their duration" + mode);
    }
    rdram[0x432E98] = 0;
    setFloat(0x4915BC, 1.0f / 120.0f);
    ctx.f[13] = 1.2f;
    setReg(ctx, 31, 0x169B6C);
    call(kPowf);
    check(closeTo(g_seen.f13, 0.5f), "the camera's damping power is 60 * dt");
    ctx.f[13] = 1.2f;
    setReg(ctx, 31, 0x100000);
    call(kPowf);
    check(g_seen.f13 == 1.2f, "other powf calls are unchanged");

    for (const auto [rate, steps] : {std::pair{75u, 5}, {120u, 8}, {500u, 8}}) {
        ps2x::setVBlankRate(rate);
        setReg(ctx, 6, 4);
        call(kGovernor);
        check(g_seen.a2 == steps, "a late frame of a race moves it on as far as at 60, in at most eight steps");
    }

    // The menus at 240, then a page changes the rate from inside Apt's call.
    ps2x::setVBlankRate(240);
    setFloat(0x4915BC, 1.0f / 120.0f);
    const auto aptStep = [&] {
        ctx.f[12] = floatAt(0x4915BC);
        call(kApt);
    };
    int consoleSteps = 0;
    for (int step = 0; step < 120; ++step) {
        aptStep();
        consoleSteps += closeTo(g_seen.duration, 1.0f / 30.0f);
        check(closeTo(floatAt(0x4915BC), 1.0f / 120.0f), "Apt's call leaves the front end its dt");
    }
    check(consoleSteps == 30, "Apt runs 30 console steps a second at 240");
    for (const auto [page, dt, camera] : {std::tuple{480, 1.0f / 240.0f, 240.0f}, {120, 1.0f / 60.0f, 60.0f}, {480, 1.0f / 240.0f, 240.0f}, {0, 1.0f / 30.0f, 60.0f}}) {
        g_pageRate = page;
        for (int step = 0; step < 16 && g_pageRate >= 0; ++step)
            aptStep();
        check(g_pageRate < 0 && closeTo(floatAt(0x4915BC), dt) && floatAt(0x3C18C0) == camera,
              "after a page that changes the rate, dt and the camera's rate are the new ones");
    }

    // The world's clock: 90 steps of 1/30 s, then the menus run 240 steps a second.
    constexpr uint32_t kWorld = 0x1D1CBC0;
    const auto word = [&](uint32_t address) { int32_t value = 0; std::memcpy(&value, rdram.data() + address, sizeof(value)); return value; };
    setFloat(0x432F6C, 1.0f / 240.0f);
    burnout::rescaleWorldClock(rdram.data());
    check(word(kWorld) == 0 && word(kWorld + 0x10) == 0, "without a world its clock is left alone");
    const int32_t steps = 90, share = 1, count = 2;
    std::memcpy(rdram.data() + 0x3C4C10, &count, sizeof(count));
    std::memcpy(rdram.data() + kWorld + 0x08, &steps, sizeof(steps));
    setFloat(kWorld, 1.0f / 30.0f);
    setFloat(kWorld + 0x24, 3.0f);
    std::memcpy(rdram.data() + kWorld + 0x10, &steps, sizeof(steps));
    std::memcpy(rdram.data() + kWorld + 0x1C, &share, sizeof(share));
    burnout::rescaleWorldClock(rdram.data());
    check(word(kWorld + 0x10) == 720 && closeTo(floatAt(kWorld), 1.0f / 240.0f) && closeTo(floatAt(kWorld + 0x20), 1.0f / 240.0f),
          "the world's clock takes the new step and goes on from the same second");
    check(word(kWorld + 0x18) == 2 && word(kWorld + 0x08) == 0, "the world's clock counts from the new step count");

    check(burnout::unlimitedRate(0.0, 0.0, 0) == 120, "an unlimited rate starts at 120");
    check(burnout::unlimitedRate(0.0, 800.0, 120) == 600, "then guesses from the menus");
    check(burnout::unlimitedRate(400.0, 900.0, 240) == 500, "then follows what the last race could draw, a quarter above");
    check(burnout::unlimitedRate(380.0, 900.0, 500) == 500, "a small difference changes nothing");
    check(burnout::unlimitedRate(400.0, 300.0, 120) == 300, "within what the menus draw");
    check(burnout::unlimitedRate(30.0, 400.0, 240) == 120 && burnout::unlimitedRate(5000.0, 5000.0, 240) == 1000, "between 120 and 1000");
    check(burnout::unlimitedRate(60.0, 90.0, 120) == 60 && burnout::unlimitedRate(60.0, 130.0, 0) == 60 && burnout::unlimitedRate(60.0, 130.0, 120) == 120,
          "a host too slow for the menus at 120 keeps the console's rate");

    ps2x::setVBlankRate(0);
    for (const uint32_t address : {kSetRate, kSetStep, kCamera, kPowf, kMenuBox, kVBlankCount, kApt})
        g_ps2RecompiledFunctionTable[address >> 2] = nullptr;
}

// A frame of the running phase starts by showing the last one's drawing list, even if the scheduler stops it there.
void testFrameStart() {
    static std::vector<uint8_t> rdram;
    static std::vector<uint32_t> calls;
    static bool stop;
    rdram.assign(PS2_RAM_SIZE, 0);
    const auto runtime = std::make_unique<PS2Runtime>();
    constexpr uint32_t kFrame = 0x208390, kContinuation = 0x208C8C, kAddEntry = 0x336458, kHandOver = 0x337DE8, kWait = 0x336240;
    runtime->registerFunction(kFrame, [](uint8_t*, R5900Context* ctx, PS2Runtime*) { calls.push_back(0x208390); ctx->pc = getRegU32(ctx, 31); });
    runtime->registerFunction(kAddEntry, [](uint8_t*, R5900Context* ctx, PS2Runtime*) { calls.push_back(0x336458); ctx->pc = getRegU32(ctx, 31); });
    runtime->registerFunction(kHandOver, [](uint8_t*, R5900Context* ctx, PS2Runtime*) { calls.push_back(0x337DE8); ctx->pc = getRegU32(ctx, 31); });
    runtime->registerFunction(kWait, [](uint8_t*, R5900Context* ctx, PS2Runtime*) { calls.push_back(0x336240); ctx->pc = stop ? 0x336318 : getRegU32(ctx, 31); });
    burnout::installFrameRate(*runtime);

    const auto start = [&](R5900Context& ctx, uint32_t phase) {
        calls.clear();
        std::memcpy(rdram.data() + 0x51B950, &phase, sizeof(phase));
        setReg(ctx, 4, 0x491540);
        setReg(ctx, 29, 0x1FFF000);
        setReg(ctx, 31, 0x21B608);
        g_ps2RecompiledFunctionTable[kFrame >> 2](rdram.data(), &ctx, runtime.get());
    };
    const auto ended = [](const R5900Context& ctx) {
        return ctx.pc == 0x21B608 && getRegU32(&ctx, 4) == 0x491540 && getRegU32(&ctx, 29) == 0x1FFF000 && getRegU32(&ctx, 31) == 0x21B608;
    };
    const std::vector<uint32_t> all{kAddEntry, kHandOver, kWait, kFrame};
    R5900Context ctx{};
    start(ctx, 5);
    check(calls == all && ended(ctx), "the last frame's list is shown, then the frame runs as it was called");
    start(ctx, 7);
    check(calls == std::vector<uint32_t>{kFrame} && ended(ctx), "between two states nothing is added");
    stop = true;
    start(ctx, 5);
    check(calls.size() == 3 && ctx.pc == 0x336318, "the wait is left to the scheduler");
    stop = false;
    ctx.pc = kContinuation; // the wait returns
    g_ps2RecompiledFunctionTable[kContinuation >> 2](rdram.data(), &ctx, runtime.get());
    check(calls == all && ended(ctx), "and the frame runs after it");

    for (const uint32_t address : {kFrame, kContinuation, kAddEntry, kHandOver, kWait})
        g_ps2RecompiledFunctionTable[address >> 2] = nullptr;
}

// What the game changes by a fixed amount a step: src/burnout_steps.cpp. The stand-ins do to a car what the game's
// functions do at each step; after the same time at another rate, the car must be in the same state.
void testSteps() {
    constexpr uint32_t kCar = 0x200000, kDamage = 0x210000, kMatrix = 0x220000, kDriver = 0x230000, kReturn = 0x100000;
    constexpr uint32_t kSteps = 0x3C4C10, kFrameSteps = 0x51B944, kDt = 0x1D1CBE0;
    static std::vector<uint8_t> rdram;
    static float dt;
    struct Guest { // the stand-ins' view of the memory
        static float get(uint32_t address) { float value; std::memcpy(&value, rdram.data() + address, sizeof(value)); return value; }
        static void put(uint32_t address, float value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); }
        static int32_t word(uint32_t address) { int32_t value; std::memcpy(&value, rdram.data() + address, sizeof(value)); return value; }
        static void setWord(uint32_t address, int32_t value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); }
        static uint64_t wide(uint32_t address) { uint64_t value; std::memcpy(&value, rdram.data() + address, sizeof(value)); return value; }
        static void setWide(uint32_t address, uint64_t value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); }
        static void add(uint32_t address, float value) { put(address, get(address) + value); }
        static void multiply(uint32_t address, float value) { put(address, get(address) * value); }
        static float towards(float value, float last, float away, float back) {
            return std::clamp(value, last - (last > 0 ? back : away), last + (last > 0 ? away : back));
        }
    };
    using G = Guest;
    static uint32_t runs;
    const auto runtime = std::make_unique<PS2Runtime>();
    std::vector<uint32_t> addresses;
    const auto game = [&](uint32_t address, PS2Runtime::RecompiledFunction function) {
        runtime->registerFunction(address, function);
        addresses.push_back(address);
    };
#define GAME(address, body) game(address, [](uint8_t*, R5900Context* ctx, PS2Runtime*) { body; ctx->pc = getRegU32(ctx, 31); })
    GAME(0x30F7E8, setReg(*ctx, 2, G::word(kSteps) % 6 == 0));
    GAME(0x308FF0, G::add(kCar + 0x2C, G::get(kCar + 0x28) * ctx->f[12]));
    GAME(0x309FC0, G::put(kCar + 0x28, std::max(G::get(kCar + 0x28) + G::get(kCar + 0x14), 0.0f)));
    GAME(0x314790, {
        const float last = G::get(kCar + 0x140);
        G::put(kCar + 0x140, G::towards(0.5f, last, 0.01f, 0.03f));
        G::put(kCar + 0x500, 1.0f / G::get(kCar + 0x134) * std::max(20.0f * dt, 225.0f * dt)); // how far it looks
        G::put(kCar + 0xB4, G::get(kCar + 0xB4) * 0.9f + 3.0f * dt * G::get(kCar + 0x164));    // it turns by 3 dt
        G::put(kCar + 0xBC, G::get(kCar + 0xBC) * 0.95f - 0.05f * G::get(kCar + 0x168));
    });
    GAME(0x2CDDA8, { ++rdram[kCar + 0x3650]; G::add(kCar + 0x504, G::get(0x1EB4924)); });
    GAME(0x2D0070, { G::put(kCar + 0x730, G::towards(60.0f, G::get(kCar + 0x73C), 2.4f, 8.1f)); G::put(kCar + 0x73C, G::get(kCar + 0x730)); });
    GAME(0x2FE070, G::setWord(kCar + 0x2CF8, G::word(kCar + 0x2CF8) + 1));
    GAME(0x2CF008, G::setWord(kCar + 0x3644, G::word(kCar + 0x3644) + 1));
    GAME(0x266C30, { std::memcpy(rdram.data() + kCar + 0x14B0, &ctx->r[5], 16); G::put(kCar + 0x14D4, ctx->f[12]); G::put(kCar + 0x14D8, ctx->f[13]); G::put(kCar + 0x14DC, ctx->f[14]); });
    GAME(0x27D160, {
        if (G::get(kCar + 0x14D4) <= 30000.0f) {
            if (!rdram[kCar + 0x14FA]) { ctx->pc = getRegU32(ctx, 31); return; }
            G::put(kCar + 0x14D4, G::get(kCar + 0x14D8));
            G::put(kCar + 0x14B0, -G::get(kMatrix + 0x20));
            rdram[kCar + 0x14FA] = 0;
        }
        const float now = G::get(kCar + 0x14D4) * G::get(kCar + 0x14DC);
        G::add(kCar + 0x508, G::get(kCar + 0x14B0) * now * dt / 1500.0f); // the car's speed
        G::add(kCar + 0x14D4, -now);
        ++runs;
    });
    GAME(0x27D748, { G::put(kCar + 0x1394, G::towards(G::get(kCar + 0x1394), G::get(kCar + 0x13B4), 0.11f, 0.11f)); G::put(kCar + 0x13B4, G::get(kCar + 0x1394)); });
    GAME(0x282DA8, G::put(kCar + 0x5C, std::clamp(100.0f, G::get(kCar + 0x5C) - 8.0f, G::get(kCar + 0x5C) + 15.0f)));
    GAME(0x265960, G::put(kCar + 0x50C, (G::get(kCar + 0x50C) + dt) * (1.0f - G::get(kCar + 0x1338) * (G::get(kCar + 0x1334) - std::fabs(G::get(kCar + 0x1394))))));
    GAME(0x27EAB0, G::add(kCar + 0x510, 0.04f * G::get(kCar + 0x137C)));
    GAME(0x290178, G::add(kCar + 0x514, G::get(0x432F9C)));
    GAME(0x2842E0, { // after 0x284630's part
        for (uint32_t i = 0; i < 3; ++i) G::multiply(kCar + (rdram[kCar + 0x200] ? 0xA0 : 0xD0) + 4 * i, 0.98f);
        if (int8_t(rdram[kCar + 0x12D4]) <= 30) ++rdram[kCar + 0x12D4];
    });
    GAME(0x25D048, if (rdram[kCar + 0x205] == 8) { G::multiply(kCar + 0xA0, 0.9f * 0.95f); G::multiply(kCar + 0xAC, 0.9f * 0.95f); G::multiply(kCar + 0xD0, 0.95f); if (G::get(kCar + 0xAC) < 5.0f) G::multiply(kCar + 0xD0, 0.95f); });
    GAME(0x285830, G::multiply(kCar + 0x5BC, rdram[kCar + 0x614] ? 0.99f * 0.8f : 0.99f));
    GAME(0x2569D8, G::multiply(kCar + 0xD0, 0.98f));
    GAME(0x261668, {
        const float speed = G::get(kCar + 0xAC);
        G::multiply(kCar + 0x10B4, 0.95f);
        G::multiply(kCar + 0xA0, (speed + 0.5f) / speed);
        G::put(kCar + 0xAC, speed + 0.5f);
    });
    GAME(0x287A00, G::add(kCar + 0x518, dt / (G::get(kDt) * 60.0f)));
    GAME(0x2E3DE0, G::add(kCar + 0x51C, std::floor(150.0f * G::get(kCar + 0x23664))));
    GAME(0x2E6660, G::add(kCar + 0x520, ctx->f[12]));
    GAME(0x2B5538, { G::put(kCar + 0x524, float(G::word(kSteps))); G::add(kCar + 0x528, G::get(kDt)); });
    GAME(0x2B5730, { G::multiply(kCar + 0x6EA4, 0.9f); G::multiply(kCar + 0x6EA8, 0.99f); G::add(kCar + 0x528, G::get(0x4915BC)); });
    GAME(0x2C0370, G::put(kCar + 0x34, std::min(G::get(kCar + 0x34) + 0.33f, 1.0f)));
    GAME(0x2EE0D0, G::add(kCar + 0x52C, 90.0f * G::get(kCar + 0x23664)));
    GAME(0x2EB428, { // a body that slides at 5 m/s: how thick its smoke is, how long and how many sparks
        G::put(kCar + 0x530, 5.0f * G::get(kCar + 0x23664) / 0.1f);
        ctx->f[12] = 0.3f;
        for (const auto [function, from] : {std::pair{0x2E6660u, 0x2EB96Cu}, {0x2EE0D0u, 0x2EC1ECu}}) {
            setReg(*ctx, 31, from);
            g_ps2RecompiledFunctionTable[function >> 2](rdram.data(), ctx, nullptr);
        }
        setReg(*ctx, 31, kReturn);
    });
    GAME(0x2EC498, ++runs);
    GAME(0x2C0558, if (rdram[kCar + 0x28]) --rdram[kCar + 0x28]);
    for (const uint32_t address : {0x1C3600u, 0x2E6DB8u, 0x2B1070u, 0x2B1290u, 0x2A6A78u, 0x2BA860u, 0x2A0A50u, 0x2A06D0u, 0x2A7C10u})
        GAME(address, ++runs);
    GAME(0x149038, {
        const float way = G::word(kCar + 0x3C) == 1 ? 0.6f : 0.03f;
        if (const float left = G::get(kCar + 0x2C) - G::get(kCar + 0x20); std::fabs(left) > 0.01f) G::add(kCar + 0x20, left * way);
    });
    GAME(0x1AD968, { // the new glow and what is left of the kept one, into the kept one: one sprite of the game's five
        const uint32_t packet = G::word(0x432B48);
        G::setWide(packet + 0x10, 0x190 | 3 << 16);
        G::setWide(packet + 0x20, getRegU32(ctx, 9) << 5);
        G::setWide(packet + 0x60, uint64_t(G::get(kCar + 8) * 118.0f) << 32 | 0x29);
        G::setWide(packet + 0x70, 0x3F80000000808080ull);
        G::setWide(packet + 0x90, 0x00100020); // UV, then XYZ2
        G::setWide(packet + 0x98, 0x02000400);
        G::setWord(0x432B48, packet + 0xA0);
    });
    GAME(0x1ADBD8, { // the kept glow into the picture
        const uint32_t packet = G::word(0x432B48);
        G::setWide(packet + 0x20, 0x3200);
        G::setWide(packet + 0x90, 0x02000400);
        G::setWord(0x432B48, packet + 0xA0);
    });
#undef GAME
    burnout::installSteps(*runtime);

    // Calls a function at each step (or each frame of `frame` steps) for a time, then gives back a value of the car.
    const auto after = [&](uint32_t rate, float seconds, uint32_t address, const std::function<void(R5900Context&)>& start, int frame = 1,
                           uint32_t returnAddress = 0x100000u) { // kReturn: GCC and MSVC refuse a local name here
        rdram.assign(PS2_RAM_SIZE, 0);
        ps2x::setVBlankRate(rate == 60 ? 0 : rate);
        dt = 1.0f / static_cast<float>(rate);
        runs = 0;
        G::put(kDt, dt);
        G::put(0x4915BC, dt);
        G::setWord(kFrameSteps, frame);
        G::setWord(kCar + 0x1F4, kMatrix);
        G::setWord(kCar + 0xA08, kDamage);
        G::setWord(kCar + 0x1500, kDriver);
        R5900Context ctx{};
        for (int step = 1; step <= std::lround(seconds * rate); ++step) {
            G::setWord(kSteps, step);
            if (step % frame)
                continue;
            setReg(ctx, 4, kCar);
            setReg(ctx, 5, 0);
            setReg(ctx, 6, kCar);
            setReg(ctx, 31, returnAddress);
            if (step == frame)
                start(ctx);
            setReg(ctx, 31, returnAddress);
            g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
        }
    };
    // The value at `address` after that time, at 144 and 480 against the console's.
    const auto same = [&](const char* what, float tolerance, float seconds, uint32_t function, uint32_t address,
                          const std::function<void(R5900Context&)>& start) {
        after(60, seconds, function, start);
        const float console = G::get(address);
        for (const uint32_t rate : {144u, 480u}) {
            after(rate, seconds, function, start);
            const float value = G::get(address);
            check(std::fabs(value - console) <= tolerance * std::fabs(console),
                  std::string(what) + ": " + std::to_string(value) + " at " + std::to_string(rate) + ", " + std::to_string(console) + " at 60");
        }
    };
    const auto starts = [](uint32_t address, float value) { return [=](R5900Context&) { G::put(address, value); }; };

    // Traffic: decisions, then five changes of speed between two of them.
    for (const uint32_t rate : {60u, 144u, 480u}) {
        int decided = 0;
        after(rate, 3.0f, 0x309FC0, [](R5900Context&) { G::put(kCar + 0x28, 10.0f); G::put(kCar + 0x14, 0.08f); });
        G::put(kCar + 0x28, 10.0f);
        R5900Context ctx{};
        for (int step = 1; step <= int(rate) * 3; ++step) {
            G::setWord(kSteps, step);
            const auto call = [&](uint32_t address) {
                setReg(ctx, 4, kCar);
                setReg(ctx, 31, kReturn);
                ctx.f[12] = dt * 6.0f;
                g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
                return getRegU32(&ctx, 2);
            };
            const bool decides = call(0x30F7E8) != 0;
            decided += decides;
            call(decides ? 0x308FF0 : 0x309FC0);
        }
        check(decided == (rate == 144 ? 432 / 14 : 30), "traffic decides ten times a second at " + std::to_string(rate));
        check(std::fabs(G::get(kCar + 0x28) - 22.0f) < 0.4f && std::fabs(G::get(kCar + 0x2C) - 48.5f) < 1.5f,
              "traffic speeds up and moves on as on the console at " + std::to_string(rate) + ": " + std::to_string(G::get(kCar + 0x28)) + " m/s, " +
                  std::to_string(G::get(kCar + 0x2C)) + " m");
    }
    const auto trafficCar = [](R5900Context&) { G::put(kCar + 0x140, 0.01f); G::put(kCar + 0x134, 1.0f); G::put(kCar + 0x164, 1.0f); G::put(kCar + 0x168, 1.0f); };
    same("a traffic car's steering", 0.01f, 0.5f, 0x314790, kCar + 0x140, trafficCar);
    same("how far it looks ahead", 0.01f, 0.5f, 0x314790, kCar + 0x500, trafficCar);
    same("its lean in a bend", 0.03f, 0.1f, 0x314790, kCar + 0xB4, trafficCar);
    same("its dive", 0.03f, 0.1f, 0x314790, kCar + 0xBC, trafficCar);
    check(G::get(kCar + 0x134) == 1.0f && G::get(kCar + 0x164) == 1.0f && G::get(kCar + 0x168) == 1.0f, "its own values are put back");

    same("a far rival's turn", 0.01f, 1.0f, 0x2CDDA8, kCar + 0x504, starts(0x1EB4924, 1.0f));
    same("a rival's steering", 0.01f, 0.25f, 0x2D0070, kCar + 0x730, starts(kCar + 0x73C, 1.0f));
    const auto counts = [&](uint32_t rate, uint32_t function, uint32_t address) {
        after(rate, 1.0f, function, [](R5900Context&) {});
        return address == kCar + 0x3650 || address == kCar + 0x12D4 ? int(rdram[address]) : G::word(address);
    };
    for (const uint32_t rate : {60u, 144u, 480u}) {
        check(std::abs(counts(rate, 0x2CDDA8, kCar + 0x3650) - 60) <= 1, "steps in a section of the track");
        check(std::abs(counts(rate, 0x2FE070, kCar + 0x2CF8) - 60) <= 1, "steps off the track");
        check(std::abs(counts(rate, 0x2CF008, kCar + 0x3644) - 60) <= 1, "steps under the road");
        check(std::abs(counts(rate, 0x2842E0, kCar + 0x12D4) - 31) <= 1, "steps at rest");
        for (const uint32_t address : {0x1C3600u, 0x2B1070u, 0x2B1290u, 0x2A6A78u, 0x2BA860u, 0x2A0A50u, 0x2A06D0u, 0x2A7C10u}) {
            after(rate, 1.0f, address, [](R5900Context&) {});
            check(runs == 60, "60 updates a second at " + std::to_string(rate));
        }
        after(rate, 1.0f, 0x2E6DB8, [](R5900Context&) {}, 1, 0x2DE388);
        check(runs == 60, "the menus' smoke");
        after(rate, 1.0f, 0x2E6DB8, [](R5900Context&) {});
        check(runs == rate, "other particles are the game's");
    }
    after(480, 1.0f, 0x2B1070, [](R5900Context&) {}, 8);
    check(runs == 60, "eight steps a frame are a console frame");

    // A slam, a shunt that brakes afterwards, then the car's own controls.
    const auto pushed = [&](float brake) {
        return [=, &runtime](R5900Context& ctx) {
            const float direction[4] = {1.0f, 0.0f, 0.0f, 0.0f};
            std::memcpy(&ctx.r[5], direction, sizeof(direction));
            ctx.f[12] = 2.0e6f, ctx.f[13] = brake, ctx.f[14] = 0.22f;
            G::put(kMatrix + 0x20, 1.0f);
            rdram[kCar + 0x14FA] = brake > 0.0f;
            g_ps2RecompiledFunctionTable[0x266C30 >> 2](rdram.data(), &ctx, runtime.get());
        };
    };
    same("the push of a slam", 0.03f, 1.0f, 0x27D160, kCar + 0x508, pushed(0.0f));
    same("a slam's force after a quarter of a second", 0.03f, 0.25f, 0x27D160, kCar + 0x14D4, pushed(0.0f));
    same("the push of a shunt", 0.05f, 1.0f, 0x27D160, kCar + 0x508, pushed(1.0e6f));
    check(rdram[kCar + 0x14FA] == 0 && G::get(kCar + 0x508) > 0.0f, "a shunt brakes once");
    for (const auto [rate, most] : {std::pair{60u, 0.11f}, {480u, 0.11f / 8}}) {
        after(rate, 1.0f / rate, 0x27D748, [](R5900Context&) { G::put(kCar + 0x1394, 1.0f); G::put(kCar + 0x1308, 0.11f); });
        check(closeTo(G::get(kCar + 0x1394), most), "the steering's limit");
    }
    same("the revs down", 0.01f, 0.25f, 0x282DA8, kCar + 0x5C, [](R5900Context&) { G::put(kCar + 0x5C, 700.0f); G::setWord(kCar + 0x74, 3); });
    same("the revs up", 0.01f, 0.25f, 0x282DA8, kCar + 0x5C, [](R5900Context&) { G::put(kCar + 0x5C, -150.0f); G::setWord(kCar + 0x74, 3); });
    for (const auto [share, most] : {std::pair{0.9f, 1.0f}, {0.12f, 0.95f}})
        same("a slow car's turn", 0.02f, 2.0f, 0x265960, kCar + 0x50C, [=](R5900Context&) { G::put(kCar + 0x1338, share); G::put(kCar + 0x1334, most); G::put(kCar + 0x1394, -0.5f); });
    for (const float cosine : {0.2f, 0.95f}) // a rival that rubs a wall, then one that has its nose in it
        for (const uint32_t rate : {60u, 144u, 480u})
            for (const bool rival : {true, false}) {
                after(rate, 0.5f, 0x25D048, [=](R5900Context& ctx) { G::put(kCar + 0xA0, 40.0f); G::setWord(kDriver + 0x2D78, rival); ctx.f[21] = cosine; }, 1, 0x27CCD8);
                // the game multiplies by the factors just before: 30 or so times on the console, eight times more at 480
                const float factor = (1.0f - std::max(cosine - 0.707f, 0.0f) * 0.1f) * (rival ? 0.99f : 1.0f), steps = rate * 0.5f;
                check(std::fabs(G::get(kCar + 0xA0) * std::pow(factor, steps) - 40.0f * std::pow(factor, 30.0f)) < 0.1f,
                      "a car along a wall at " + std::to_string(rate));
            }

    // Wrecks.
    same("aftertouch", 0.01f, 1.0f, 0x27EAB0, kCar + 0x510, starts(kCar + 0x137C, 1.0f));
    same("the wear of a part", 0.01f, 1.0f, 0x290178, kCar + 0x514, starts(0x432F9C, 0.008f));
    same("a wreck's spin in the air", 0.01f, 0.5f, 0x2842E0, kCar + 0xD0, [](R5900Context&) { G::put(kCar + 0xD0, 9.0f); rdram[kCar + 0x10B8] = 1; });
    same("its slide against a body", 0.01f, 0.5f, 0x2842E0, kCar + 0xA0, [](R5900Context&) { G::put(kCar + 0xA0, 9.0f); rdram[kCar + 0x10B8] = rdram[kCar + 0x200] = 1; });
    same("a wreck's wheels", 0.01f, 0.5f, 0x285830, kCar + 0x5BC, [](R5900Context&) { G::put(kCar + 0x5BC, 90.0f); rdram[kCar + 0x1FF] = rdram[kCar + 0x10BA] = 1; });
    after(480, 1.0f / 480, 0x285830, [](R5900Context&) { G::put(kCar + 0x5BC, 90.0f); rdram[kCar + 0x1FF] = rdram[kCar + 0x10BA] = rdram[kCar + 0x10BC] = rdram[kCar + 0x614] = 1; });
    check(closeTo(G::get(kCar + 0x5BC), 90.0f * 0.792f), "the wheels of a wreck that drives at a pile-up are set at each step");
    same("a loose part in the air", 0.01f, 0.5f, 0x2569D8, kCar + 0xD0, [](R5900Context&) { G::put(kCar + 0xD0, 9.0f); rdram[kCar + 0x2CA] = 1; });
    for (const uint32_t rate : {60u, 480u}) {
        const auto slides = [](R5900Context&) { G::put(kCar + 0xA0, 9.0f); G::put(kCar + 0xAC, 9.0f); G::put(kCar + 0xD0, 9.0f); G::put(kCar + 0x1E0, 50.0f); G::put(kCar + 0x160, 1.0f); G::put(kMatrix + 0x10, 1.0f); rdram[kCar + 0x205] = 8; };
        after(rate, 0.25f, 0x25D048, slides, 1, 0x25C3C0); // flat and under 5 m/s after 4 console steps
        check(std::fabs(G::get(kCar + 0xA0) - 9.0f * std::pow(0.855f, 15.0f)) < 0.02f && std::fabs(G::get(kCar + 0xD0) - 9.0f * std::pow(0.95f, 26.5f)) < 0.1f,
              "a part that slides on the ground at " + std::to_string(rate));
        const auto turns = [](R5900Context& ctx) { // a wreck of 800 kg at 1 m/s that turns: the point that touches slides at 4
            const float point[4] = {4.0f, 3.0f, 0.0f, 0.0f}, ground[4] = {0.0f, 1.0f, 0.0f, 0.0f};
            std::memcpy(&ctx.r[6], point, sizeof(point));
            std::memcpy(&ctx.r[7], ground, sizeof(ground));
            G::put(kCar + 0xA0, 1.0f);
            G::put(kCar + 0xAC, 1.0f);
            G::put(kCar + 0x1E0, 800.0f);
            rdram[kCar + 0x205] = 4;
        };
        after(rate, 1.0f / rate, 0x25D048, turns, 1, 0x25C3C0);
        check(G::get(kCar + 0xA0) == 1.0f, "what slides fast for its weight only has the force");
    }
    const auto drives = [](R5900Context&) { G::put(kCar + 0xA0, 5.0f); G::put(kCar + 0xAC, 5.0f); G::put(kCar + 0x10B4, 20.0f); rdram[kCar + 0x10BC] = 1; };
    same("the speed of a car that joins a pile-up", 0.01f, 1.0f, 0x261668, kCar + 0xAC, drives);
    same("its steering", 0.01f, 0.5f, 0x261668, kCar + 0x10B4, drives);
    same("its grip", 0.01f, 1.0f, 0x287A00, kCar + 0x518, [](R5900Context&) {});

    // Particles and sounds.
    for (const uint32_t rate : {60u, 144u, 480u}) {
        after(rate, 1.0f, 0x2E3DE0, [&](R5900Context&) { G::put(kCar + 0x23664, dt); });
        check(G::get(kCar + 0x51C) == 120.0f, "the sparks of a car close to its end"); // two a console step
        after(rate, 1.0f, 0x2B5538, [](R5900Context&) {});
        check(G::get(kCar + 0x524) == 60.0f && G::word(kSteps) == int(rate), "the wobble of the revs");
        after(rate, 0.25f, 0x2C0558, [](R5900Context&) { rdram[kCar + 0x28] = 15; });
        check(rdram[kCar + 0x28] == 0, "a flash's sound may play again after a quarter of a second");
        after(rate, 0.2f, 0x2C0558, [](R5900Context&) { rdram[kCar + 0x28] = 15; });
        check(rdram[kCar + 0x28] >= 2 && rdram[kCar + 0x28] <= 4, "and not before");
    }
    same("the thickness of a slide's smoke", 0.01f, 1.0f, 0x2EB428, kCar + 0x530, [&](R5900Context&) { G::put(kCar + 0x23664, dt); });
    same("its length", 0.01f, 1.0f, 0x2EB428, kCar + 0x520, [&](R5900Context&) { G::put(kCar + 0x23664, dt); });
    same("its sparks", 0.01f, 1.0f, 0x2EB428, kCar + 0x52C, [&](R5900Context&) { G::put(kCar + 0x23664, dt); });
    same("a scrape's volume", 0.03f, 0.05f, 0x2C0370, kCar + 0x34, starts(kCar + 0x34, 0.0f));
    for (const uint32_t function : {0x2B5538u, 0x2B5730u})
        for (const int frame : {1, 2, 4}) {
            after(480, 1.0f, function, [](R5900Context&) {}, frame);
            check(std::fabs(G::get(kCar + 0x528) - 1.0f) < 0.001f, "a second of a sound's timer");
        }
    after(480, 1.0f, 0x2E6660, [](R5900Context&) {}); // f12 is 0
    for (const auto [from, metres] : {std::pair{0x2EB96Cu, 0.3f / 8}, {kReturn, 0.3f}}) {
        R5900Context ctx{};
        G::put(kCar + 0x520, 0.0f);
        ctx.f[12] = 0.3f;
        setReg(ctx, 31, from);
        g_ps2RecompiledFunctionTable[0x2E6660 >> 2](rdram.data(), &ctx, runtime.get());
        check(closeTo(G::get(kCar + 0x520), metres), "the smoke of a slide");
    }

    // The picture: its light, and the trails of what shone during the first sixtieth of a second.
    for (const auto [mode, seconds] : {std::pair{1, 0.05f}, {2, 0.5f}})
        same("the light of another part of the track", 0.01f, seconds, 0x149038, kCar + 0x20,
             [mode = mode](R5900Context&) { G::put(kCar + 0x2C, 1.0f); G::setWord(kCar + 0x3C, mode); });
    for (const uint32_t rate : {60u, 120u, 480u}) {
        constexpr uint32_t kKeep = 0x300000, kAdd = kKeep + 0xA0, kStack = 0x310000;
        rdram.assign(PS2_RAM_SIZE, 0);
        ps2x::setVBlankRate(rate == 60 ? 0 : rate);
        G::put(kCar + 8, 0.9f); // 106 parts of 128
        rdram[kCar + 0xC] = 1;
        G::setWord(0x43ECE0, 0x3200);
        G::setWord(kFrameSteps, 1);
        float kept = 0.0f;
        for (int step = 1; step <= int(rate / 6); ++step) {
            G::setWord(kSteps, step);
            G::setWord(0x432B48, kKeep);
            for (const uint32_t function : {0x1AD968u, 0x1ADBD8u}) {
                R5900Context ctx{};
                const uint32_t arguments[] = {kCar, 640, 448, 64, 32, 0xEE, 5, 0};
                for (int i = 0; i < 8; ++i)
                    setReg(ctx, 4 + i, arguments[i]);
                setReg(ctx, 29, kStack);
                setReg(ctx, 31, kReturn);
                g_ps2RecompiledFunctionTable[function >> 2](rdram.data(), &ctx, runtime.get());
            }
            float fresh = step <= int(rate / 60) ? 1.0f : 0.0f;
            const auto buffer = [&](uint64_t block) -> float& { return block == 0x3200 ? kept : fresh; };
            float& to = buffer((G::wide(kKeep + 0x10) & 0x1FF) << 5);
            const float from = buffer(G::wide(kKeep + 0x20) & 0x3FFF) * float(G::wide(kKeep + 0x70) & 0xFF) / 128.0f;
            const uint64_t alpha = G::wide(kKeep + 0x60);
            const float fixed = float(alpha >> 32) / 128.0f;
            to = (alpha & 0xFF) == 0x29 ? to * fixed + from : from * fixed + to;
            const float seen = buffer(G::wide(kAdd + 0x20) & 0x3FFF), console = std::pow(106.0f / 128.0f, float((step - 1) * 60 / int(rate)));
            check(std::fabs(seen - console) < 0.001f, "a light's trail at " + std::to_string(rate) + ": " + std::to_string(seen) + " for " + std::to_string(console));
            if (step * 60 % int(rate) == 0)
                check(G::wide(kKeep + 0x90) == 0x00100020 && G::wide(kAdd + 0x90) == 0x02000400, "a console frame draws as the game does");
            else
                check(G::wide(kKeep + 0x90) == 0x02100410 && G::wide(kKeep + 0x98) == 0x00100020 && G::wide(kAdd + 0x90) == 0x017802F8, "the others from one buffer to the other");
        }
    }
    same("the engine's sound in a jump", 0.01f, 0.5f, 0x2B5730, kCar + 0x6EA4, [](R5900Context&) { G::put(kCar + 0x6EA4, 1.0f); rdram[kCar + 0x6EA1] = 1; });

    ps2x::setVBlankRate(0);
    for (const uint32_t address : addresses)
        g_ps2RecompiledFunctionTable[address >> 2] = nullptr;
}

// The triggers as pedals: src/burnout_pedals.cpp.
void testPedals() {
    constexpr uint32_t kAccelerator = 0x214FC8, kBrake = 0x215090, kDrive = 0x27D748;
    constexpr uint32_t kControls = 0x200000, kCar = 0x210000, kReturn = 0x279E00;
    const auto runtime = std::make_unique<PS2Runtime>();
    for (const uint32_t address : {kAccelerator, kBrake, kDrive})
        runtime->registerFunction(address, [](uint8_t*, R5900Context* ctx, PS2Runtime*) {
            ctx->f[0] = 0.75f; // the game's own reading
            ctx->pc = getRegU32(ctx, 31);
        });
    burnout::installPedals(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    R5900Context ctx{};
    const auto call = [&](uint32_t address, uint32_t a0) {
        ctx.pc = 0;
        setReg(ctx, 4, a0);
        setReg(ctx, 31, kReturn);
        g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
        check(ctx.pc == kReturn, "a pedal returns to the game");
        return ctx.f[0];
    };
    const auto put = [&](uint32_t address, float value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); };
    const auto get = [&](uint32_t address) { float value = 0.0f; std::memcpy(&value, rdram.data() + address, sizeof(value)); return value; };
    put(0x4915C0, 12.5f);
    ps2x::triggerPedals() = {};
    check(call(kAccelerator, kControls) == 0.75f && call(kBrake, kControls) == 0.75f, "without a trigger the game reads its buttons");
    put(kCar + 0x13A4, 0.75f);
    put(kCar + 0x138C, 1.0f);
    call(kDrive, kCar);
    check(get(kCar + 0x138C) == 1.0f && get(kControls + 0x164) == 0.0f, "and its throttle stands");
    ps2x::triggerPedals() = {0.5f, 0.25f};
    check(call(kAccelerator, kControls) == 0.5f && call(kBrake, kControls) == 0.25f, "the triggers are the pedals");
    check(get(kControls + 0x164) == 12.5f, "and an input of the player");
    call(kDrive, kCar);
    check(get(kCar + 0x138C) == 1.0f, "another car keeps its throttle");
    put(kCar + 0x13A4, 0.5f);
    call(kDrive, kCar);
    check(get(kCar + 0x138C) == 0.5f, "the player's throttle is what the trigger asks for");
    put(kCar + 0x138C, 1.0f);
    call(kDrive, kCar);
    check(get(kCar + 0x138C) == 1.0f, "once, whatever the cars that follow");
    ps2x::triggerPedals() = {};
}

// Stand-in for the game functions wrapped by src/burnout_scene.cpp: what they find when they run.
struct SceneSeen {
    uint8_t halfRate = 0, bloom = 0, blur = 0;
    int32_t governor = 0;
    float distances[5] = {}, f12 = 0.0f, f13 = 0.0f, stepTime = 0.0f;
};
SceneSeen g_scene;

void sceneStub(uint8_t* rdram, R5900Context* ctx, PS2Runtime*) {
    g_scene = {rdram[0x51B927], rdram[0x43E818], rdram[0x43E81A]};
    std::memcpy(&g_scene.governor, rdram + 0x51B92C, sizeof(g_scene.governor));
    std::memcpy(g_scene.distances, rdram + 0x43E820, sizeof(g_scene.distances));
    g_scene.f12 = ctx->f[12];
    g_scene.f13 = ctx->f[13];
    std::memcpy(&g_scene.stepTime, rdram + 0x4915BC, sizeof(g_scene.stepTime));
}

void testScene() {
    constexpr uint32_t kPreSimulation = 0x208FA8, kRace = 0x31B888, kFrontEnd = 0x31BE58, kInstances = 0x1AEF98,
                       kShake = 0x157948, kDucker = 0x2BCA58, kAngle = 0x1F60E0;
    constexpr uint32_t kWrapped[] = {kPreSimulation, kRace, kFrontEnd, kInstances, kShake, kDucker, kAngle};
    const auto runtime = std::make_unique<PS2Runtime>();
    for (const uint32_t address : kWrapped)
        runtime->registerFunction(address, &sceneStub);
    burnout::installScene(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    R5900Context ctx{};
    const auto call = [&](uint32_t address) {
        g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
    };
    const float stock[5] = {15.0f, 30.0f, 60.0f, 20.0f, 80.0f};
    std::memcpy(rdram.data() + 0x412A48, stock, sizeof(stock));
    ps2x::HostSettings& settings = ps2x::hostSettings();
    const ps2x::HostSettings saved = settings;

    // A crash: the event's logic asks for the half rate with governor type 0.
    const auto crash = [&](int32_t players, bool smooth) {
        settings.smoothCrashes = smooth;
        rdram[0x51B927] = 1;
        std::memset(rdram.data() + 0x51B92C, 0, 4);
        std::memcpy(rdram.data() + 0x1E87A10, &players, sizeof(players));
        call(kPreSimulation);
    };
    // What moves by one step a frame: a frame has two in a crash on the console, one here.
    const auto oneStep = [&](float share, const char* what) {
        const int32_t steps = 1;
        const float stepTime = 0.25f;
        float after = 0.0f;
        std::memcpy(rdram.data() + 0x51B944, &steps, sizeof(steps));
        std::memcpy(rdram.data() + 0x4915BC, &stepTime, sizeof(stepTime));
        setReg(ctx, 4, 0x100000);
        ctx.f[12] = 1.0f;
        call(kShake);
        check(g_scene.f12 == share, what);
        call(kDucker);
        std::memcpy(&after, rdram.data() + 0x4915BC, sizeof(after));
        check(g_scene.stepTime == 0.25f * share && after == 0.25f, what);
    };
    crash(1, true);
    check(g_scene.halfRate == 0 && g_scene.governor == 1, "a crash keeps the race's frame rate and governor");
    oneStep(0.5f, "a smooth crash shakes and quietens at the console's speed");
    crash(1, false);
    oneStep(1.0f, "a crash at half the rate moves as the game says");
    check(g_scene.halfRate == 1 && g_scene.governor == 0, "smooth_crashes = false leaves the console's half rate");
    crash(2, true);
    check(g_scene.halfRate == 1 && g_scene.governor == 0, "split screen keeps its half rate");

    const int rounding = std::fegetround();
    std::fesetround(FE_TOWARDZERO); // as the game thread
    for (const uint32_t render : {kRace, kFrontEnd}) {
        settings.detailDistance = 100;
        settings.bloom = settings.motionBlur = true;
        call(render);
        check(g_scene.bloom == 1 && g_scene.blur == 1 && std::memcmp(g_scene.distances, stock, sizeof(stock)) == 0,
              "the default scene is the console's");
        settings.detailDistance = 400;
        settings.bloom = settings.motionBlur = false;
        call(render);
        call(render);
        check(g_scene.bloom == 0 && g_scene.blur == 0 && g_scene.distances[0] == 60.0f && g_scene.distances[4] == 320.0f,
              "the switches and the distances follow the settings, once however many frames are drawn");
    }
    std::fesetround(rounding);
    ctx.f[12] = 200.0f;
    ctx.f[13] = 1000.0f;
    call(kInstances);
    check(g_scene.f12 == 800.0f && g_scene.f13 == 4000.0f, "scenery keeps its detailed models further away");
    ctx.f[12] = 200.0f;
    ctx.f[13] = 500.0f;
    call(kInstances);
    check(g_scene.f12 == 500.0f && g_scene.f13 == 2000.0f, "but not where its loop has dropped them already");

    // The angle of view behind the car, for each player: views in use, then the blend between two.
    const auto put = [&](uint32_t address, auto value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); };
    for (uint32_t player = 0; player < 2; ++player) {
        const uint32_t manager = 0x4BAA30 + player * 0x1EF0, viewport = 0x43E880 + player * 0xA0;
        put(viewport + 0x68, manager + 0x4D0);
        const auto angle = [&](int wanted, uint64_t inUse, float degrees) {
            settings.fieldOfView = wanted;
            put(manager + 0x1EB0, inUse);
            setReg(ctx, 4, viewport);
            ctx.f[12] = degrees;
            call(kAngle);
            return g_scene.f12;
        };
        const auto close = [](float a, float b) { return std::fabs(a - b) < 0.01f; };
        constexpr uint64_t kBehind = 1ull << 9, kFurther = 1ull << 10, kBlend = 1ull << 24, kTakedown = 1ull << 5;
        check(angle(90, kBehind, 90.0f) == 90.0f && angle(90, kBlend, 97.3f) == 97.3f, "the original field of view is exact");
        check(close(angle(120, kBehind, 90.0f), 120.0f) && close(angle(100, kFurther, 90.0f), 100.0f), "field_of_view is the angle behind the car");
        check(angle(120, kBehind, 114.0f) > 135.0f && g_scene.f12 < 145.0f, "speed widens it further");
        check(angle(120, kTakedown, 60.0f) == 60.0f && angle(120, 0, 60.0f) == 60.0f, "the other views keep their own");
        put(manager + 0x1AD8, 10.0f); // from the car to a takedown in a quarter of a second
        put(manager + 0x1ADC, 0.25f);
        put(manager + 0x1AE8, 9u);
        put(manager + 0x1AEC, 5u);
        put(manager + 0x1AE4, 10.0f);
        check(close(angle(120, kBlend, 90.0f), 120.0f), "a blend starts from the wider view");
        put(manager + 0x1AE4, 10.125f);
        check(angle(120, kBlend, 75.0f) > 80.0f && g_scene.f12 < 105.0f, "it is between the two on the way");
        put(manager + 0x1AE4, 10.25f);
        check(close(angle(120, kBlend, 60.0f), 60.0f), "and ends at the other view's own angle");
        put(manager + 0x1AE8, 31u); // from the start of a race to the car
        put(manager + 0x1AEC, 9u);
        put(manager + 0x1AE4, 10.0f);
        check(close(angle(120, kBlend, 80.0f), 80.0f), "a race starts from its own first view");
    }
    setReg(ctx, 4, 0x43EBC0);
    ctx.f[12] = 30.0f;
    call(kAngle);
    check(g_scene.f12 == 30.0f, "the other viewports keep their own");

    settings = saved;
    for (const uint32_t address : kWrapped)
        g_ps2RecompiledFunctionTable[address >> 2] = nullptr;
}

// Stand-ins for the 2D renderer: a scene begins its packet, then draws, and the packet leaves.
constexpr uint32_t kHudPacket = 0x48C860, kHudPacketEnd = 0x48E840;
std::vector<float> g_hudX; // of the vertices sent, in pixels of the 640 of the screen

// Stand-ins for the glow's and the blur's functions, which write GS packets from the pointer 0x432B48 on.
struct Quad {
    uint64_t low, high;
};
constexpr uint32_t kEffectPacket = 0x200000;

void addQuads(uint8_t* rdram, std::initializer_list<Quad> quads) {
    uint32_t to = 0;
    std::memcpy(&to, rdram + 0x432B48, sizeof(to));
    std::memcpy(rdram + to, std::data(quads), quads.size() * sizeof(Quad));
    to += static_cast<uint32_t>(quads.size() * sizeof(Quad));
    std::memcpy(rdram + 0x432B48, &to, sizeof(to));
}

// Sprites, a corner a quadword (UV and XYZ2): two that go on from one another.
void addSprites(uint8_t* rdram) {
    addQuads(rdram, {{2ull | 1ull << 58 | 4ull << 60, 0x5353}, {0, 0}, {512ull | 256 << 16, 256ull | 128 << 16}, {512, 256}, {1024ull | 256 << 16, 512ull | 128 << 16}});
}

void brightStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    for (uint64_t i = 0; i < 128; ++i)
        addQuads(rdram, {{i == 10 ? 0x4000ull << 20 : 0x1000 + i, i == 26 ? 0x2000ull : 0x42ull}});
}

void shrinkStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    addQuads(rdram, {{3ull | 1ull << 60, 0xE}, {1, 0x06}, {0x16B, 0x4C}, {2, 0x14}});
    addSprites(rdram);
}

int g_blurZooms = 3;
void blendStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    addQuads(rdram, {{1ull | 1ull << 60, 0xE}, {3, 0x47}});
    addSprites(rdram);
    addQuads(rdram, {{1ull | 1ull << 60, 0xE}, {4, 0x06}});
    for (int i = 0; i < g_blurZooms; ++i)
        addSprites(rdram);
    addQuads(rdram, {{1ull | 1ull << 60, 0xE}, {5, 0x42}});
    addSprites(rdram);
}

// The haze's two functions: registers with FRAME third, then sprites of two quadwords.
void hazeStub(uint8_t* rdram, uint32_t registers, uint32_t sprites, uint64_t frame) {
    for (uint32_t i = 0; i < registers + sprites * 2; ++i)
        addQuads(rdram, {{i == 2 ? frame : i, i == 2 ? 0x4Cull : 0x42ull}});
}
void hazeDepthStub(uint8_t* rdram, R5900Context*, PS2Runtime*) { hazeStub(rdram, 12, 40, 0x3FFF020A0046); }
void hazeDrawStub(uint8_t* rdram, R5900Context*, PS2Runtime*) { hazeStub(rdram, 10, 20, 0xFF000000000A0046); }
// Shrinks depth for a wreck's smoke: 13 quadwords, TEX0 seventh (a texture of 1024 by 1024) and CLAMP ninth, then 12 strips of two.
void smallDepthStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    for (uint32_t i = 0; i < 13 + 12 * 2; ++i)
        addQuads(rdram, {{i == 6 ? 0x2AB129A40ull : i == 8 ? 0xFFC00FFC00Aull : i, i == 6 ? 0x06ull : i == 8 ? 0x08ull : 0x42ull}});
}

void testEffects() {
    constexpr uint32_t kBright = 0x1ACD48, kShrink = 0x1BA688, kBlend = 0x1BB348, kHazeDepth = 0x1A8EC0, kHaze = 0x1A9490, kSmallDepth = 0x1C2520, kStack = 0x100000;
    const auto runtime = std::make_unique<PS2Runtime>();
    runtime->registerFunction(kBright, &brightStub);
    runtime->registerFunction(kShrink, &shrinkStub);
    runtime->registerFunction(kBlend, &blendStub);
    runtime->registerFunction(kHazeDepth, &hazeDepthStub);
    runtime->registerFunction(kHaze, &hazeDrawStub);
    runtime->registerFunction(kSmallDepth, &smallDepthStub);
    burnout::installEffects(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    const auto put32 = [&](uint32_t address, uint32_t value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); };
    R5900Context ctx{};
    const auto call = [&](uint32_t address, std::initializer_list<uint32_t> arguments) {
        int reg = 4;
        for (const uint32_t value : arguments)
            setReg(ctx, reg++, value);
        setReg(ctx, 29, kStack);
        g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
    };
    // The packet from kEffectPacket to the pointer: its quadwords, the pages drawn into and the sprites drawn.
    size_t quads = 0;
    std::vector<uint64_t> targets;
    size_t sprites = 0;
    const auto read = [&] {
        uint32_t to = 0;
        std::memcpy(&to, rdram.data() + 0x432B48, sizeof(to));
        quads = (to - kEffectPacket) / sizeof(Quad);
        targets.clear();
        sprites = 0;
        std::vector<Quad> packet(quads);
        std::memcpy(packet.data(), rdram.data() + kEffectPacket, quads * sizeof(Quad));
        size_t at = 0;
        while (at < quads) {
            const uint64_t tag = packet[at++].low, loops = tag & 0x7FFF;
            if (tag >> 58 & 3) {
                sprites += loops;
                at += loops * 2;
                continue;
            }
            for (uint64_t i = 0; i < loops && at < quads; ++i, ++at)
                if (packet[at].high == 0x4C)
                    targets.push_back(packet[at].low);
        }
        return at == quads;
    };
    // A picture of 640 x 448, its depth buffer at page 0xD2, the half-size glow at 0xEE and the kept one at 0x15E.
    const auto glow = [&](uint32_t players) {
        put32(0x1E87A10, players);
        put32(0x432B48, kEffectPacket);
        put32(0x43ECE0, 0x15E << 5);
        put32(kStack, 0xEE);
        put32(kStack + 8, 5);
        call(kBright, {0x43EA20, 640, 448, 0, 0, 0x46, 10, 0xD2});
    };
    glow(1);
    check(read() && quads == 47, "the glow's first step is written again in two halves");
    check(targets.size() == 1 && targets[0] == (0xFF000000ull << 32 | 1ull << 31 | 1 << 23 | 10 << 16 | 0x118),
          "the glow's first step is drawn at the end of the depth buffer, without its top byte");
    glow(2);
    read();
    check(quads == 128, "the glow stays the console's in split screen");

    const auto blur = [&](uint32_t players, int zooms) {
        put32(0x1E87A10, players);
        g_blurZooms = zooms;
        const Quad colour{0x1234, 0x01};
        std::memcpy(rdram.data() + kEffectPacket - 0x20, &colour, sizeof(colour));
        put32(0x432B48, kEffectPacket);
        put32(kStack, 448);
        call(kShrink, {0x43E900, 0, 10, 0x16B, 5, 0, 0, 640});
        call(kBlend, {0x43E900});
    };
    blur(1, 3);
    check(read() && sprites == 10, "the blur's sprites that go on from one another are one at both ends");
    check(targets == std::vector<uint64_t>{0xFF000000ull << 32 | 5 << 16 | 0x13B, 0xFF000000ull << 32 | 5 << 16 | 0x16B,
                                           0xFF000000ull << 32 | 5 << 16 | 0x13B, 0xFF000000ull << 32 | 5 << 16 | 0x16B},
          "each zoom of the blur goes from one buffer to the other and the last ends in the game's");
    blur(1, 2);
    read();
    check(sprites == 10 && targets.size() == 1 && targets[0] == 0x16B, "a blur packet of another shape stays as it is");
    blur(2, 3);
    read();
    check(sprites == 12 && targets.size() == 1, "the blur stays the console's in split screen");

    const auto frameOf = [&](uint32_t function, std::initializer_list<uint32_t> arguments) {
        put32(0x432B48, kEffectPacket);
        call(function, arguments);
        uint64_t frame = 0;
        std::memcpy(&frame, rdram.data() + kEffectPacket + 2 * sizeof(Quad), sizeof(frame));
        return frame;
    };
    check(frameOf(kHazeDepth, {0x46, 10, 0xD2, 0, 0, 640, 448}) == (0x3FFF020A0046 | 1ull << 30) &&
              frameOf(kHaze, {0x100000, 0, 0, 640, 448, 0x46, 10, 0xD2}) == (0xFF000000000A0046 | 1ull << 30),
          "both draws of the haze say that depth can be read for alpha");

    constexpr uint32_t kSmallPicture = 0x100100;
    put32(kSmallPicture, 160);
    put32(kSmallPicture + 4, 112);
    put32(0x432B48, kEffectPacket);
    call(kSmallDepth, {kSmallPicture, 0, 0, 0, 0, 0, 4});
    uint64_t tex0 = 0, clamp = 0;
    std::memcpy(&tex0, rdram.data() + kEffectPacket + 6 * sizeof(Quad), sizeof(tex0));
    std::memcpy(&clamp, rdram.data() + kEffectPacket + 8 * sizeof(Quad), sizeof(clamp));
    check(tex0 == 0x26B129A40ull && clamp == (0xFFC00Aull | 447ull << 34), "the depth that a wreck's smoke is drawn against is read as the picture's 448 lines");
}

void hudVertices(uint8_t* rdram, int count, float x) {
    uint32_t end = 0;
    std::memcpy(&end, rdram + kHudPacketEnd, 4);
    // One register written by its address, then a strip: a colour and a place for each vertex.
    const uint64_t head[4] = {1ull | (1ull << 60), 0xE, 5, 6};
    const uint64_t strip[2] = {static_cast<uint64_t>(count) | (1ull << 58) | (2ull << 60), 0x51};
    std::memcpy(rdram + end, head, sizeof(head));
    std::memcpy(rdram + end + 32, strip, sizeof(strip));
    end += 48;
    for (int i = 0; i < count; ++i, end += 16) {
        const uint64_t vertex[2] = {0x80808080, 0xABCD0000ull | static_cast<uint64_t>((1728.0f + x) * 16.0f)};
        std::memcpy(rdram + end, vertex, sizeof(vertex));
    }
    std::memcpy(rdram + kHudPacketEnd, &end, 4);
}

void hudBeginStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    std::memcpy(rdram + kHudPacketEnd, &kHudPacket, 4);
}

void hudBandStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    for (const int count : {6, 4, 4, 4})
        hudVertices(rdram, count, 640.0f);
}

void hudSendStub(uint8_t* rdram, R5900Context*, PS2Runtime*) {
    uint32_t end = 0;
    std::memcpy(&end, rdram + kHudPacketEnd, 4);
    for (uint32_t at = kHudPacket; at < end;) {
        at += 32;
        const uint32_t count = rdram[at];
        at += 16;
        for (uint32_t i = 0; i < count; ++i, at += 16) {
            uint32_t place = 0;
            std::memcpy(&place, rdram + at + 8, 4);
            check(place >> 16 == 0xABCD, "a vertex keeps its line");
            g_hudX.push_back(static_cast<float>(place & 0xFFFF) / 16.0f - 1728.0f);
        }
    }
    std::memcpy(rdram + kHudPacketEnd, &kHudPacket, 4);
}

void hudSceneStub(uint8_t*, R5900Context*, PS2Runtime*) {}

void testHud() {
    constexpr uint32_t kScene = 0x1F0820, kBegin = 0x1F1138, kBand = 0x228B00, kSend = 0x1F0CC8;
    constexpr uint32_t kDisplay = 0x1C923B8, kSong = 0x441000, kRoot = 0x100000, kLink = 0x100100, kChildLink = 0x100200;
    const auto runtime = std::make_unique<PS2Runtime>();
    runtime->registerFunction(kScene, &hudSceneStub);
    runtime->registerFunction(kBegin, &hudBeginStub);
    runtime->registerFunction(kBand, &hudBandStub);
    runtime->registerFunction(kSend, &hudSendStub);
    burnout::installHud(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    R5900Context ctx{};
    const auto call = [&](uint32_t address) {
        g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
    };
    const auto put = [&](uint32_t address, auto value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); };
    // The display's root, a part of it (at 610, 30 from the right side) and what the part holds (8
    // to its right), each with the scale and the place on the screen of the game.
    put(kDisplay + 0x14, kRoot);
    put(kRoot + 0x40, 1.0f);
    put(kRoot + 0x4C, 1.0f);
    put(kRoot + 0x74, kLink);
    put(kLink + 8, 610.0f);
    put(kLink + 8 + 0x10, 1.0f);
    put(kLink + 8 + 0x40, 1.0f);
    put(kLink + 8 + 0x4C, 1.0f);
    put(kLink + 8 + 0x74, kChildLink);
    put(kChildLink + 8, 8.0f);
    put(kChildLink + 8 + 0x10, 1.0f);
    ps2x::HostSettings& settings = ps2x::hostSettings();
    const ps2x::HostSettings saved = settings;
    const auto draw = [&](uint32_t scene, bool wide, bool stretched, int32_t players, uint32_t caller, float x = 610.0f) {
        rdram[0x43E7CD] = wide ? 1 : 0;
        settings.stretchedHud = stretched;
        put(0x1C92068 + 0x758, players);
        put(kLink + 8, x);
        put(kLink + 8 + 0x50, x); // as 0x1EC7E8 leaves them, just before the packet
        put(kChildLink + 8 + 0x50, x + 8.0f);
        g_hudX.clear();
        setReg(ctx, 4, scene);
        call(kScene);
        setReg(ctx, 31, caller);
        call(kBegin);
        for (const uint32_t frame : {kLink + 8, kChildLink + 8}) {
            float x = 0.0f;
            std::memcpy(&x, rdram.data() + frame + 0x50, 4);
            hudVertices(rdram.data(), 1, x);
        }
        call(kBand);
        hudVertices(rdram.data(), 1, 320.0f);
        call(kSend);
        hudVertices(rdram.data(), 1, 0.0f); // a second packet of the scene
        call(kSend);
        check(g_hudX.size() == 22, "every vertex leaves");
    };
    const auto original = [&] {
        return g_hudX[0] == 610.0f && g_hudX[1] == 618.0f && g_hudX[20] == 320.0f && g_hudX[21] == 0.0f;
    };
    constexpr uint32_t kFromScene = 0x1F0860;
    draw(kDisplay, true, false, 1, kFromScene);
    check(std::fabs(g_hudX[0] - 617.5f) < 0.1f, "a part keeps its distance from the side of the screen, in its proportions");
    check(std::fabs(g_hudX[1] - g_hudX[0] - 6.0f) < 0.13f, "what a part holds follows it, three quarters as wide");
    check(g_hudX[20] == 320.0f && g_hudX[21] == 80.0f, "the rest comes closer to the middle, in every packet");
    check(std::all_of(g_hudX.begin() + 2, g_hudX.begin() + 20, [](float x) { return x == 640.0f; }),
          "the black bands still reach the sides");
    const auto placeOf = [&](float x) {
        draw(kDisplay, true, false, 1, kFromScene, x);
        return g_hudX[0];
    };
    check(std::fabs(placeOf(30.0f) - 22.5f) < 0.1f && std::fabs(placeOf(50.0f) - 37.5f) < 0.1f, "a driving message bounces by its share at the left side");
    check(std::fabs(placeOf(246.0f) - 264.5f) < 0.1f, "and flies to the middle");
    check(placeOf(-40.0f) < 0.0f && placeOf(720.0f) > 640.0f, "what waits outside of the screen stays outside");
    put(0x1C939A4, kLink + 8); // the frame of the big messages
    for (const float x : {29.0f, 67.0f, 82.0f, 200.0f})
        check(std::fabs(placeOf(x) - (320.0f + (x - 320.0f) * 0.75f)) < 0.1f, "a big message stays centred");
    check(placeOf(-80.0f) < 0.0f && placeOf(720.0f) > 640.0f, "a big message waits outside of the screen");
    put(0x1C939A4, 0u);
    draw(kDisplay, true, true, 1, kFromScene);
    check(original(), "stretched_hud = true leaves the console's display");
    draw(kDisplay, false, false, 1, kFromScene);
    check(original(), "4:3 leaves the display alone");
    draw(kDisplay, true, false, 2, kFromScene);
    check(original(), "split screen keeps the console's display");
    draw(0x500000, true, false, 1, kFromScene);
    check(original(), "the other scenes are the console's");
    draw(kDisplay, true, false, 1, 0x1A2A00);
    check(original(), "what is drawn without a scene is the console's");
    draw(kDisplay, true, false, 1, 0x1A2BA0);
    check(g_hudX[0] == 537.5f && g_hudX[20] == 320.0f && g_hudX[21] == 80.0f, "the loading screen's word comes closer to the middle");
    draw(kSong, true, false, 1, kFromScene);
    check(g_hudX[21] == 0.0f && g_hudX[20] == 240.0f, "the song's title stays on the left");

    settings = saved;
    for (const uint32_t address : {kScene, kBegin, kBand, kSend})
        g_ps2RecompiledFunctionTable[address >> 2] = nullptr;
}

void menuPieceStub(uint8_t*, R5900Context*, PS2Runtime*) {}

void testMenuPieces() {
    constexpr uint32_t kDraw = 0x1E9CE0, kDrawn = 0x100000, kPieces = 0x100100, kData = 0x100200, kPoints = 0x100300, kMatrix = 0x100400;
    const auto runtime = std::make_unique<PS2Runtime>();
    runtime->registerFunction(kDraw, &menuPieceStub);
    burnout::installHud(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    R5900Context ctx{};
    const auto put = [&](uint32_t address, auto value) { std::memcpy(rdram.data() + address, &value, sizeof(value)); };
    using Matrix = std::array<float, 6>;
    const Matrix slanted{1.0f, -0.125f, 0.0f, 1.0f, 40.0f, 60.0f};
    ps2x::HostSettings& settings = ps2x::hostSettings();
    const ps2x::HostSettings saved = settings;
    settings.stretchedHud = false;
    rdram[0x43E7CD] = 1;
    put(kDrawn, kPieces);
    put(kDrawn + 4, int16_t{1});
    put(kPieces + 8, kData);
    const auto draw = [&](uint32_t caller = 0x247020u) {
        put(kMatrix, slanted);
        setReg(ctx, 5, kDrawn);
        setReg(ctx, 6, kMatrix);
        setReg(ctx, 31, caller);
        g_ps2RecompiledFunctionTable[kDraw >> 2](rdram.data(), &ctx, runtime.get());
        Matrix m{};
        std::memcpy(m.data(), rdram.data() + kMatrix, sizeof(m));
        return m;
    };
    const auto at = [](const Matrix& m, float px, float py) {
        return std::array<float, 2>{m[0] * px + m[2] * py + m[4], m[1] * px + m[3] * py + m[5]};
    };
    // A text in a box at 8, 200 wide, aligned on the left, the middle or the right.
    put(kPieces + 4, 2u);
    put(kData, 8.0f);
    put(kData + 8, 200.0f);
    for (const uint8_t align : {0, 1, 2}) {
        rdram[kData + 0x2A] = align;
        const float still = 8.0f + 100.0f * align;
        const Matrix m = draw();
        check(at(m, still, 0.0f) == at(slanted, still, 0.0f), "a menu's text stays where it is aligned");
        check(at(m, still + 40.0f, 0.0f) == at(slanted, still + 30.0f, 0.0f), "three quarters as wide, on its line");
        check(at(m, still, 16.0f)[1] - at(m, still, 0.0f)[1] == 16.0f, "and as high");
    }
    // A picture of 64 x 32.
    put(kPieces + 4, 1u);
    put(kData, kPoints);
    put(kData + 4, int16_t{2});
    const auto size = [&](float width, float height) {
        put(kPoints, std::array<float, 4>{0.0f, 0.0f, width, height});
        return draw();
    };
    const Matrix small = size(64.0f, 32.0f);
    check(at(small, 0.0f, 0.0f) == std::array<float, 2>{48.0f, 60.0f} && at(small, 64.0f, 32.0f) == std::array<float, 2>{96.0f, 84.0f},
          "a small picture gets its shape back around its middle");
    check(size(640.0f, 32.0f) == slanted && size(32.0f, 200.0f) == slanted, "the art of a page still crosses the screen");
    size(64.0f, 32.0f);
    check(draw(0x1EA3A8) == slanted, "a mask stays");
    settings.stretchedHud = true;
    check(draw() == slanted, "stretched_hud = true leaves the console's menus");
    settings.stretchedHud = false;
    rdram[0x43E7CD] = 0;
    check(draw() == slanted, "4:3 leaves the menus alone");
    settings = saved;
    g_ps2RecompiledFunctionTable[kDraw >> 2] = nullptr;
}

// Stand-ins for the front end's Apt step 0x2462F0 (records f12 and dt), its pad input 0x248208
// (stores g_apt.input as FEInputId) and its page logic 0x247C88 (counts its calls).
struct AptSeen {
    float f12 = 0.0f, dt = 0.0f;
    uint32_t input = 0;
    int pages = 0;
};
AptSeen g_apt;

void aptStepStub(uint8_t* rdram, R5900Context* ctx, PS2Runtime*) {
    g_apt.f12 = ctx->f[12];
    std::memcpy(&g_apt.dt, rdram + 0x4915BC, sizeof(float));
}
void aptInputStub(uint8_t* rdram, R5900Context* ctx, PS2Runtime*) {
    std::memcpy(rdram + getRegU32(ctx, 4), &g_apt.input, sizeof(g_apt.input));
}
void aptPagesStub(uint8_t*, R5900Context*, PS2Runtime*) {
    ++g_apt.pages;
}

void testAptPace() {
    constexpr uint32_t kStep = 0x2462F0, kInput = 0x248208, kPages = 0x247C88, kInputId = 0x1CA5480;
    const auto runtime = std::make_unique<PS2Runtime>();
    runtime->registerFunction(kStep, &aptStepStub);
    runtime->registerFunction(kInput, &aptInputStub);
    runtime->registerFunction(kPages, &aptPagesStub);
    burnout::installFrameRate(*runtime);
    std::vector<uint8_t> rdram(PS2_RAM_SIZE, 0);
    R5900Context ctx{};
    const auto call = [&](uint32_t address) {
        g_ps2RecompiledFunctionTable[address >> 2](rdram.data(), &ctx, runtime.get());
    };
    const auto setDt = [&](float dt) { std::memcpy(rdram.data() + 0x4915BC, &dt, sizeof(dt)); };
    const auto dtNow = [&] {
        float dt = 0.0f;
        std::memcpy(&dt, rdram.data() + 0x4915BC, sizeof(dt));
        return dt;
    };
    const auto inputNow = [&] {
        uint32_t input = 0;
        std::memcpy(&input, rdram.data() + kInputId, sizeof(input));
        return input;
    };
    // One frame as 0x208390 makes it: the step, which calls the input, then the page logic.
    const auto frame = [&](float f12, uint32_t input) {
        ctx.f[12] = f12;
        setReg(ctx, 4, 0x1CA5370);
        call(kStep);
        g_apt.input = input;
        setReg(ctx, 4, kInputId);
        call(kInput);
        setReg(ctx, 4, 0x1CA5370);
        setReg(ctx, 31, 0x246378);
        ctx.pc = kPages;
        call(kPages);
    };

    ps2x::setVBlankRate(0);
    setDt(1.0f / 30.0f);
    frame(1.0f / 30.0f, 0);
    check(g_apt.f12 == 1.0f / 30.0f && g_apt.pages == 1, "without a VBlank rate Apt gets every front-end step");

    // Front end at 240: 120 steps a second, Apt and its pages run on every fourth with 1/30 s.
    ps2x::setVBlankRate(240);
    setDt(1.0f / 120.0f);
    g_apt.pages = 0;
    int pagesBefore = 0;
    bool paced = true;
    for (int i = 1; i <= 8; ++i) {
        frame(1.0f / 120.0f, i == 1 ? 5u : i == 8 ? 7u : 0u);
        const bool due = i % 4 == 0;
        paced = paced && g_apt.f12 == (due ? 1.0f / 30.0f : 0.0f) && g_apt.dt == (due ? 1.0f / 30.0f : 1.0f / 120.0f) &&
                g_apt.pages == pagesBefore + (due ? 1 : 0) && dtNow() == 1.0f / 120.0f;
        if (!due)
            paced = paced && ctx.pc == 0x246378;
        if (i == 4)
            check(inputNow() == 5, "a press between two console steps is the next console step's FEInputId");
        if (i == 8)
            check(inputNow() == 7, "a press on a console step stays");
        pagesBefore = g_apt.pages;
    }
    check(paced, "the front end at 240 gives Apt 1/30 s and runs its pages every fourth step, dt 1/30 meanwhile");

    // Race at 240 with two steps a frame: a console step every other frame.
    setDt(1.0f / 240.0f);
    g_apt.pages = 0;
    frame(2.0f / 240.0f, 0);
    frame(2.0f / 240.0f, 0);
    check(g_apt.f12 == 1.0f / 60.0f && g_apt.pages == 1, "a race at 240 with two steps a frame gives Apt 1/60 s every other frame");

    ps2x::setVBlankRate(0);
    for (const uint32_t address : {kStep, kInput, kPages})
        g_ps2RecompiledFunctionTable[address >> 2] = nullptr;
}

// A GIF packet as the game uploads a symbol level: the transfer registers (PSMCT32, 64 pixels
// wide), then the data in one IMAGE tag.
std::vector<uint8_t> uploadPacket(uint32_t dbp, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                  const std::vector<uint8_t>& image) {
    const uint64_t qwords[] = {4 | 1ull << 60, 0xe,
                               uint64_t(dbp) << 32 | 1ull << 48, 0x50,
                               uint64_t(x) << 32 | uint64_t(y) << 48, 0x51,
                               w | uint64_t(h) << 32, 0x52,
                               0, 0x53,
                               image.size() / 16 | 1ull << 15 | 2ull << 58, 0};
    std::vector<uint8_t> packet(reinterpret_cast<const uint8_t*>(qwords), reinterpret_cast<const uint8_t*>(std::end(qwords)));
    packet.insert(packet.end(), image.begin(), image.end());
    return packet;
}

bool contains(const std::vector<uint8_t>& haystack, const std::vector<uint8_t>& needle) {
    return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end()) != haystack.end();
}

void testButtonPrompts() {
    using burnout::promptLabel;
    check(promptLabel('W', true) == "W" && promptLabel(340, false) == "SHIFT" && promptLabel(340, true) == "\6",
          "letters and Shift label their keys");
    check(promptLabel(256, true) == "ESC" && promptLabel(300, false) == "F11" && promptLabel(321, false) == "NUM1" &&
              promptLabel(321, true) == "1",
          "Escape, F11 and the keypad are not taken for punctuation");
    check(promptLabel(ps2x::kMouseInput, true) == "LMB" && promptLabel(0, true).empty(), "mouse buttons and no key");
    check(burnout::gameUploads().size() == 33, "every level and palette of the 11 symbol textures is known");

    // Two uploads of the front end's cross: its first level (32x32 PSMT8 as 16x16 PSMCT32) and
    // its 256-colour palette (16x16 at 48,16), with made-up contents.
    std::vector<uint8_t> texels(1024), palette(1024);
    for (size_t i = 0; i < texels.size(); ++i) {
        texels[i] = uint8_t(i * 7 + 3);
        palette[i] = uint8_t(i * 13 + 5);
    }
    const std::vector<burnout::KnownUpload> known = {
        {1024, burnout::uploadHash(texels.data(), 1024), burnout::PromptTexture::MenuCross, 0},
        {1024, burnout::uploadHash(palette.data(), 1024), burnout::PromptTexture::MenuCross, burnout::kPaletteLevel}};
    const std::vector<uint8_t> texelPacket = uploadPacket(0x2000, 0, 0, 16, 16, texels);
    const std::vector<uint8_t> palettePacket = uploadPacket(0x2000, 48, 16, 16, 16, palette);
    burnout::PromptStyle playStation, xbox;
    xbox.device = ps2x::InputDevice::Xbox;

    burnout::ButtonPrompts prompts(known);
    uint32_t size = uint32_t(texelPacket.size());
    check(prompts.filter(1, texelPacket.data(), size, playStation) == texelPacket.data() && size == texelPacket.size(),
          "PlayStation symbols reach the GS unchanged");
    size = uint32_t(palettePacket.size());
    prompts.filter(1, palettePacket.data(), size, playStation);

    burnout::ButtonPrompts replacing(known);
    size = uint32_t(texelPacket.size());
    const uint8_t* out = replacing.filter(2, texelPacket.data(), size, xbox);
    const std::vector<uint8_t> xboxTexels(out + 96, out + size);
    check(size == texelPacket.size() && std::equal(out, out + 96, texelPacket.data()) && xboxTexels != texels,
          "an Xbox style replaces the texels and keeps the packet's shape");
    // Written to GS memory as uploaded and read back as the PSMT8 texture, they are the drawing.
    std::vector<uint8_t> memory(8192);
    for (uint32_t i = 0; i < 256; ++i)
        std::memcpy(memory.data() + GSPSMCT32::addrPSMCT32(0, 1, i % 16, i / 16), xboxTexels.data() + i * 4, 4);
    const burnout::ButtonPrompts::Art art = burnout::ButtonPrompts::draw(burnout::PromptTexture::MenuCross, xbox);
    bool same = art.levels[0].size() == 1024;
    for (uint32_t i = 0; same && i < 1024; ++i)
        same = memory[GSPSMT8::addrPSMT8(0, 2, i % 32, i / 32)] == art.levels[0][i];
    check(same, "the replaced upload holds the drawing's texels");

    size = uint32_t(palettePacket.size());
    out = replacing.filter(2, palettePacket.data(), size, xbox);
    bool alphas = true;
    for (uint32_t p = 0; p < 256; ++p) {
        uint32_t colour;
        std::memcpy(&colour, out + 96 + p * 4, 4);
        const uint32_t entry = (p & 0xe7) | (p & 0x08) << 1 | (p & 0x10) >> 1;
        alphas = alphas && colour == art.palette[entry] && (colour >> 24) <= 0x80;
    }
    check(alphas && art.palette[0] == 0, "the palette is uploaded in CSM1 order, transparent first, alpha up to 0x80");

    // With the triggers as R1 and L1, the game's R1 shows the trigger's name, on a PlayStation pad too.
    burnout::PromptStyle xboxTriggers = xbox, playStationTriggers = playStation;
    xboxTriggers.inputs = playStationTriggers.inputs = {4, 5, 6, 7, 10, 11, 8, 9};
    const auto drawn = [](burnout::PromptTexture texture, const burnout::PromptStyle& style) {
        return burnout::ButtonPrompts::draw(texture, style).levels[0];
    };
    check(drawn(burnout::PromptTexture::HudR1, xboxTriggers) == drawn(burnout::PromptTexture::HudR2, xbox) &&
              drawn(burnout::PromptTexture::HudR1, xboxTriggers) != drawn(burnout::PromptTexture::HudR1, xbox) &&
              drawn(burnout::PromptTexture::HudL2, playStationTriggers) == drawn(burnout::PromptTexture::HudL1, playStation) &&
              drawn(burnout::PromptTexture::MenuCross, xboxTriggers) == drawn(burnout::PromptTexture::MenuCross, xbox),
          "swapped triggers swap the shoulder symbols and leave the others");
    burnout::ButtonPrompts swappedPad(known);
    size = uint32_t(texelPacket.size());
    check(swappedPad.filter(1, texelPacket.data(), size, playStationTriggers) == texelPacket.data(),
          "a PlayStation pad with swapped triggers keeps the game's cross");
    burnout::PromptStyle circled = playStation;
    std::swap(circled.inputs[0], circled.inputs[1]);
    burnout::ButtonPrompts circledPad(known);
    size = uint32_t(texelPacket.size());
    check(circledPad.filter(1, texelPacket.data(), size, circled) != texelPacket.data() &&
              drawn(burnout::PromptTexture::MenuCross, circled) == drawn(burnout::PromptTexture::MenuCircle, playStation),
          "a PlayStation pad whose circle presses cross shows a circle");
    check(burnout::gamepadLabel(12, false, true) == "ST" && burnout::gamepadLabel(13, true, false) == "SELECT" &&
              burnout::gamepadLabel(11, false, false) == "RT" && burnout::gamepadLabel(4, true, true) == "\x0e",
          "a gamepad's buttons have their own labels");

    // A device change uploads the symbols in GS memory again before the next packet, then
    // restores the transfer registers.
    const uint64_t texflush[] = {1 | 1ull << 15 | 1ull << 60, 0xe, 0, 0x3f};
    const std::vector<uint8_t> next(reinterpret_cast<const uint8_t*>(texflush), reinterpret_cast<const uint8_t*>(std::end(texflush)));
    size = uint32_t(next.size());
    out = prompts.filter(3, next.data(), size, xbox);
    const std::vector<uint8_t> refreshed(out, out + size);
    check(contains(refreshed, xboxTexels) && size == 2 * (96 + 1024) + 80 + next.size() &&
              std::equal(next.begin(), next.end(), refreshed.end() - next.size()),
          "a change to Xbox uploads both symbols again, ahead of the game's packet");
    size = uint32_t(next.size());
    out = prompts.filter(3, next.data(), size, playStation);
    check(contains(std::vector<uint8_t>(out, out + size), texels), "a change back uploads the original texels");

    // Something else uploaded over the cross: it is no longer there to change.
    std::vector<uint8_t> other(texels);
    other[0] ^= 1;
    const std::vector<uint8_t> otherPacket = uploadPacket(0x2000, 0, 0, 16, 16, other);
    size = uint32_t(otherPacket.size());
    prompts.filter(1, otherPacket.data(), size, playStation);
    size = uint32_t(next.size());
    out = prompts.filter(3, next.data(), size, xbox);
    check(size == next.size() + 96 + 1024 + 80 && !contains(std::vector<uint8_t>(out, out + size), texels),
          "only the palette, still in GS memory, is uploaded again");

    // The same bytes uploaded again, and an upload that differs by one bit, through the hashes
    // remembered from their first uploads.
    for (int round = 0; round < 2; ++round) {
        size = uint32_t(texelPacket.size());
        out = replacing.filter(2, texelPacket.data(), size, xbox);
        check(size == texelPacket.size() && std::equal(out + 96, out + size, xboxTexels.begin()),
              "an upload seen before is a symbol again");
        size = uint32_t(otherPacket.size());
        check(replacing.filter(2, otherPacket.data(), size, xbox) == otherPacket.data(),
              "an upload one bit away is not");
    }
}

template <typename T>
void put(std::vector<uint8_t>& file, size_t at, T value) {
    if (file.size() < at + sizeof(T)) file.resize(at + sizeof(T));
    std::memcpy(file.data() + at, &value, sizeof(T));
}

// A texture entry as the front end's files hold one: a width x height texture of 4 or 8 bits a
// texel at block 0x2000, its palette at 16,16 of block 0x2040. The texels go up in a CNT packet
// (GS page 0x2000 sent as 64x32 PSMCT32), the palette in a REF packet. index(x, y) picks the
// texels, colour(i) the palette entries.
template <typename Index, typename Colour>
std::vector<uint8_t> textureEntry(uint32_t width, uint32_t height, uint32_t depth, Index index, Colour colour) {
    std::vector<uint8_t> memory(1u << 22);
    const uint32_t tbw = std::max(2u, width / 64u);
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t i = index(x, y);
            if (depth == 8) memory[GSPSMT8::addrPSMT8(0x2000, tbw, x, y)] = uint8_t(i);
            else {
                const uint32_t nibble = GSPSMT4::addrPSMT4(0x2000, tbw, x, y);
                memory[nibble / 2] = uint8_t(memory[nibble / 2] | (i & 15) << (nibble & 1) * 4);
            }
        }
    std::vector<uint8_t> texels(64 * 32 * 4), palette;
    for (uint32_t i = 0; i < 64 * 32; ++i)
        std::memcpy(texels.data() + i * 4, memory.data() + GSPSMCT32::addrPSMCT32(0x2000, 1, i % 64, i / 64), 4);
    // CSM1: 256 colours as 16 x 16 with bits 3 and 4 of the index swapped, 16 as 8 x 2.
    const uint32_t columns = depth == 8 ? 16 : 8, rows = depth == 8 ? 16 : 2;
    for (uint32_t p = 0; p < columns * rows; ++p) {
        const uint32_t i = depth == 8 ? (p & 0xe7) | (p & 0x08) << 1 | (p & 0x10) >> 1 : p;
        const uint32_t c = colour(i);
        palette.insert(palette.end(), reinterpret_cast<const uint8_t*>(&c), reinterpret_cast<const uint8_t*>(&c) + 4);
    }
    const std::vector<uint8_t> texelPacket = uploadPacket(0x2000, 0, 0, 64, 32, texels);
    const std::vector<uint8_t> palettePacket = uploadPacket(0x2040, 16, 16, columns, rows, palette);

    const uint32_t base = 0x00a00000;
    std::vector<uint8_t> entry(0x110);
    put<uint32_t>(entry, 0xc, width);
    put<uint32_t>(entry, 0x10, height);
    put<uint32_t>(entry, 0x14, depth);
    put<uint32_t>(entry, 0x104, base);
    put<uint64_t>(entry, 0x110, texelPacket.size() / 16 | 1ull << 28); // CNT
    entry.resize(0x120);
    entry.insert(entry.end(), texelPacket.begin(), texelPacket.end());
    const size_t ref = entry.size(), packet = ref + 32;
    put<uint64_t>(entry, ref, palettePacket.size() / 16 | 3ull << 28 | uint64_t(base + packet - 0x200) << 32); // REF
    put<uint64_t>(entry, ref + 16, 0); // an empty tag ends the chain
    entry.resize(packet);
    entry.insert(entry.end(), palettePacket.begin(), palettePacket.end());
    return entry;
}

bool imageIs(const ps2x::MenuImage& image, uint32_t width, uint32_t height, const std::function<uint32_t(uint32_t, uint32_t)>& rgba) {
    if (image.width != int(width) || image.height != int(height) || image.rgba.size() != size_t(width) * height * 4) return false;
    for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t value;
            std::memcpy(&value, image.rgba.data() + (size_t(y) * width + x) * 4, 4);
            if (value != rgba(x, y)) return false;
        }
    return true;
}

// The disc's colours have alpha 0x80 for opaque; the menu gets 0xff.
uint32_t opaque(uint32_t colour) {
    return (colour & 0xffffff) | std::min(255u, (colour >> 24) * 2) << 24;
}

void testMenuArt() {
    // An 8-bit 32x32 image, the second of a movie of an FE/*.BIN archive.
    const auto index8 = [](uint32_t x, uint32_t y) { return (x * 7 + y * 3) & 0xff; };
    const auto colour8 = [](uint32_t i) { return ((i * 0x010203u + 0x40) & 0xffffff) | (i & 0x80) << 24; };
    const std::vector<uint8_t> entry = textureEntry(32, 32, 8, index8, colour8);
    std::vector<uint8_t> archive(0x80);
    put<uint32_t>(archive, 8, 1);     // one movie
    put<uint32_t>(archive, 12, 0x10); // its (name, movie) pair at 0x14
    put<uint32_t>(archive, 0x10, 0x14);
    put<uint32_t>(archive, 0x14, 0x20);
    put<uint32_t>(archive, 0x18, 0x40);
    std::memcpy(archive.data() + 0x20, "c_test", 7);
    put<uint32_t>(archive, 0x44, 2);    // two images
    put<uint32_t>(archive, 0x48, 0x10); // their table at 0x50
    put<uint32_t>(archive, 0x50, 0x20);
    put<uint32_t>(archive, 0x54, 0x40); // the second at 0x80
    archive.insert(archive.end(), entry.begin(), entry.end());
    const std::optional<size_t> second = burnout::movieImage(archive, "c_test", 1);
    check(second == size_t(0x80) && !burnout::movieImage(archive, "c_test", 2) && !burnout::movieImage(archive, "c_other", 0),
          "a movie's images are found by their index");
    const std::optional<ps2x::MenuImage> image = second ? burnout::decodeTexture(archive, *second) : std::nullopt;
    check(image && imageIs(*image, 32, 32, [&](uint32_t x, uint32_t y) { return opaque(colour8(index8(x, y))); }),
          "an 8-bit texture reads back through its CSM1 palette, alpha doubled");
    check(!burnout::decodeTexture(std::vector<uint8_t>(archive.begin(), archive.end() - 1), 0x80) &&
              !burnout::decodeTexture(archive, 0x84),
          "a cut or misplaced entry gives nothing");

    // A font: two glyphs, A and B, a kerning pair and a 4-bit atlas.
    const auto index4 = [](uint32_t x, uint32_t y) { return (x / 4 + y) & 15; };
    const auto colour4 = [](uint32_t i) { return 0x00ffffffu | (i * 8) << 24; };
    std::vector<uint8_t> font(0x100);
    put<uint32_t>(font, 0x44, 2);
    put<uint32_t>(font, 0x48, 3);
    put<uint32_t>(font, 0x4c, 1);
    put<float>(font, 0x50, 23.5f);
    put<uint32_t>(font, 0x64, 0x80);
    put<uint32_t>(font, 0x68, 0xc0);
    put<uint32_t>(font, 0x6c, 0xd8);
    put<uint32_t>(font, 0x70, 0x100);
    const float glyphs[2][7] = {{1, 20, 10, 18, 0.5f, 17, 12}, {12, 20, 9, 18, 1, 17, 11}};
    for (int g = 0; g < 2; ++g)
        for (int k = 0; k < 7; ++k) put<float>(font, 0x80 + 32 * g + 4 * k, glyphs[g][k]);
    const uint16_t codes[3][2] = {{'A', 0}, {'B', 1}, {'C', 7}};
    for (int c = 0; c < 3; ++c) {
        put<uint16_t>(font, 0xc0 + 8 * c, codes[c][0]);
        put<uint16_t>(font, 0xc2 + 8 * c, codes[c][1]);
    }
    put<uint16_t>(font, 0xd8, 0);
    put<uint16_t>(font, 0xda, 1);
    put<int16_t>(font, 0xdc, -2);
    font.resize(0x100);
    const std::vector<uint8_t> atlas = textureEntry(64, 32, 4, index4, colour4);
    font.insert(font.end(), atlas.begin(), atlas.end());
    const std::optional<ps2x::MenuFont> decoded = burnout::decodeFont(font);
    check(decoded && decoded->size == 23.5f && decoded->glyphs.size() == 2 && decoded->glyphs[1].x == 13 &&
              decoded->glyphs[1].y == 3 && decoded->glyphs[1].top == 17 && decoded->glyphs[1].advance == 11 &&
              decoded->codes.size() == 2 && decoded->codes.at('B') == 1 &&
              decoded->kerning.at({0u, 1u}) == -2.0f,
          "a font's glyphs (box from the pen and baseline), characters and kerning are read");
    check(decoded && imageIs(decoded->atlas, 64, 32, [&](uint32_t x, uint32_t y) { return opaque(colour4(index4(x, y))); }),
          "a 4-bit atlas reads back through its 8 x 2 palette");
    put<float>(font, 0x50, 0.0f);
    check(!burnout::decodeFont(font), "a font without a size gives nothing");

    // A wave dictionary with two waves: the second, "two", is three ADPCM blocks whose second
    // ends the wave. Block 1: shift 0, every nibble 1 (4096). Block 2: predictor 1 (60/64 of the
    // last sample), nibbles 0.
    std::vector<uint8_t> awd(0x200);
    put<uint32_t>(awd, 8, 0x200); // the data
    put<uint32_t>(awd, 0x60, 0xf0); // the next record at 0x100
    std::memcpy(awd.data() + 0x60 + 0x68, "one", 4);
    put<uint32_t>(awd, 0x100, 0x50);
    put<uint32_t>(awd, 0x110, 22050);
    put<uint32_t>(awd, 0x118, 48);
    put<uint32_t>(awd, 0x14c, 0);
    std::memcpy(awd.data() + 0x100 + 0x68, "two", 4);
    const uint8_t blocks[48] = {0x00, 0, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
                                0x1c, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                0x00, 0, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77};
    awd.insert(awd.end(), std::begin(blocks), std::end(blocks));
    const std::optional<ps2x::MenuSound> two = burnout::awdSound(awd, "two");
    check(two && two->sampleRate == 22050 && two->samples.size() == 56 && two->samples[0] == 4096 &&
              two->samples[27] == 4096 && two->samples[28] == 3840 && two->samples[29] == 3600,
          "a wave decodes from SPU2 ADPCM up to its end flag");
    check(!burnout::awdSound(awd, "three") && !burnout::awdSound(std::vector<uint8_t>(awd.begin(), awd.begin() + 0x220), "two"),
          "a missing or cut wave gives nothing");

    // With BDR_DISC set to an extracted disc, the real files.
    if (const char* disc = std::getenv("BDR_DISC")) {
        const ps2x::MenuArt art = burnout::loadMenuArt(disc);
        // The Japanese disc has another font, drawn with capitals as high.
        const bool japan = art.font.glyphs.size() == 567;
        const auto h = art.font.codes.find('H');
        check(h != art.font.codes.end() && std::abs(art.font.glyphs[h->second].height / art.font.size - 0.685f) < 0.005f,
              "the capitals of the disc's font are 0.685 of its size high");
        check(h != art.font.codes.end() && !art.font.kerning.contains({art.font.codes.at('r'), art.font.codes.at(' ')}),
              "a word that ends in r stays apart from the next one");
        check((japan || art.font.glyphs.size() == 163) && art.font.atlas.width == (japan ? 512 : 256) && art.pieceImages.size() == 15 &&
                  art.arrow.width == 32 && art.stepFull.width == 32 && art.playStation[7].width == 32 &&
                  !art.pieces.empty() &&
                  !art.left.samples.empty() && !art.back.samples.empty(),
              "the disc's font, images and sounds load");
    }
    const ps2x::MenuArt none = burnout::loadMenuArt(std::filesystem::path("no such disc"));
    check(none.font.glyphs.empty() && none.pieces.empty() && none.left.samples.empty() &&
              none.xbox[4].width == 32 && none.xbox[11].width == 64 && none.playStation[8].width == 64,
          "without a disc only the drawn Xbox symbols are there");
}
} // namespace

int main() {
    testBindings();
    testRomVersion();
    testPcTexts();
    testFrameRate();
    testFrameStart();
    testSteps();
    testAptPace();
    testScene();
    testEffects();
    testPedals();
    testHud();
    testMenuPieces();
    testButtonPrompts();
    testMenuArt();
    if (g_failures) {
        std::cerr << g_failures << " Burnout override check(s) failed\n";
        return 1;
    }
    std::cout << "Burnout override tests passed (" << std::size(kExpected)
              << " bindings, ROM0 profile, frame rate, scene, glow and blur, race display, button prompts, menu art)\n";
    return 0;
}
