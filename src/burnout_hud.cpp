// The race's display (speed, boost, position, messages) is laid out for a 4:3 screen, and the
// console stretches it by a third in 16:9. Two steps give it back its shapes (FINDINGS.md E032):
// - each of its parts is moved, so that what is near a side of the screen stays there;
// - every vertex it draws comes to 3/4 of its distance from the middle when the packet leaves.
// The scheduler may stop a game function midway and resume it without its wrapper: everything here
// is done before the original runs. The game computes the places again from the parts' own, so a
// change made in F1 shows as soon as the menu closes.
// The menus (pages of EA's Apt: front end, pause, results) are stretched too, with art laid from side to side: there,
// each text and each small picture gets its shape back where it stands (FINDINGS.md E038).
#include "burnout_hud.h"

#include "burnout_wrap.h"
#include "ps2_runtime_macros.h"
#include "runtime/host_settings.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace burnout {
namespace {
constexpr uint32_t kWidescreen = 0x43E7CD;         // byte, set at boot from the console's screen size
constexpr uint32_t kManager = 0x1C92068;           // the display's manager
constexpr uint32_t kDisplays = kManager + 0x758;   // one a player
constexpr uint32_t kScene = kManager + 0x350;      // the first display's 2D scene
constexpr uint32_t kRootFrame = kScene + 0x14;     // the pointer to the frame its parts hang from
constexpr uint32_t kMessagePanel = 0x1C939A4;      // the pointer to the frame of the big messages
constexpr uint32_t kSongTitle = 0x441000;          // the 2D scene of the song's title
constexpr uint32_t kPacket = 0x48C860;             // the 2D renderer's packet
constexpr uint32_t kPacketEnd = 0x48E840;          // the pointer to its end
constexpr int32_t kLeft = 2048 - 320;              // of the screen, in pixels on the GS
constexpr uint32_t kBandVertices = 6 + 4 + 4 + 4;
constexpr uint32_t kFromLoading = 0x1A2BA0;        // return addresses: the loading screen's packet,
constexpr uint32_t kFromMask = 0x1EA3A8;           // and a mask of the menus
constexpr float kLargeArt = 100.0f;                // from this size, in pixels, a picture is a part of the page

// A frame: x and y, then at +0x10 its scale. +0x40: its place on the screen, a 2 x 2 matrix then x
// and y. +0x74: its children, a list of links followed by a frame.
constexpr uint32_t kScale = 0x10;
constexpr uint32_t kOnScreen = 0x40;
constexpr uint32_t kChildren = 0x74;

PS2Runtime::RecompiledFunction g_renderScene = nullptr;
PS2Runtime::RecompiledFunction g_beginPacket = nullptr;
PS2Runtime::RecompiledFunction g_renderBand = nullptr;
PS2Runtime::RecompiledFunction g_sendPacket = nullptr;
PS2Runtime::RecompiledFunction g_menuPiece = nullptr;

uint32_t g_scene = 0;  // the 2D scene being drawn
int32_t g_still = 0;   // the x its vertices come closer to, or 0
uint32_t g_done = 0;   // bytes of the packet whose vertices are in their place
uint32_t g_kept = 0;   // vertices, from there, that keep theirs

template <typename T>
T read(const uint8_t* rdram, uint32_t address) {
    T value{};
    std::memcpy(&value, rdram + (address & (PS2_RAM_SIZE - 4)), sizeof(value));
    return value;
}

// Where a part of the display goes, for its x in the game: 30 units from a side become 22.5, and
// what waits outside of the screen stays outside. What is centred stays so: the big messages
// (takedown, slam...), which start at 29 for the longest, and the driving messages (oncoming, near
// miss...), which bounce by 20 at the left side, then fly to the middle.
float placeOf(float x, bool bigMessage) {
    struct Place {
        float from, to;
    };
    static constexpr Place kSides[] = {{0.0f, 0.0f}, {30.0f, 22.5f}, {50.0f, 37.5f}, {120.0f, 170.0f}, {320.0f, 320.0f}, {610.0f, 617.5f}, {640.0f, 640.0f}};
    static constexpr Place kBigMessage[] = {{0.0f, 0.0f}, {29.0f, 101.75f}, {320.0f, 320.0f}, {610.0f, 617.5f}, {640.0f, 640.0f}};
    if (x <= 0.0f)
        return x * 0.75f;
    if (x >= 640.0f)
        return 640.0f + (x - 640.0f) * 0.75f;
    const Place* place = bigMessage ? kBigMessage : kSides;
    while (place[1].from < x)
        ++place;
    return place->to + (x - place->from) * (place[1].to - place->to) / (place[1].from - place->from);
}

// The places on the screen, as 0x1EC7E8 computes them, of a frame's children. The display's parts
// are the root's: they move, and what they hold with them.
void placeChildren(uint8_t* rdram, uint32_t parent, bool parts, bool narrow, int depth) {
    if (depth == 4)
        return;
    int links = 0;
    for (uint32_t link = read<uint32_t>(rdram, parent + kChildren); link && links < 256; link = read<uint32_t>(rdram, link), ++links) {
        const uint32_t frame = link + 8;
        // The scale of a frame that cuts what is outside of it is its size in pixels: it stays.
        if (read<float>(rdram, frame + kScale) > 100.0f)
            continue;
        float x = read<float>(rdram, frame);
        if (parts && narrow) // the packet brings it back to placeOf
            x = 320.0f + (placeOf(x, frame == read<uint32_t>(rdram, kMessagePanel)) - 320.0f) / 0.75f;
        const float onScreen = x * read<float>(rdram, parent + kOnScreen) +
                               read<float>(rdram, frame + 4) * read<float>(rdram, parent + kOnScreen + 8) +
                               read<float>(rdram, parent + kOnScreen + 16);
        std::memcpy(rdram + ((frame + kOnScreen + 16) & (PS2_RAM_SIZE - 4)), &onScreen, sizeof(onScreen));
        placeChildren(rdram, frame, false, narrow, depth + 1);
    }
}

// The packet's vertices from g_done come to 3/4 of their distance from g_still.
void narrowPacket(uint8_t* rdram) {
    const uint32_t bytes = read<uint32_t>(rdram, kPacketEnd) - kPacket;
    if (!g_still || bytes > kPacketEnd - kPacket)
        return;
    uint8_t* const packet = rdram + kPacket;
    uint32_t at = 0;
    while (at + 16 <= bytes) {
        uint64_t tag = 0, registers = 0;
        std::memcpy(&tag, packet + at, sizeof(tag));
        std::memcpy(&registers, packet + at + 8, sizeof(registers));
        at += 16;
        const uint32_t count = (tag >> 60) ? static_cast<uint32_t>(tag >> 60) : 16;
        const uint32_t values = static_cast<uint32_t>(tag & 0x7FFF) * count;
        if (((tag >> 58) & 3) != 1) { // the renderer writes registers one by one (A+D)...
            at += values * 16;
            continue;
        }
        for (uint32_t i = 0; i < values && at + 8 * i + 8 <= bytes; ++i) { // ... and vertices (REGLIST)
            if (((registers >> (4 * (i % count))) & 15) != 5 || at + 8 * i < g_done) // 5: XYZ2
                continue;
            if (g_kept) {
                --g_kept;
                continue;
            }
            uint16_t x = 0; // in 16ths of a pixel
            std::memcpy(&x, packet + at + 8 * i, sizeof(x));
            x = static_cast<uint16_t>(g_still * 16 + (static_cast<int32_t>(x) - g_still * 16) * 3 / 4);
            std::memcpy(packet + at + 8 * i, &x, sizeof(x));
        }
        at += (values * 8 + 15) & ~15u;
    }
    g_done = bytes;
}

// 0x1F0820(a0 = a 2D scene) computes its frames' places, starts a packet (0x1F1138), draws the
// scene and ends the packet (0x1F1370).
void renderScene(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    g_scene = GPR_U32(ctx, 4);
    g_renderScene(rdram, ctx, runtime);
}

// The other callers of 0x1F1138 draw without a scene: the menus, which menuPiece takes care of, and
// the word LOADING with its bar, centred. Split screen keeps the console's display: each half of the
// screen has its own, cut at fixed places.
void beginPacket(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t caller = GPR_U32(ctx, 31);
    const bool narrow = !ps2x::hostSettings().stretchedHud;
    g_still = 0;
    g_done = 0;
    g_kept = 0;
    if (rdram[kWidescreen] == 1u && caller > 0x1F0820u && caller < 0x1F0C34u) {
        if (g_scene == kScene && read<int32_t>(rdram, kDisplays) == 1) {
            placeChildren(rdram, read<uint32_t>(rdram, kRootFrame), true, narrow, 0);
            g_still = narrow ? kLeft + 320 : 0;
        } else if (g_scene == kSongTitle) // on the left
            g_still = narrow ? kLeft : 0;
    } else if (rdram[kWidescreen] == 1u && caller == kFromLoading)
        g_still = narrow ? kLeft + 320 : 0;
    g_beginPacket(rdram, ctx, runtime);
}

// 0x228B00 draws one of the two black bands of a takedown or a crash, across the screen.
void renderBand(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    narrowPacket(rdram);
    g_kept = kBandVertices;
    g_renderBand(rdram, ctx, runtime);
}

// 0x1F0CC8 copies the packet to the display list and empties it.
void sendPacket(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    narrowPacket(rdram);
    g_done = 0;
    g_sendPacket(rdram, ctx, runtime);
}

// 0x1E9CE0(a1 = what to draw: a list of pieces, then how many; a2 = its matrix a, b, c, d, x, y: a point goes to
// a * px + c * py + x and b * px + d * py + y). A piece: a colour, its kind (2 is a text), its data. Apt writes the
// matrix again for each one drawn.
void menuPiece(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t pieces = read<uint32_t>(rdram, GPR_U32(ctx, 5)), matrix = GPR_U32(ctx, 6);
    const int32_t count = read<int16_t>(rdram, GPR_U32(ctx, 5) + 4);
    if (rdram[kWidescreen] == 1u && !ps2x::hostSettings().stretchedHud && count > 0 && GPR_U32(ctx, 31) != kFromMask) {
        auto m = read<std::array<float, 6>>(rdram, matrix);
        if (read<uint32_t>(rdram, pieces + 4) == 2u) { // along its line, from the side or the middle it is aligned on
            const uint32_t text = read<uint32_t>(rdram, pieces + 8);
            const uint32_t align = (read<uint32_t>(rdram, text + 0x28) >> 16) & 3u; // left, middle, right
            const float still = read<float>(rdram, text) + read<float>(rdram, text + 8) * 0.5f * static_cast<float>(align);
            m = {m[0] * 0.75f, m[1] * 0.75f, m[2], m[3], m[4] + m[0] * still * 0.25f, m[5] + m[1] * still * 0.25f};
        } else {
            float left = 1e9f, right = -1e9f, top = 1e9f, bottom = -1e9f;
            for (int32_t i = 0; i < count; ++i) {
                const uint32_t shape = read<uint32_t>(rdram, pieces + 12 * i + 8); // its points, then how many
                const int32_t points = read<uint32_t>(rdram, pieces + 12 * i + 4) < 2u ? read<int16_t>(rdram, shape + 4) : 0;
                for (int32_t point = 0; point < points; ++point) {
                    const auto [px, py] = read<std::array<float, 2>>(rdram, read<uint32_t>(rdram, shape) + 8 * point);
                    const float x = m[0] * px + m[2] * py + m[4], y = m[1] * px + m[3] * py + m[5];
                    left = std::min(left, x);
                    right = std::max(right, x);
                    top = std::min(top, y);
                    bottom = std::max(bottom, y);
                }
            }
            if (right - left < kLargeArt && bottom - top < kLargeArt) // towards its own middle
                m = {m[0] * 0.75f, m[1], m[2] * 0.75f, m[3], m[4] * 0.75f + (left + right) * 0.125f, m[5]};
        }
        std::memcpy(rdram + (matrix & (PS2_RAM_SIZE - 4)), m.data(), sizeof(m));
    }
    g_menuPiece(rdram, ctx, runtime);
}
} // namespace

void installHud(PS2Runtime& runtime) {
    wrap(runtime, 0x1F0820, g_renderScene, renderScene);
    wrap(runtime, 0x1F1138, g_beginPacket, beginPacket);
    wrap(runtime, 0x228B00, g_renderBand, renderBand);
    wrap(runtime, 0x1F0CC8, g_sendPacket, sendPacket);
    wrap(runtime, 0x1E9CE0, g_menuPiece, menuPiece);
}
} // namespace burnout
