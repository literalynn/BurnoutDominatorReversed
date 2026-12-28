// The glow and the speed's blur in whole passes (FINDINGS.md E041). The console draws both in strips
// of 32 or 64 pixels, one after the other in the same two columns of memory, and zooms the blur's
// picture onto itself: that suits its small texture cache, but each strip waits for the one before,
// and a graphics card spends up to 30% of a race's frame on them. The game's own functions still
// compute the packets; the wrappers below then write the same drawing again with room to spare, in
// the memory of the depth buffer, which the glow destroys on the console too. The pictures differ
// only where a strip read pixels its neighbour had just written. In split screen, where the other
// view may still need the depth buffer, the console's strips stay.
#include "burnout_effects.h"

#include "burnout_wrap.h"
#include "ps2_runtime_macros.h"

#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

namespace burnout {
namespace {
using Function = PS2Runtime::RecompiledFunction;
Function g_bright = nullptr, g_shrink = nullptr, g_blend = nullptr, g_hazeDepth = nullptr, g_haze = nullptr, g_smallDepth = nullptr;

constexpr uint32_t kPacket = 0x432B48;    // pointer: where the packet goes on, in the scratchpad
constexpr uint32_t kGlowBlock = 0x43ECE0; // the kept glow's buffer, right after the depth buffer
constexpr uint32_t kPlayers = 0x1E87A10;  // players in the event

// GS registers and the drawing kinds used here: sprites, textured, blended, with the second context.
enum Register : uint64_t { PRIM = 0x00, RGBAQ = 0x01, UV = 0x03, XYZ2 = 0x05, TEX0 = 0x06, CLAMP = 0x08, TEX1 = 0x14, ALPHA = 0x42, TEST = 0x47, FRAME = 0x4C };
constexpr uint64_t kSprite = 0x006, kTextured = 0x116, kBlended = 0x156, kSecond = 0x200;
constexpr uint64_t kNearest = 0x01, kSmooth = 0x61;
constexpr uint64_t kPlain = 0x3F80000080808080ull; // RGBAQ: the texture's own colour
constexpr uint64_t kColourOnly = 0x31001;          // TEST: no depth
constexpr uint64_t kOneSample = 1ull << 31;        // FRAME, a bit the console ignores: for paraLLEl-GS's super sampling

struct Quad {
    uint64_t low, high;
};

uint32_t word(const uint8_t* rdram, uint32_t address) {
    uint32_t value = 0;
    std::memcpy(&value, rdram + address, sizeof(value));
    return value;
}

// Pages of 64 x 32 pixels, in a buffer `columns` of them wide.
uint32_t pages(uint32_t lines, uint32_t columns) { return (lines + 31) / 32 * columns; }

// A pixel or a texel in the registers' sixteenths; `half` is 8 for the middle of a texel.
uint64_t point(uint32_t x, uint32_t y, uint32_t half = 0) { return (x * 16 + half) | uint64_t(y * 16 + half) << 16; }

// FRAME. The top byte is never written: in the depth buffer, it holds textures.
uint64_t target(uint32_t page, uint32_t columns) { return page | uint64_t(columns) << 16 | 0xFF000000ull << 32; }

uint64_t texture(uint64_t tex0, uint32_t page, uint32_t columns) { return (tex0 & ~0xFFFFFull) | page << 5 | columns << 14; }

uint64_t clampTo(uint32_t width, uint32_t height) { return 10u | uint64_t(width - 1) << 14 | uint64_t(height - 1) << 34; }

// One GIF tag, then a register a quadword.
void registers(std::vector<Quad>& out, std::initializer_list<Quad> values) {
    out.push_back({0x1000000000000000ull | values.size(), 0xE});
    out.insert(out.end(), values);
}

// A list of sprites, two quadwords each (UV and XYZ2 of a corner), with those that go on from one another on the same
// slope made one: the console draws 32 pixels at a time.
void joined(std::vector<Quad>& out, const Quad* list) {
    const auto x = [](uint64_t value) { return int64_t(value & 0xFFFF); };
    const auto slope = [&](const Quad& a, const Quad& b, const Quad& c, const Quad& d) { return (x(b.low) - x(a.low)) * (x(d.high) - x(c.high)); };
    const auto row = [](const Quad& a, const Quad& b) { return (a.low ^ b.low) <= 0xFFFF && (a.high ^ b.high) <= 0xFFFF; };
    const size_t start = out.size(), loops = list->low & 0x7FFF;
    out.push_back(*list);
    for (const Quad *left = list + 1, *right = left + 1; right <= list + loops * 2; left += 2, right += 2) {
        const Quad &first = out[out.size() - 2], &last = out.back();
        if (left != list + 1 && row(first, *left) && row(last, *right) && x(last.low) == x(left->low) && x(last.high) == x(left->high) &&
            slope(first, last, *left, *right) == slope(*left, *right, first, last))
            out.back() = *right;
        else
            out.insert(out.end(), left, right + 1);
    }
    out[start].low = (list->low & ~0x7FFFull) | (out.size() - start - 1) / 2;
}

std::vector<Quad> readPacket(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime, uint32_t from, uint32_t to) {
    std::vector<Quad> quads;
    for (; from < to; from += 16)
        quads.push_back({READ64(from), READ64(from + 8)});
    return quads;
}

void writePacket(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime, uint32_t to, const std::vector<Quad>& quads) {
    for (const Quad& quad : quads) {
        WRITE64(to, quad.low);
        WRITE64(to + 8, quad.high);
        to += 16;
    }
    std::memcpy(rdram + kPacket, &to, sizeof(to));
}

// The haze: 0x1A8EC0(a0 and a1 = the scene's page and columns, a2 = the depth buffer's page, a3 and t0 = the view's place,
// t1 and t2 = its size) copies bits 8 to 15 of depth into the scene's alpha, 16 bits a pixel, then 0x1A9490(a1 to t0 = the
// view, t1 and t2 = the scene, t3 = depth) draws it with a palette of 256 strengths. The packets stay, with a bit in FRAME:
// paraLLEl-GS then reads depth itself and leaves the copy out, twice the picture's pixels. Nothing else reads that alpha.
constexpr uint64_t kReadsDepth = 1ull << 30;

void readsDepth(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime, uint32_t quads, uint64_t page) {
    const uint32_t frame = word(rdram, kPacket) - quads * 16 + 2 * 16;
    if (READ64(frame + 8) == FRAME && (READ64(frame) & 0x1FF) == page)
        WRITE64(frame, READ64(frame) | kReadsDepth);
}

void hazeDepth(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t page = GPR_U32(ctx, 4), x = GPR_U32(ctx, 7), width = GPR_U32(ctx, 9), end = GPR_U32(ctx, 31);
    g_hazeDepth(rdram, ctx, runtime);
    if (ctx->pc == end)
        readsDepth(rdram, ctx, runtime, 12 + 2 * (((x + width + 15) >> 4) - (x >> 4)), page);
}

void haze(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t page = GPR_U32(ctx, 9), x = GPR_U32(ctx, 5), width = GPR_U32(ctx, 7), end = GPR_U32(ctx, 31);
    g_haze(rdram, ctx, runtime);
    if (ctx->pc == end)
        readsDepth(rdram, ctx, runtime, 10 + 2 * (((x + width + 31) >> 5) - (x >> 5)), page);
}

// While the player's car is a wreck, 0x2E36C0 draws the smoke and the sparks at a quarter of the picture's size, against depth
// that 0x1C2520(a0 = the small picture, its width and height first, t2 = 4) shrinks, 16 columns at a time, from a texture of
// 1024 lines. What follows depth's own lies under the small picture, so that the fast engine made the texture again, 4 MB, for
// each of the 12 strips. Here the texture has 512 lines and stops at the last one of the picture.
void smallDepth(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t size = GPR_U32(ctx, 4), step = GPR_U32(ctx, 10), end = GPR_U32(ctx, 31);
    const uint32_t strips = (READ32(size) + 63) / 64 * step, lines = READ32(size + 4) * step;
    g_smallDepth(rdram, ctx, runtime);
    const uint32_t tex0 = word(rdram, kPacket) - (13 + strips * 2) * 16 + 6 * 16, clamp = tex0 + 2 * 16;
    if (ctx->pc != end || READ64(tex0 + 8) != TEX0 || (READ64(tex0) >> 30 & 15) != 10 || READ64(clamp + 8) != CLAMP || !lines || lines > 512)
        return;
    WRITE64(tex0, READ64(tex0) - (1ull << 30));
    WRITE64(clamp, (READ64(clamp) & ~(0x3FFull << 34)) | uint64_t(lines - 1) << 34);
}

// 0x1ACD48(a0 = the glow's values, a1 and a2 = the picture's size, a3 and t0 = its place, t1 and t2 = its page and
// columns, t3 = the depth buffer's page, stack = the page and the columns of the result): what is brighter than the
// threshold, amplified, at half the size. For each strip of 64 pixels it copies the picture less the threshold into
// two columns that hold the threshold, then shrinks them. Here in two halves of the picture, or in one. Its buffers lie
// over the depth buffer, which nothing reads any more: a bit in FRAME says so to the fast engine.
constexpr uint64_t kDepthDone = 1ull << 23;

void bright(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t width = GPR_U32(ctx, 5), height = GPR_U32(ctx, 6), x = GPR_U32(ctx, 7), y = GPR_U32(ctx, 8), depth = GPR_U32(ctx, 11);
    const uint32_t half = READ32(GPR_U32(ctx, 29)), halfColumns = READ32(GPR_U32(ctx, 29) + 8);
    const uint32_t from = word(rdram, kPacket), end = GPR_U32(ctx, 31);
    g_bright(rdram, ctx, runtime);
    if (word(rdram, kPlayers) >= 2)
        return;
    const uint32_t columns = (width + 63) / 64, after = word(rdram, kGlowBlock) >> 5, free = half + pages(height / 2, halfColumns);
    const uint32_t rounds = free + pages(height, columns) <= after ? 1 : 2, lines = height / rounds;
    const uint32_t scratch = after - pages(lines, columns);
    if (ctx->pc != end || half < depth || free + pages(lines, columns) > after || width % 64 || lines % 2)
        return;
    const std::vector<Quad> game = readPacket(rdram, ctx, runtime, from, from + 29 * 16);
    const uint64_t threshold = game[5].low, colour = game[26].high;
    std::vector<Quad> packet;
    registers(packet, {{target(scratch, columns) | kOneSample | kDepthDone, FRAME}, {kColourOnly, TEST}, game[16], game[9], game[11], game[14], game[8],
                       {texture(game[10].low, scratch, columns), TEX0 + 1}, game[12], game[13], {clampTo(width, lines), CLAMP + 1}, game[17]});
    for (uint32_t round = 0; round < rounds; ++round) {
        const uint32_t top = round * lines;
        registers(packet, {{kSprite, PRIM}, {threshold, RGBAQ}, {0, XYZ2}, {point(width, lines), XYZ2},
                           {kBlended, PRIM}, {kPlain & ~0xFF000000ull, RGBAQ}, {point(x, y + top, 8), UV}, {0, XYZ2},
                           {point(x + width, y + top + lines, 8), UV}, {point(width, lines), XYZ2},
                           {kBlended | kSecond, PRIM}, {colour, RGBAQ}, {point(1, 1), UV}, {point(0, top / 2), XYZ2},
                           {point(width + 1, lines + 1), UV}, {point(width / 2, (top + lines) / 2), XYZ2}});
    }
    writePacket(rdram, ctx, runtime, from, packet);
}

// The blur from a point, 0x1BA1E0: 0x1BA688(a0, a1 and a2 = the scene's page and columns, a3 and t0 = the blur's, t1 and
// t2 = the view's place, t3 = its width, stack = its height) shrinks the scene to half its size, a mask goes into its
// alpha, 0x1BB068 zooms the result onto itself three times and 0x1BB348 blends it with the scene. Here each zoom goes
// from one buffer to another, after a copy of what it is blended with.
struct Blur {
    uint32_t packet = 0, page = 0, columns = 0, other = 0, width = 0, height = 0;
} g_blur;

void shrink(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t scene = GPR_U32(ctx, 5) + pages(GPR_U32(ctx, 10) + READ32(GPR_U32(ctx, 29)), GPR_U32(ctx, 6));
    g_blur = {word(rdram, kPacket), GPR_U32(ctx, 7), GPR_U32(ctx, 8), 0, GPR_U32(ctx, 11) / 2, READ32(GPR_U32(ctx, 29)) / 2};
    const uint32_t size = pages(g_blur.height, g_blur.columns), after = word(rdram, kGlowBlock) >> 5;
    if (scene + size <= after && word(rdram, kPlayers) < 2)
        g_blur.other = after - size;
    g_shrink(rdram, ctx, runtime);
}

void blend(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
    const uint32_t end = GPR_U32(ctx, 31);
    g_blend(rdram, ctx, runtime);
    const Blur blur = std::exchange(g_blur, {});
    const uint32_t to = word(rdram, kPacket);
    if (!blur.other || ctx->pc != end || to <= blur.packet || to - blur.packet > 0x2000)
        return;
    // Tags of registers, then of sprites: the scene, the mask, three zooms, the blend. Anything else stays as it is.
    const std::vector<Quad> game = readPacket(rdram, ctx, runtime, blur.packet, to);
    size_t tags[11] = {}, count = 0;
    for (size_t at = 0; at < game.size() && count < 11; ++count) {
        const uint64_t tag = game[at].low, loops = tag & 0x7FFF, sprites = tag >> 58 & 3;
        tags[count] = at;
        if ((sprites == 1) != (count == 1 || count == 3 || (count >= 5 && count <= 7) || count == 9))
            return;
        at += 1 + (sprites ? loops * (tag >> 60) / 2 : loops);
    }
    const Quad colour{READ64(blur.packet - 0x20), READ64(blur.packet - 0x18)};
    if (count != 10 || game.size() < tags[9] + 3 || colour.high != RGBAQ || game[2].high != FRAME || game[tags[4] + 1].high != TEX0)
        return;
    std::vector<Quad> packet(game.begin(), game.begin() + tags[1]);
    packet[2].low = target(blur.other, blur.columns);
    joined(packet, &game[tags[1]]);
    packet.insert(packet.end(), game.begin() + tags[2], game.begin() + tags[5]);
    uint32_t source = blur.other, destination = blur.page; // so that the last zoom ends in the game's buffer, where the mask is
    for (size_t zoom = 5; zoom < 8; ++zoom) {
        const uint64_t tex0 = texture(game[tags[4] + 1].low, source, blur.columns);
        registers(packet, {{target(destination, blur.columns), FRAME}, {tex0, TEX0}, {kNearest, TEX1}, {kPlain, RGBAQ}, {kTextured, PRIM},
                           {point(0, 0, 8), UV}, {0, XYZ2}, {point(blur.width, blur.height, 8), UV}, {point(blur.width, blur.height), XYZ2},
                           {kSmooth, TEX1}, colour, {kBlended, PRIM}});
        packet.insert(packet.end(), game.begin() + tags[zoom], game.begin() + tags[zoom + 1]);
        std::swap(source, destination);
    }
    packet.insert(packet.end(), game.begin() + tags[8], game.begin() + tags[9]);
    joined(packet, &game[tags[9]]);
    writePacket(rdram, ctx, runtime, blur.packet, packet);
}
} // namespace

void installEffects(PS2Runtime& runtime) {
    wrap(runtime, 0x1A8EC0, g_hazeDepth, hazeDepth);
    wrap(runtime, 0x1A9490, g_haze, haze);
    wrap(runtime, 0x1ACD48, g_bright, bright);
    wrap(runtime, 0x1C2520, g_smallDepth, smallDepth);
    wrap(runtime, 0x1BA688, g_shrink, shrink);
    wrap(runtime, 0x1BB348, g_blend, blend);
}
} // namespace burnout
