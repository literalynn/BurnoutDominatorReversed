/*
 * The GS model (gs.h) drawn on the GPU (gs_renderer.h).
 *
 * The model takes every GIF packet, register and image transfer; each primitive it
 * makes comes here (OnDraw) and is drawn into GPU images that stand for regions of
 * the GS's local memory.
 *
 * Local memory is kept twice: the GS model's, which the CPU reads and writes,
 * and a copy on the GPU (GsRenderer::Memory*), which images are swizzled into
 * and out of by a compute shader; per 256-byte block the bridge knows which
 * copy is current. Each GPU image (a target or depth buffer, with the blocks
 * it covers) knows whether the GPU has drawn what memory lacks (gpu_newer) or
 * memory has changed under it (stale). Before the CPU reads or writes local
 * memory - a transfer, a local copy, a CLUT load, a texture decoded, the
 * picture shown - the GPU images over it are swizzled into the GPU's copy and
 * the blocks the CPU lacks come back to it; after it is written, the images
 * there are stale and reload, from the GPU's copy once the CPU's writes have
 * gone over. A target drawn under another width or format than one it
 * overlaps (Burnout 3's reflection buffers, the race's blur passes in its
 * depth buffer's memory), or a depth buffer drawn into as colour, is
 * reconciled the same way - all of it on the GPU, waiting for nothing. An image stands for the
 * rows drawn into so far, not all the scissor allows: Burnout 3's depth buffer
 * starts where its frame buffer's 448 rows end, and a 512-row reach would have
 * each depth write make the frame stale. A texture that is a target is sampled
 * from the target itself. Other textures are decoded into a cache keyed by
 * their registers, TEXA and their CLUT, dropped when memory under them is
 * written or the GPU draws over them.
 *
 * [Burnout] Upstream also checks the renderer against its software GS, shows the
 * pictures in a window, replaces textures, adds effects and draws RenderWare's meshes
 * itself: none of that is here. What it kept in globals and function statics is in
 * Bridge, so that a second one can be made in a process.
 */

#include <algorithm>
#include <bit>
#include <bitset>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <emmintrin.h>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

#include "gpu_bridge.h"

#include "runtime/host_settings.h"

namespace ps2host {

// [Burnout] Named, not anonymous: a profile recorded in another folder knows its functions (gs_parallel_backend.cpp).
namespace bridge {

using gs::u8;
using gs::u32;
using gs::u64;

u32 Bits(u64 value, int low, int count) { return u32((value >> low) & ((1ull << count) - 1)); }

/* Bits a pixel of a format takes in local memory (the 8H/4HL/4HH formats live
   in 32-bit pixels). */
u32 PixelBits(u32 psm) {
    switch (psm) {
        case gs::PSMCT16: case gs::PSMCT16S: case gs::PSMZ16: case gs::PSMZ16S: return 16;
        case gs::PSMT8: return 8;
        case gs::PSMT4: return 4;
        default: return 32;
    }
}

bool Is16(u32 psm) { return psm == gs::PSMCT16 || psm == gs::PSMCT16S || psm == gs::PSMZ16 || psm == gs::PSMZ16S; }

/* The blocks a buffer's first `rows` rows take: whole rows of pages (32 blocks
   each), FBW pages wide. */
std::pair<u32, u32> Blocks(u32 fbp, u32 fbw, u32 psm, u32 rows) {
    const u32 page_rows = Is16(psm) ? 64 : 32;
    const u32 begin = fbp * 32;
    return {begin, begin + std::max(1u, (rows + page_rows - 1) / page_rows) * std::max(1u, fbw) * 32};
}

u32 From16(u32 c) {
    return ((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19) | ((c & 0x8000) ? 0x80000000u : 0);
}

/* Local memory's 512 pages (8 KB, 32 blocks each), as a set. */
using Pages = std::bitset<512>;

/* A GPU image standing for a region of local memory (--gpu). */
struct Owned {
    u32 fbp = 0, fbw = 1, psm = 0;  // FBP (ZBP) in 2048-word units, FBW, PSM
    bool depth = false;
    u32 width = 0, height = 0;      // the image
    // The blocks it stands for: the rows used so far (drawn into, or sampled),
    // of all it could hold; of those, the ones the GPU has drawn into.
    u32 begin = 0, end = 0, full_end = 0;
    u32 drawn_end = 0;
    // The blocks drawn into since it last went to GPU memory: what another
    // image over them must wait for (not all it was ever drawn over - the
    // race's depth buffer is cleared to 512 rows once a frame, over the glow
    // buffers after its 448, and drawn into below 448 ten thousand times).
    u32 dirty_begin = ~0u, dirty_end = 0;
    u32 x1 = 0, y1 = 0;             // how much of it the GPU has drawn
    bool gpu_newer = false;         // drawn on the GPU, not yet in local memory
    bool drew_top = false;          // [Burnout] ...the top bytes of its words too (not under FBMSK)
    bool stale = true;              // local memory changed since the image was loaded
    bool stale_beyond = false;      // ...in rows past `end`: stale when it grows into them
    int why = 0;                    // what made it stale: 0 new, 1 memory written, 2 a draw over it, 3 another's write-back
    bool done = false;              // [Burnout] a depth buffer nothing reads any more in this picture (kDepthDone)
    bool by16 = false;              // ...only ever a 16-bit view's drawing (Burnout 3's depth into the frame's alpha)
    // The rows a reload brings back (stale ones), [stale_row0, stale_row1):
    // a reload was the whole image, and the race's blur passes, drawn into
    // the first rows of its depth buffer's memory, had its 640x448 reloaded
    // a thousand times a second for a few rows each.
    u32 stale_row0 = 0, stale_row1 = ~0u;
    // The same by page, as finely as known: what changed under the image
    // since it was loaded, and what it drew since its last write-back. A
    // texture sampled from it needs neither unless the pages it reads are
    // in them (the race's road reads 16 texels of a 1024x256 view over its
    // depth buffer, while drawing Z into other pages of it - 200 reloads,
    // each with the depth buffer's write-back, a picture).
    Pages stale_pages, dirty_pages;
    Pages stale_top;                // [Burnout] of stale_pages, those whose words' top bytes may have changed too
    u64 reloads[4] = {};            // reloads, by why
    u64 drawn_serial = 0;           // when the GPU last drew into it (Bridge::serial)
    u64 drawn_top_serial = 0;       // [Burnout] ...the top bytes of its words too
    u64 checked = 0;                // Bridge::newer_epoch when Use last looked at the others
};

/* The images, in the order of their FBP, FBW, PSM and depth. [Burnout] Upstream keeps
   them in a std::map: a few dozen, looked up or walked through for most primitives,
   its nodes were a sixth of the GS thread's time. An image's place never changes. */
class Images {
public:
    static u32 Key(u32 fbp, u32 fbw, u32 psm, bool depth) { return fbp << 16 | fbw << 8 | psm << 1 | u32(depth); }
    Owned* Find(u32 key) const {
        const std::size_t at = std::lower_bound(keys_.begin(), keys_.end(), key) - keys_.begin();
        return at < keys_.size() && keys_[at] == key ? images_[at].get() : nullptr;
    }
    Owned& Make(u32 key) {
        const auto at = std::lower_bound(keys_.begin(), keys_.end(), key) - keys_.begin();
        keys_.insert(keys_.begin() + at, key);
        return **images_.insert(images_.begin() + at, std::make_unique<Owned>());
    }
    std::size_t size() const { return images_.size(); }

    struct Iterator {
        const std::unique_ptr<Owned>* at;
        Owned& operator*() const { return **at; }
        Iterator& operator++() { ++at; return *this; }
        bool operator!=(const Iterator& other) const { return at != other.at; }
    };
    Iterator begin() const { return {images_.data()}; }
    Iterator end() const { return {images_.data() + images_.size()}; }

private:
    std::vector<u32> keys_;                     // sorted; images_[i] is keys_[i]'s
    std::vector<std::unique_ptr<Owned>> images_;
};

/* A texture decoded into the renderer. */
struct Cached {
    u64 renderer_key = 0;
    u32 begin = 0, end = 0;
    bool valid = false;
    bool indexed = false;           // in its pages' lists (Bridge::IndexTexture)
    u64 decoded_serial = 0;         // Bridge::serial when decoded
    u64 content = 0;                // a hash of its blocks when decoded
    bool decoded = false;
    bool made = false;              // the renderer's image is this content's (not while a pack's is drawn)
    ps2x::TexturePack::Entry* image = nullptr;  // the pack's for this content
    // The images whose blocks it can share (all they could ever cover), as of
    // `owned_seen` images: images are only ever added, and live as long as
    // the bridge.
    std::vector<const Owned*> over;
    std::size_t owned_seen = 0;
    std::list<u64>::iterator lru;
    u64 bytes = 0;                  // its image's on the GPU (every level), for the cache's budget
};

/* The pixel of an image a word of local memory is ((x | y << 16) + 1; 0
   none): an image's layout inverted, made once a layout (Shuffle). */
struct WordPixels {
    std::tuple<u32, u32, u32, u32, u32> key{~0u, 0, 0, 0, 0};
    std::vector<u32> pixel;
    const std::vector<u32>& For(u32 bp, u32 bw, u32 psm, u32 width, u32 height) {
        const auto k = std::make_tuple(bp, bw, psm, width, height);
        if (k == key) return pixel;
        key = k;
        pixel.assign(1u << 20, 0);
        for (u32 y = 0; y < height; ++y)
            for (u32 x = 0; x < width; ++x) {
                u32 nibble = 0;
                pixel[(gs::Memory::Address(bp, bw, x, y, psm, &nibble) >> 2) & ((1u << 20) - 1)] = (x | y << 16) + 1;
            }
        return pixel;
    }
};

/* [Burnout] A texture pack's image: read, then on the GPU. */
struct PackImage {
    std::shared_ptr<ps2gpu::GsImage> image;
    u64 bytes = 0;                  // of the GPU's memory; 0 before
    u64 last_used = 0;              // Bridge::picture when last drawn
};

struct Bridge {
    std::shared_ptr<ps2gpu::Gpu> gpu;
    std::unique_ptr<ps2gpu::GsRenderer> renderer;
    gs::Gs model;

    Images owned;
    std::unordered_map<u64, Cached> textures;
    std::list<u64> texture_lru;     // most recent first
    u64 texture_bytes = 0;          // the cached textures' images, in all (Cached::bytes)
    u64 texture_budget = 0;         // the renderer's TextureBudget, asked once
    // The textures over each page (32 blocks) of local memory, for what a
    // write there invalidates: scanning all 2,048 on every write was 3% of a
    // race. Elements of `textures` stay put until erased. Each with its
    // blocks (set before it is indexed, and never after): a write looks
    // through the list without going to each texture - a cache miss each,
    // 4% of the GS thread in splitscreen.
    struct PageTexture {
        u32 begin, end;
        Cached* t;
        bool operator==(const Cached* other) const { return t == other; }
    };
    std::vector<std::vector<PageTexture>> texture_pages = std::vector<std::vector<PageTexture>>(512);
    // Only textures that may be valid are listed (every valid one is): one a
    // write invalidates leaves its pages' lists, and comes back to them when
    // it is decoded again (Validated). Kept listed, the textures the game's
    // upload slots had ever held were each marked invalid again on every
    // write there - 245 of them a write in splitscreen, 0.2 still valid: 4%
    // of the GS thread.
    std::vector<Cached*> going;             // InvalidateTextures', kept for its capacity
    void InvalidateTextures(u32 begin, u32 end) {
        going.clear();
        for (u32 page = begin >> 5; page <= ((end - 1) >> 5) && page < 512; ++page)
            for (const PageTexture& t : texture_pages[page])
                if (t.begin < end && begin < t.end) {
                    t.t->valid = false;
                    going.push_back(t.t);
                }
        for (Cached* t : going) IndexTexture(t, false);
    }
    void Validated(Cached* t) {
        t->valid = true;
        IndexTexture(t, true);
    }
    void IndexTexture(Cached* t, bool add) {
        if (t->indexed == add) return;
        t->indexed = add;
        for (u32 page = t->begin >> 5; page <= ((std::max(t->end, t->begin + 1) - 1) >> 5) && page < 512; ++page) {
            std::vector<PageTexture>& list = texture_pages[page];
            if (add) {
                list.push_back(PageTexture{t->begin, t->end, t});
            } else {
                auto found = std::find(list.begin(), list.end(), t);
                if (found != list.end()) {
                    *found = list.back();
                    list.pop_back();
                }
            }
        }
    }
    u64 next_texture = 1;
    // [Burnout] The texture packs, their images read since they were asked for, and those of them on the GPU.
    ps2x::TexturePack* pack = nullptr;
    std::unordered_map<ps2x::TexturePack::Entry*, PackImage> pack_images;
    std::vector<ps2x::TexturePack::Entry*> pack_sent;
    u64 pack_bytes = 0, pack_frame_bytes = 0;   // on the GPU in all; handed over since the last picture
    u64 picture = 2;                            // EndFrame's count
    u64 serial = 0;                 // counts GPU draws, so a texture knows if one went over it
    // Bumped when an image starts holding drawing memory lacks, or reaches
    // further: until then, an image Use has checked against the others needs
    // no second look (tens of thousands of draws a frame go to one target).
    u64 newer_epoch = 1;
    // Local memory is kept twice: the GS model's (the CPU's) and the
    // renderer's (the GPU's), which images are swizzled into and out of. Per
    // 256-byte block, which copy is current.
    enum : u8 { kSame = 0, kCpuNewer = 1, kGpuNewer = 2 };
    std::vector<u8> blocks = std::vector<u8>(16384, kSame);
    // [Burnout] What the GPU drew of each block (the low 24 bits of its words, their top byte) since
    // the CPU's copy last had it. A write-back makes all of its rows the GPU's; where nothing was drawn, and in the
    // top bytes over a 24-bit image (the sky's place), the CPU's copy still is the texture, and names it for the packs.
    enum : u8 { kDrawnLow = 1, kDrawnTop = 2 };
    std::vector<u8> drawn = std::vector<u8>(16384, 0);
    // The CLUT rows (bit r for row r) loaded on the GPU from blocks like these.
    // A transfer's blocks it writes in part where the GPU holds them newer:
    // its pixels there patched into the GPU's memory once it is done
    // (ApplyPatch), not the blocks brought back first (the CPU would wait for
    // every draw before them).
    struct Patch {
        gs::Gs::TouchSeen transfer{};
        std::vector<u32> blocks;            // sorted
    } patch;
    // The CLUT, in rows of 16 entries (bit r for row r): which the GS model
    // holds as loaded (a load from blocks the CPU has), which the GPU's copy
    // holds (loaded from GPU memory, where the GPU drew them, or sent over).
    // Every row is at least one of the two. A GPU load bumps its rows'
    // generations, which key the textures read through them.
    u32 clut_cpu = 0xFFFF, clut_gpu = 0;
    u64 clut_generation[16] = {};
    // A hash of each CLUT row, as of `clut_hashed` loads (ClutHash): those of
    // `clut_hashed_rows`.
    u64 clut_hashed = ~0ull, clut_row_hash[16] = {};
    u32 clut_hashed_rows = 0;

    // Bumped by whatever could change what OnDraw works out for a primitive from
    // its registers alone - an image's staleness, memory synced, a write-back, a
    // CLUT load, a texture decoded or released, an image made or reloaded, a
    // draw outside the blocks its target had dirty: while it stands still, a
    // primitive with the registers of the one before draws as that one did
    // (OnDraw's fast path).
    u64 mutations = 0;
    // The renderer's DrawTriangles calls (DrawOn), for the fast path's
    // DrawTrianglesAgain: its state the last one drawn only if nothing has
    // drawn since.
    u64 draws = 0;
    // The registers of the primitive before, and nothing changed since: its
    // state, target and depth buffer again (most of a frame's tens of
    // thousands of primitives; the lookups and checks were half the GS
    // thread's time).
    struct Fast {
        bool valid = false;
        u64 mutations = 0;
        const gs::Context* context = nullptr;
        u64 regs[13] = {};
        u32 rows = 0, zmax = 0;
        ps2gpu::GsDrawState state;
        Owned* target = nullptr;
        Owned* depth = nullptr;
        Owned* source = nullptr;    // a target sampled as the texture: fast only while it is not stale
        bool draws_colour = false;
        u32 y_offset = 0, t_offset = 0, th = 1;     // Containing's: the target's rows, the texture's
        u64 last_draw = ~0ull;      // `draws` after the last draw of this state
        u64 generation = ~0ull;     // the GS's register changes then (DrawCall::generation)
        // What DrawSame needs of it, worked out once: only for a triangle
        // (not a sprite, a line or a point) of a target of its own.
        bool triangle = false;
        alignas(16) float outside[4] = {};      // the scissor: right, bottom, -left, -top
        alignas(16) float inside[4] = {};       // left, top, -(right + 1), -(bottom + 1)
        alignas(16) u32 most[4] = {};           // a vertex's first half at most: Z's (`zmax`), the rest anything
        bool uv = false;                        // UV, not ST
        alignas(16) float per_texel[4] = {};    // ...times this
    } fast;
    // The image Use was last asked for (`owned`'s elements stay put).
    Owned* last_used = nullptr;
    u32 last_used_key = 0;
    // Shuffle's verdict on each place a sprite was drawn, and the layouts it reads.
    struct Shuffled { bool ok, in_place; };
    std::map<std::tuple<u32, u32, u32, u32, u32, u32, int, int, int, int, int, int, u32, u32>, Shuffled> shuffles;
    WordPixels shuffle_target, shuffle_depth;
    // ZIntoColour's pieces for each place, and its layout.
    struct ZPiece { int x0, y0, x1, y1, dx, dy; };
    struct ZPieces { bool ok; std::vector<ZPiece> pieces; };
    std::map<std::tuple<u32, u32, u32, u32, u32, u32, int, int, int, int>, ZPieces> z_pieces;
    WordPixels z_target;
    // When the device was lost, of late (RecoverLostGpu).
    std::deque<std::chrono::steady_clock::time_point> losses;
};

/* Whether the CLUT has rows the GPU's copy lacks. */
bool ClutRowsCpuOnly(const Bridge& b) { return (b.clut_cpu & ~b.clut_gpu) != 0; }

/* Blocks [begin, end) whose copy on one side is behind the other's brought up
   to date, in runs: `to_gpu` the GPU's from the CPU's, else the CPU's from the
   GPU's (which waits for the GPU). */
void Coherent(Bridge& b, u32 begin, u32 end, bool to_gpu) {
    end = std::min(end, 16384u);
    const u8 behind = to_gpu ? Bridge::kCpuNewer : Bridge::kGpuNewer;
    u8* bytes = b.model.memory.data();
    const u8* blocks = b.blocks.data();
    for (u32 i = begin; i < end;) {
        // To the next block behind (memchr, sixteen at a time and more: a
        // reload looks over all of an image's blocks, ~300 times a picture,
        // and finds none behind, or few).
        const void* found = std::memchr(blocks + i, behind, end - i);
        if (!found) break;
        i = u32(static_cast<const u8*>(found) - blocks);
        u32 j = i;
        while (j < end && b.blocks[j] == behind) b.blocks[j++] = Bridge::kSame;
        if (to_gpu) {
            b.renderer->MemoryWrite(i, j, bytes + std::size_t(i) * 256);
        } else {
            b.renderer->MemoryRead(i, j, bytes + std::size_t(i) * 256);
            std::fill(b.drawn.begin() + i, b.drawn.begin() + j, u8(0));
        }
        i = j;
    }
}

/* `o` stale for `why`, in the rows over blocks [b0, b1) (all of it, past its
   blocks or by default), another image of format `by` drawn there. */
void MarkStale(Bridge& b, Owned& o, int why, u32 b0 = 0, u32 b1 = ~0u, const Pages* pages = nullptr, u32 by = gs::PSMCT32) {
    if (o.done) return;
    ++b.mutations;
    Pages changed;
    if (pages) {
        changed = *pages;
    } else if (b1 != ~0u && b0 < b1) {
        for (u32 p = b0 / 32; p <= (b1 - 1) / 32 && p < 512; ++p) changed.set(p);
    } else {
        changed.set();
    }
    o.stale_pages |= changed;
    if (by != gs::PSMCT24 && by != gs::PSMZ24) o.stale_top |= changed;
    u32 r0 = 0, r1 = ~0u;
    if (b1 != ~0u && b0 < b1 && b1 > o.begin) {
        const u32 page_rows = Is16(o.psm) ? 64 : 32, row_blocks = std::max(1u, o.fbw) * 32;
        r0 = (std::max(b0, o.begin) - o.begin) / row_blocks * page_rows;
        r1 = (b1 - o.begin + row_blocks - 1) / row_blocks * page_rows;
    }
    o.by16 = (o.stale ? o.by16 : true) && Is16(by);
    if (!o.stale) {
        o.stale = true;
        o.why = why;
        o.stale_row0 = r0;
        o.stale_row1 = r1;
    } else {
        o.stale_row0 = std::min(o.stale_row0, r0);
        o.stale_row1 = std::max(o.stale_row1, r1);
    }
}

/* The columns [first, end) of image `o` that `pages` reach (a page is 64
   pixels wide in every format), within [0, limit), as PagesOf numbers
   them; all of them where not known (none; an image reaching past the end
   of local memory, whose pages there PagesOf leaves out; a page before it). */
void ColumnsOf(const Owned& o, const Pages& pages, u32 limit, u32* first, u32* end) {
    *first = 0;
    *end = limit;
    const u32 fbw = std::max(1u, o.fbw), base = o.begin / 32;
    u32 lo = ~0u, hi = 0;
    if (pages.none() || o.full_end > 16384) return;
    for (u32 p = 0; p < 512; ++p) {
        if (!pages.test(p)) continue;
        if (p < base) return;
        const u32 col = (p - base) % fbw;
        lo = std::min(lo, col);
        hi = std::max(hi, col);
    }
    *first = std::min(lo * 64, limit);
    *end = std::min((hi + 1) * 64, limit);
}

/* [Burnout] Whether this block holds pixels of `o` within those drawn so far. (The game keeps palettes in the part
   of a page that its targets leave free.) */
bool Covers(const Owned& o, u32 block) {
    const u32 page = block / 32, base = o.begin / 32;
    if (page < base) return false;
    static const auto places = [] {         // each block's pixels in its page, for each format
        std::array<std::array<std::array<u8, 2>, 32>, 64> at{};
        u32 none;
        for (const u32 psm : {gs::PSMCT32, gs::PSMCT24, gs::PSMCT16, gs::PSMCT16S, gs::PSMZ32, gs::PSMZ24, gs::PSMZ16, gs::PSMZ16S})
            for (u32 y = 0; y < (Is16(psm) ? 64u : 32u); y += 8)
                for (u32 x = 0; x < 64; x += Is16(psm) ? 16 : 8)
                    at[psm][gs::Memory::Address(0, 1, x, y, psm, &none) / 256 % 32] = {u8(x), u8(y)};
        return at;
    }();
    const u32 fbw = std::max(1u, o.fbw);
    const auto& at = places[o.psm % 64][block % 32];
    return (page - base) % fbw * 64 + at[0] < o.x1 && (page - base) / fbw * (Is16(o.psm) ? 64 : 32) + at[1] < o.y1;
}

/* [Burnout] FRAME, a bit the console ignores, from the game's glow (src/burnout_effects.cpp): the depth buffer's
   memory is the effects' from here to the end of the picture. What it holds is not written back, and what they
   draw over it does not come back: the menus' and the dials' draws over it are nearer than anything. */
constexpr u64 kDepthDone = u64(1) << 23;

void DepthDone(Bridge& b, Owned& z) {
    ++b.mutations;
    z.done = true;
    z.stale = z.stale_beyond = z.gpu_newer = z.drew_top = false;
    z.stale_pages.reset();
    z.stale_top.reset();
    z.stale_row0 = 0;
    z.stale_row1 = ~0u;
    z.dirty_pages.reset();
    z.dirty_begin = ~0u;
    z.dirty_end = 0;
}

/* [Burnout] Whether `o` drew on this block what it has yet to write back, or on one of [begin, end). */
bool DrewOn(const Owned& o, u32 block) { return o.dirty_pages[block / 32] && Covers(o, block); }

bool Holds(const Owned& o, u32 begin, u32 end) {
    if (!o.gpu_newer) return false;
    for (u32 i = std::max(begin, o.dirty_begin); i < std::min({end, o.dirty_end, 16384u}); ++i)
        if (DrewOn(o, i)) return true;
    return false;
}

/* What the GPU drew into an image, swizzled into the GPU's local memory - on
   the GPU, nothing waiting. */
void WriteBack(Bridge& b, Owned& o) {
    ++b.mutations;
    o.gpu_newer = false;
    // Only the columns of the pages drawn since (a page is 64 pixels wide in
    // every format): the fog's triangles in splitscreen's lower view, a few
    // columns each, wrote back the depth buffer's whole width ~110 times a
    // frame.
    u32 first_col = 0, end_col = o.x1;
    ColumnsOf(o, o.dirty_pages, o.x1, &first_col, &end_col);
    const u8 drew = o.drew_top ? Bridge::kDrawnLow | Bridge::kDrawnTop : Bridge::kDrawnLow;
    const u32 page_height = Is16(o.psm) ? 64 : 32, columns = std::max(1u, o.fbw);
    for (u32 p = o.begin / 32; p < 512; ++p) {
        if (!o.dirty_pages[p]) continue;
        const u32 at = p - o.begin / 32;        // most pages whole
        const bool whole = (at % columns + 1) * 64 <= o.x1 && (at / columns + 1) * page_height <= o.y1;
        for (u32 i = p * 32; i < p * 32 + 32; ++i)
            if (whole || DrewOn(o, i)) b.drawn[i] |= drew;
    }
    o.dirty_pages.reset();
    o.drew_top = false;
    if (o.dirty_end <= o.dirty_begin) return;
    // Only the rows drawn into since the last write-back: the image's other
    // rows may be stale - another image drew over them since, and memory has
    // that, not this.
    const u32 page_rows = Is16(o.psm) ? 64 : 32, row_blocks = std::max(1u, o.fbw) * 32;
    const u32 first = (o.dirty_begin - o.begin) / row_blocks * page_rows;
    const u32 last = std::min(o.y1, (o.dirty_end - o.begin) / row_blocks * page_rows);
    // Blocks the CPU wrote go over first: the image covers them only in part.
    Coherent(b, o.dirty_begin, o.dirty_end, true);
    const bool done = o.depth ? b.renderer->DepthToMemory(o.fbp, o.width, o.height, o.fbw, o.psm, end_col, last, first,
                                                          first_col)
                              : b.renderer->TargetToMemory(o.fbp, o.fbw, o.psm, end_col, last, first, first_col);
    // [Burnout] The blocks it covers alone: the others are as they were, on both sides.
    for (u32 i = o.dirty_begin; done && i < std::min(o.dirty_end, 16384u); ++i)
        if (Covers(o, i)) b.blocks[i] = Bridge::kGpuNewer;
    o.dirty_begin = ~0u;
    o.dirty_end = 0;
}

/* Before the CPU reads or writes local memory [begin, end): what the GPU drew
   there comes back to it; written, the GPU images there must reload. */
void ApplyPatch(Bridge& b);

void Sync(Bridge& b, u32 begin, u32 end, bool write, const Owned* except = nullptr) {
    ++b.mutations;
    ApplyPatch(b);
    for (Owned& o : b.owned)
        if (&o != except && (write ? o.gpu_newer && o.dirty_begin < end && begin < o.dirty_end : Holds(o, begin, end))) WriteBack(b, o);
    Coherent(b, begin, end, false);
    if (write) std::fill(b.blocks.begin() + begin, b.blocks.begin() + std::min(end, 16384u), Bridge::kCpuNewer);
    for (Owned& o : b.owned) {
        if (&o == except) continue;
        if (!write || end <= o.begin || o.full_end <= begin) continue;
        if (begin < o.end) {
            MarkStale(b, o, 1, begin, end);
        } else {
            o.stale_beyond = true;
        }
    }
    if (write && begin < end) b.InvalidateTextures(begin, end);
}

/* An image transfer about to write blocks [begin, end) (Gs::on_write): the
   blocks it writes in part come back from the GPU first, those it writes
   whole need nothing of what was there - a read-back waits for all the GPU
   has queued, and a race's texture uploads into blocks the GPU drew over
   cost a wait each (1,400 of ~6 ms in a minute of racing, 4 KB each). */
void SyncWrite(Bridge& b, u32 begin, u32 end, const u8* cover) {
    ++b.mutations;
    ApplyPatch(b);                          // one before it, if it never finished
    u32 first = end, last = begin;          // the blocks written
    for (u32 i = begin; i < end; ++i)
        if (cover[i - begin]) {
            first = std::min(first, i);
            last = i + 1;
        }
    if (first >= last) return;
    // What the GPU images drew over them into the GPU's memory first (on the
    // GPU, nothing waiting): written back later, it would land over these.
    for (Owned& o : b.owned)
        if (o.gpu_newer && o.dirty_begin < last && first < o.dirty_end) WriteBack(b, o);
    // Blocks written in part where the GPU's are newer: the transfer's pixels
    // patched into the GPU's when it is done, the blocks still the GPU's.
    b.patch.transfer = b.model.last_transfer;
    for (u32 i = first; i < last; ++i)
        if (cover[i - begin] == 1 && b.blocks[i] == Bridge::kGpuNewer) b.patch.blocks.push_back(i);
    for (u32 i = first; i < last; ++i)
        if (cover[i - begin] && !(cover[i - begin] == 1 && b.blocks[i] == Bridge::kGpuNewer)) {
            b.blocks[i] = Bridge::kCpuNewer;
            b.drawn[i] = 0;
        }
    for (Owned& o : b.owned) {
        if (last <= o.begin || o.full_end <= first) continue;
        if (first < o.end) MarkStale(b, o, 1, first, last);
        else o.stale_beyond = true;
    }
    b.InvalidateTextures(first, last);
}

/* The pending patch (Bridge::Patch): each pixel of the transfer's rectangle
   that lies in a block it waits for, its bytes in its word (the CPU's copy
   has them, the transfer written) under the pixel's mask - 32, 24 or 16
   bits, a byte, a nibble - into the GPU's memory. */
void ApplyPatch(Bridge& b) {
    if (b.patch.blocks.empty()) return;
    const gs::Gs::TouchSeen t = b.patch.transfer;
    std::vector<u32> blocks;
    blocks.swap(b.patch.blocks);
    std::sort(blocks.begin(), blocks.end());
    blocks.erase(std::unique(blocks.begin(), blocks.end()), blocks.end());
    u32 bytes = 0, base_mask = 0;
    switch (t.psm) {
        case 0x00: case 0x30: bytes = 4; base_mask = 0xFFFFFFFFu; break;          // CT32, Z32
        case 0x01: case 0x31: bytes = 3; base_mask = 0x00FFFFFFu; break;          // CT24, Z24
        case 0x02: case 0x0A: case 0x32: case 0x3A: bytes = 2; base_mask = 0xFFFFu; break;
        case 0x13: bytes = 1; base_mask = 0xFFu; break;                           // T8
        case 0x14: bytes = 0; base_mask = 0xFu; break;                            // T4
        default: return;                    // (Touch sends no others here)
    }
    const u8* memory = b.model.memory.data();
    std::map<u32, u32> masks;               // word -> its mask
    for (u32 y = t.y; y < t.y + t.h; ++y)
        for (u32 x = t.x; x < t.x + t.w; ++x) {
            u32 nibble = 0;
            const u32 address = gs::Memory::Address(t.bp, t.bw, x % 2048, y % 2048, t.psm, &nibble);
            if (!std::binary_search(blocks.begin(), blocks.end(), address / 256)) continue;
            const u32 shift = bytes ? (address % 4) * 8 : (address % 4) * 8 + 4 * nibble;
            masks[address / 4] |= base_mask << shift;
        }
    std::vector<u32> words;
    words.reserve(masks.size() * 3);
    for (const auto& [word, mask] : masks) {
        u32 value;
        std::memcpy(&value, memory + std::size_t(word) * 4, 4);
        words.insert(words.end(), {word, value, mask});
    }
    b.renderer->MemoryPatch(words.data(), masks.size());
}

/* A target or depth buffer about to be drawn into or sampled: up to date with
   memory and whatever else the GPU drew over its blocks. */
Owned& Use(Bridge& b, u32 fbp, u32 fbw, u32 psm, bool depth, u32 width, u32 height, u32 rows) {
    // Tens of thousands of draws a frame go to the same target as the one
    // before: that one, without the map (its elements stay put).
    const u32 key = Images::Key(fbp, fbw, psm, depth);
    if (!b.last_used || key != b.last_used_key) {
        b.last_used = b.owned.Find(key);
        if (!b.last_used) b.last_used = &b.owned.Make(key);
        b.last_used_key = key;
    }
    Owned& o = *b.last_used;
    if (!o.width) {
        o.fbp = fbp;
        o.fbw = fbw;
        o.psm = psm;
        o.depth = depth;
        o.width = width;
        o.height = height;
        std::tie(o.begin, o.end) = Blocks(fbp, fbw, psm, rows);
        o.full_end = Blocks(fbp, fbw, psm, height).second;
        o.drawn_end = o.begin;
        o.stale_pages.set();
        o.stale_top.set();
    } else {
        const u32 end = Blocks(fbp, fbw, psm, rows).second;
        if (end > o.end) {
            o.end = end;
            o.checked = 0;
            if (o.stale_beyond) MarkStale(b, o, 1);     // rows drawn over before it reached them (stale or not)
        }
    }
    if (!o.stale && o.checked == b.newer_epoch) return o;
    ++b.mutations;
    // Another image's drawing over these blocks reaches this one through memory.
    for (Owned& other : b.owned)
        if (&other != &o && other.gpu_newer && other.dirty_begin < o.end && o.begin < other.dirty_end) {
            const u32 b0 = other.dirty_begin, b1 = other.dirty_end;
            WriteBack(b, other);
            MarkStale(b, o, 3, b0, b1, nullptr, other.psm);
        }
    o.checked = b.newer_epoch;
    if (o.stale) {
        // Loaded from the GPU's local memory, the CPU's writes there first -
        // and its own drawing not yet there: an image goes stale for rows
        // another drew over while newer than memory in rows of its own.
        if (o.gpu_newer) WriteBack(b, o);
        Coherent(b, o.begin, o.full_end, true);
        const u32 r0 = std::min(o.stale_row0, o.height), r1 = std::min(o.stale_row1, o.height);
        // A 32-bit image stale only from a 16-bit view's drawing over it (the
        // race's depth into the frame's alpha): its own colour kept where only
        // alpha changed (ReloadKeepsColour) - not a picture as memory holds it.
        b.renderer->ReloadKeepsColour(o.by16 && !Is16(o.psm));
        // Depth buffers come back whole: the renderer keeps one a target
        // size over the same memory, and a part of one reloaded left the
        // race's garage a few pixels off the software GS.
        if ((r0 == 0 && r1 >= o.height) || depth) {
            if (depth) b.renderer->DepthFromMemory(o.fbp, o.width, o.height, o.fbw, o.psm);
            else b.renderer->TargetFromMemory(o.fbp, o.fbw, o.psm, o.width, o.height);
        } else if (r0 < r1) {
            if (depth) b.renderer->DepthRowsFromMemory(o.fbp, o.width, o.height, o.fbw, o.psm, r0, r1 - r0);
            else {
                // The stale pages' columns alone (the image is memory's
                // elsewhere: written back first, above): the fog's own
                // texture view, a 1024-wide one, came back whole for a few
                // columns of drawing ~110 times a splitscreen frame.
                u32 c0 = 0, c1 = o.width;
                ColumnsOf(o, o.stale_pages, o.width, &c0, &c1);
                b.renderer->TargetRowsFromMemory(o.fbp, o.fbw, o.psm, o.width, o.height, r0, r1 - r0, c0, c1);
            }
        }
        b.renderer->ReloadKeepsColour(false);
        o.stale_row0 = 0;
        o.stale_row1 = ~0u;
        o.stale_pages.reset();
        o.stale_top.reset();
        o.stale = o.stale_beyond = false;
    }
    return o;
}

/* The pages of `o` under its pixels [x0, x1) x [y0, y1) (64x32 a page, 64x64
   16-bit). */
Pages PagesOf(const Owned& o, u32 x0, u32 x1, u32 y0, u32 y1) {
    Pages pages;
    const u32 shift = Is16(o.psm) ? 6 : 5, fbw = std::max(1u, o.fbw);       // a page's rows: 64 or 32
    x1 = std::min(x1, fbw * 64);
    x0 = std::min(x0, x1 ? x1 - 1 : 0);
    x1 = std::max(x1, x0 + 1);
    y1 = std::max(y1, y0 + 1);
    for (u32 py = y0 >> shift; py <= (y1 - 1) >> shift; ++py)
        for (u32 px = x0 / 64; px <= (x1 - 1) / 64; ++px) {
            const u32 page = o.begin / 32 + py * fbw + px;
            if (page < 512) pages.set(page);
        }
    return pages;
}

#if defined(_MSC_VER)
#define PS2HOST_NOINLINE __declspec(noinline)
#else
#define PS2HOST_NOINLINE __attribute__((noinline))
#endif

/* [Burnout] Whether a draw writes the top byte of its target's words. */
bool DrawsTop(const ps2gpu::GsDrawState& s) { return Is16(s.psm) || (s.psm != gs::PSMCT24 && s.psm != gs::PSMZ24 && s.fbmsk >> 24 != 0xFF); }

PS2HOST_NOINLINE void DrewAnew(Bridge& b, Owned& o, u32 x0, u32 x1, u32 y1, u32 y0);

/* After the GPU drew into `o`, pixels [x0, x1) x [y0, y1): memory and the
   other images over those blocks are behind. [Burnout] top: the top byte of its words drawn too. */
inline void Drew(Bridge& b, Owned& o, u32 x0, u32 x1, u32 y1, u32 y0, bool top = true) {
    o.drew_top |= top;
    // [Burnout] On one page, dirty already (most primitives): newer than memory
    // there, its blocks dirty, the rows it reaches drawn - only the pixels
    // drawn so far and the serial move (as in DrewAnew, the rest unchanged; a
    // write-back clears the pages).
    const u32 shift = Is16(o.psm) ? 6 : 5, page = o.begin / 32 + (y0 >> shift) * o.fbw + x0 / 64;
    if (x0 < x1 && y0 < y1 && x0 / 64 == (x1 - 1) / 64 && y0 >> shift == (y1 - 1) >> shift && x1 <= o.width &&
        x1 <= o.fbw * 64 && y1 <= o.height && page < 512 && o.dirty_pages[page]) {
        o.x1 = std::max(o.x1, x1);
        o.y1 = std::max(o.y1, y1);
        o.drawn_serial = ++b.serial;
    } else {
        DrewAnew(b, o, x0, x1, y1, y0);
    }
    if (top) o.drawn_top_serial = o.drawn_serial;
}

void DrewAnew(Bridge& b, Owned& o, u32 x0, u32 x1, u32 y1, u32 y0) {
    const u32 shift = Is16(o.psm) ? 6 : 5, fbw = std::max(1u, o.fbw), row_blocks = fbw * 32;    // a page's rows: 64 or 32
    y1 = std::min(std::max(y1, y0 + 1), o.height);
    y0 = std::min(y0, y1 - 1);
    // Already newer than memory over these pages: the others over them were
    // made stale then (any reloaded since wrote this one back first).
    const u32 cx1 = std::min(x1, fbw * 64);
    const u32 cx0 = std::min(x0, cx1 ? cx1 - 1 : 0);
    const u32 r[4] = {cx0 / 64, (std::max(cx1, cx0 + 1) - 1) / 64, y0 >> shift, (y1 - 1) >> shift};
    // On pages all dirty: as in Drew.
    bool dirty = o.begin / 32 + r[3] * fbw + r[1] < 512;
    for (u32 py = r[2]; dirty && py <= r[3]; ++py)
        for (u32 px = r[0]; dirty && px <= r[1]; ++px) dirty = o.dirty_pages[o.begin / 32 + py * fbw + px];
    if (dirty) {
        o.x1 = std::max(o.x1, std::min(x1, o.width));
        o.y1 = std::max(o.y1, y1);
        o.drawn_serial = ++b.serial;
        return;
    }
    const u32 db = o.begin + r[2] * row_blocks;
    const u32 de = o.begin + (r[3] + 1) * row_blocks;
    const Pages pages = PagesOf(o, x0, x1, y0, y1);
    const bool inside = o.gpu_newer && db >= o.dirty_begin && de <= o.dirty_end && (pages & ~o.dirty_pages).none();
    o.gpu_newer = true;
    o.x1 = std::max(o.x1, std::min(x1, o.width));
    o.y1 = std::max(o.y1, y1);
    o.drawn_end = std::max(o.drawn_end, Blocks(o.fbp, o.fbw, o.psm, o.y1).second);
    o.end = std::max(o.end, o.drawn_end);
    o.dirty_begin = std::min(o.dirty_begin, db);
    o.dirty_end = std::max(o.dirty_end, de);
    o.dirty_pages |= pages;
    o.drawn_serial = ++b.serial;    // textures over it decoded before this are out of date
    if (inside) return;
    ++b.mutations;
    ++b.newer_epoch;
    for (Owned& other : b.owned) {
        if (&other == &o || de <= other.begin || other.full_end <= db) continue;
        if (db < other.end) {
            MarkStale(b, other, 2, db, de, &pages, o.psm);
        } else {
            other.stale_beyond = true;
        }
    }
}

/* The pages of target `o` a primitive sampling it as a TW x TH texture can
   read, by its texture coordinates (a texel more each side, for bilinear
   filtering); false where that is not known - the region modes, a texture
   wider than the buffer, a vertex with Q not above 0. Perspective-correct
   coordinates inside a triangle are weighted means of its vertices' S/Q and
   T/Q (weights the barycentrics times Q, all positive), so they lie between
   the vertices' least and greatest. */
bool SampledPages(const Owned& o, u64 clamp, u32 tw, u32 th, const ps2gpu::GsVertex* v, std::size_t n, Pages* out) {
    const u32 wms = u32(clamp & 3), wmt = u32(clamp >> 2 & 3);
    if (wms > 1 || wmt > 1 || tw > std::max(1u, o.fbw) * 64 || !n) return false;
    float s0 = 0, s1 = 0, t0 = 0, t1 = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (!(v[i].q > 0)) return false;
        const float s = v[i].s / v[i].q, t = v[i].t / v[i].q;
        if (!std::isfinite(s) || !std::isfinite(t)) return false;
        if (i == 0 || s < s0) s0 = s;
        if (i == 0 || s > s1) s1 = s;
        if (i == 0 || t < t0) t0 = t;
        if (i == 0 || t > t1) t1 = t;
    }
    // Texels [lo, hi) of `size`: the whole span where REPEAT would wrap.
    const auto span = [](float c0, float c1, u32 size, u32 mode, u32* lo, u32* hi) {
        const float a = std::floor(c0 * float(size)) - 1, b = std::ceil(c1 * float(size)) + 1;
        if (mode == 0 && (a < 0 || b > float(size))) {
            *lo = 0;
            *hi = size;
            return;
        }
        *lo = u32(std::clamp(a, 0.0f, float(size - 1)));
        *hi = u32(std::clamp(b, float(*lo + 1), float(size)));
    };
    u32 x0, x1, y0, y1;
    span(s0, s1, tw, wms, &x0, &x1);
    span(t0, t1, th, wmt, &y0, &y1);
    *out = PagesOf(o, x0, x1, y0, y1);
    return true;
}

/* Target `o` about to be sampled as a texture, over `pages`: brought up to
   date (Use) only if what it lacks lies there - changed under it since it
   was loaded, or drawn by another image the GPU has not written back.
   [Burnout] top: its words' top bytes alone are read (PSMT8H), which a 24-bit
   image's drawing leaves (HighBitsOf24): the race's smoke is a texture in those
   of the depth buffer, written back and reloaded for it every picture. */
void Sample(Bridge& b, Owned& o, const Pages& pages, bool top) {
    bool needed = o.stale && ((top ? o.stale_top : o.stale_pages) & pages).any();
    for (auto it = b.owned.begin(); !needed && it != b.owned.end(); ++it)
        needed = &*it != &o && (*it).gpu_newer && !(top && ((*it).psm == gs::PSMCT24 || (*it).psm == gs::PSMZ24)) &&
                 ((*it).dirty_pages & pages).any();
    if (needed) Use(b, o.fbp, o.fbw, o.psm, false, o.width, o.height, 1);   // sampling grows nothing
}

/* A 64-bit hash of `size` bytes. [Burnout] Upstream's is XXH3, a dependency for this
   one call: four lanes of the same multiply and fold. */
u64 MixHash(u64 a, u64 b) {
#if defined(_MSC_VER) && defined(_M_X64)
    u64 high;
    const u64 low = _umul128(a, b, &high);
    return low ^ high;
#elif defined(__SIZEOF_INT128__)
    const unsigned __int128 product = (unsigned __int128)a * b;
    return u64(product) ^ u64(product >> 64);
#else
    const u64 a0 = u32(a), a1 = a >> 32, b0 = u32(b), b1 = b >> 32;
    const u64 middle = a1 * b0 + (a0 * b0 >> 32), other = a0 * b1 + u32(middle);
    return (a * b) ^ (a1 * b1 + (middle >> 32) + (other >> 32));
#endif
}

u64 Hash(const u8* data, std::size_t size) {
    const auto word = [](const u8* p) {
        u64 v;
        std::memcpy(&v, p, 8);
        return v;
    };
    u64 lanes[4] = {size * 0x9E3779B97F4A7C15ull, 0xD6E8FEB86659FD93ull, 0xA0761D6478BD642Full, 0xE7037ED1A0B428DBull};
    for (; size >= 64; data += 64, size -= 64)
        for (int i = 0; i < 4; ++i)
            lanes[i] = MixHash(word(data + 16 * i) ^ lanes[i], word(data + 16 * i + 8) ^ 0x8EBC6AF09C88C6E3ull);
    u8 tail[64] = {};
    std::memcpy(tail, data, size);
    for (int i = 0; i < 4; ++i)
        lanes[i] = MixHash(word(tail + 16 * i) ^ lanes[i], word(tail + 16 * i + 8) ^ 0x589965CC75374CC3ull);
    return MixHash(lanes[0] ^ lanes[1], lanes[2] ^ lanes[3] ^ 0x1D8E4E27C47D124Full);
}

bool GpuHolds(const Bridge& b, u32 begin, u32 end);

/* A texture of the top byte of each 32-bit word (PSMT8H) or a nibble of it
   (PSMT4HL, PSMT4HH) over a 24-bit image (PSMCT24, PSMZ24): the image's
   drawing writes the word's other 24 bits only (the GS's; and its
   write-backs keep the top byte, swizzle.comp) - nothing the texture reads.
   Burnout 3's explosions keep an 8-bit image in the depth buffer's top
   bytes and draw over the depth as they sample it: each primitive had the
   depth written back and the texture decoded again (at 3x, the GPU a third
   of a picture's time behind). */
bool HighBitsOf24(u32 texture_psm, u32 image_psm) {
    return (texture_psm == gs::PSMT8H || texture_psm == gs::PSMT4HL || texture_psm == gs::PSMT4HH) &&
           (image_psm == gs::PSMCT24 || image_psm == gs::PSMZ24);
}

bool Palettized(u32 psm) {
    return psm == gs::PSMT8 || psm == gs::PSMT4 || psm == gs::PSMT8H || psm == gs::PSMT4HL || psm == gs::PSMT4HH;
}

/* The CLUT rows a palettized texture reads: all 16 for 8-bit, CSA's for 4-bit. */
u32 ClutRowsOf(u32 psm, u32 csa) {
    if (!Palettized(psm)) return 0;
    return (psm == gs::PSMT8 || psm == gs::PSMT8H) ? 0xFFFFu : 1u << (csa % 16);
}

/* The CLUT rows a palettized texture reads, as a hash: their entries where
   the GS model holds them, their generation where only the GPU does. */
u64 ClutHash(Bridge& b, u32 psm, u32 csa) {
    const u32 rows = ClutRowsOf(psm, csa);
    if (!rows) return 0;
    // Hashed once a load: hundreds of thousands of palettized draws a frame.
    if (b.clut_hashed != b.model.clut_loads()) {
        b.clut_hashed = b.model.clut_loads();
        b.clut_hashed_rows = 0;
    }
    for (u32 r = 0, left = rows & ~b.clut_hashed_rows; left; ++r, left >>= 1)
        if (left & 1) b.clut_row_hash[r] = Hash(reinterpret_cast<const u8*>(b.model.Clut().data() + r * 16), 64);
    b.clut_hashed_rows |= rows;
    u64 hash = 0x9E3779B97F4A7C15ull;
    for (u32 r = 0; r < 16; ++r) {
        if (!(rows >> r & 1)) continue;
        const u64 row = (b.clut_cpu >> r & 1) ? b.clut_row_hash[r] : ~(b.clut_generation[r] * 0xC2B2AE3D27D4EB4Full);
        hash = (hash ^ row ^ r) * 0xFF51AFD7ED558CCDull;
    }
    return hash;
}

/* [Burnout] Whether the CPU's copy has these texels as they are, though the GPU may hold their blocks: nothing was
   drawn on them since. */
bool Undrawn(const Bridge& b, u32 tbp, u32 tbw, u32 w, u32 h, u32 psm) {
    const bool top = psm == gs::PSMT8H || psm == gs::PSMT4HL || psm == gs::PSMT4HH;
    const u32 bw = psm == gs::PSMT4 ? 32 : psm == gs::PSMT8 ? 16 : 8, bh = bw == 8 ? 8 : 16;
    Pages drawing;
    const auto drew = [&](const Owned& o) { return o.gpu_newer && (o.drew_top || !top); };
    for (const Owned& o : b.owned)
        if (drew(o)) drawing |= o.dirty_pages;
    u32 nibble;
    for (u32 y = 0; y < h; y += bh)
        for (u32 x = 0; x < w; x += bw) {
            const u32 block = gs::Memory::Address(tbp, tbw, x, y, psm, &nibble) / 256 & 0x3FFF;
            if (b.drawn[block] & (top ? Bridge::kDrawnTop : 0xFF)) return false;
            if (drawing[block / 32])
                for (const Owned& o : b.owned)
                    if (drew(o) && DrewOn(o, block)) return false;
        }
    return true;
}

/* A CLUT load (on_clut_load): from the GPU's copy of local memory when the
   GPU holds its blocks newer - the race's crash and glow scenes load CLUTs
   from images just drawn, and bringing those back waited ~8 ms each - else
   left to the GS model. */
bool LoadClut(Bridge& b, u64 tex0, u64 texa) {
    ++b.mutations;
    const u32 psm = Bits(tex0, 20, 6), cbp = Bits(tex0, 37, 14), cpsm = Bits(tex0, 51, 4);
    // CSM2 (bit 55) loads from TEXCLUT's row, at entry 0 whatever CSA: the GS
    // model's load does it (the GPU's knows CSM1 only).
    const bool csm2 = Bits(tex0, 55, 1);
    const u32 csa = csm2 ? 0 : Bits(tex0, 56, 5);
    const u32 rows = ClutRowsOf(psm, csa);
    if (csm2 || !GpuHolds(b, cbp, cbp + 8)) {
        b.clut_cpu |= rows;
        b.clut_gpu &= ~rows;
        return false;
    }
    for (Owned& o : b.owned)
        if (o.gpu_newer && o.dirty_begin < cbp + 8 && cbp < o.dirty_end) WriteBack(b, o);
    Coherent(b, cbp, cbp + 8, true);
    ps2gpu::GsClutLoad load;
    load.cbp = cbp;
    load.cpsm = cpsm;
    load.csa = csa;
    load.eight = psm == gs::PSMT8 || psm == gs::PSMT8H;
    load.texa_lo = u32(texa & 0x80FF);
    load.ta1 = Bits(texa, 32, 8);
    b.renderer->ClutFromMemory(load);
    b.clut_gpu |= rows;
    b.clut_cpu &= ~rows;
    for (u32 r = 0; r < 16; ++r)
        if (rows >> r & 1) ++b.clut_generation[r];
    return true;
}

/* Whether the GPU holds blocks [begin, end) newer than the CPU: an image drawn
   over them and not yet swizzled into GPU memory, or GPU memory newer. */
bool GpuHolds(const Bridge& b, u32 begin, u32 end) {
    for (const Owned& o : b.owned)
        if (Holds(o, begin, end)) return true;
    end = std::min(end, 16384u);
    for (u32 i = begin; i < end; ++i)
        if (b.blocks[i] == Bridge::kGpuNewer) return true;
    return false;
}

/* [Burnout] A texture's name in a pack, from local memory and its palette; false when the packs have none of its kind. */
bool PackKey(Bridge& b, u64 tex0, ps2x::TexturePackKey* key) {
    const gs::Memory& memory = b.model.memory;
    const u32 tbp = u32(tex0) & 0x3FFF, tbw = u32(tex0 >> 14) & 63, bits = u32(tex0 >> 20) & 0x3FFF, psm = bits & 63;
    const u32 w = 1u << (bits >> 6 & 15), h = 1u << (bits >> 10);
    const bool eight = psm == gs::PSMT8 || psm == gs::PSMT8H, four = psm == gs::PSMT4 || psm == gs::PSMT4HL || psm == gs::PSMT4HH;
    if (!b.pack->has(bits) || w > 1024 || h > 1024 || !(eight || four) || !Undrawn(b, tbp, tbw, w, h, psm)) return false;
    u32 palette[256];
    const u32 rows = ClutRowsOf(psm, u32(tex0 >> 56) & 31);
    for (u32 r = 0; r < 16; ++r) {
        if (!(rows >> r & 1)) continue;
        if (!(b.clut_cpu >> r & 1)) return false;
        std::memcpy(palette + r * 16, b.model.Clut().data() + r * 16, 64);
    }
    static thread_local std::vector<std::uint8_t> bytes;
    const u32 bw = eight ? 16 : 32, bh = 16;
    u32 nibble;
    if ((psm == gs::PSMT8 || psm == gs::PSMT4) && w >= bw && h >= bh) {
        bytes.resize(std::size_t(w / bw) * (h / bh) * 256);
        std::uint8_t* to = bytes.data();
        for (u32 y = 0; y < h; y += bh)
            for (u32 x = 0; x < w; x += bw, to += 256)
                std::memcpy(to, memory.data() + (gs::Memory::Address(tbp, tbw, x, y, psm, &nibble) & 0x3FFF00), 256);
    } else {
        bytes.resize(std::size_t(w) * h);
        if (bytes.size() < 16) return false;
        // (The top byte of a block's words, block by block: a sky has 262,144.)
        static const auto places = [] {
            std::array<u8, 64> at{};
            u32 none;
            for (u32 i = 0; i < 64; ++i) at[i] = u8(gs::Memory::Address(0, 1, i % 8, i / 8, gs::PSMCT32, &none) + 3);
            return at;
        }();
        if (psm != gs::PSMT8 && psm != gs::PSMT4 && w >= 8 && h >= 8) {
            for (u32 y = 0; y < h; y += 8)
                for (u32 x = 0; x < w; x += 8) {
                    const u8* block = memory.data() + (gs::Memory::Address(tbp, tbw, x, y, gs::PSMCT32, &nibble) & 0x3FFF00);
                    for (u32 i = 0; i < 64; ++i) {
                        const u8 v = block[places[i]];
                        bytes[std::size_t(y + i / 8) * w + x + i % 8] = psm == gs::PSMT8H ? v : psm == gs::PSMT4HL ? v & 15 : v >> 4;
                    }
                }
        } else {
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x) bytes[std::size_t(y) * w + x] = u8(memory.Read(tbp, tbw, x, y, psm));
        }
    }
    *key = {ps2x::xxh3(bytes.data(), bytes.size()), ps2x::xxh3(palette + (eight ? 0 : (tex0 >> 56 & 15) * 16), eight ? 1024 : 64), bits};
    return true;
}

/* [Burnout] The renderer's key for a pack's image; 0 while it is not on the GPU: its file still read, or this
   picture's share handed over, or no memory for it (the ones drawn last keep theirs). */
u64 PackTexture(Bridge& b, ps2x::TexturePack::Entry& entry) {
    constexpr u64 kEachPicture = 8u << 20;      // (what a picture's time takes without a hitch: 1 GB/s at 120)
    const auto key = [](const ps2x::TexturePack::Entry* e) { return u64(1) << 63 | u64(reinterpret_cast<std::uintptr_t>(e)); };
    if (entry.unusable) return 0;
    const auto found = b.pack_images.find(&entry);
    if (found == b.pack_images.end()) {
        if (!entry.requested) b.pack->load(entry);
        return 0;
    }
    PackImage& image = found->second;
    if (!image.bytes) {
        if (b.pack_frame_bytes >= kEachPicture) return 0;
        while (b.pack_bytes > b.texture_budget || b.pack_sent.size() >= 2048) {
            const auto old = std::min_element(b.pack_sent.begin(), b.pack_sent.end(), [&](auto* x, auto* y) {
                return b.pack_images[x].last_used < b.pack_images[y].last_used; });
            const PackImage& gone = b.pack_images[*old];
            if (gone.last_used + 2 > b.picture) {
                b.pack_frame_bytes = kEachPicture;      // (all drawn: no more looked for in this picture)
                return 0;
            }
            ++b.mutations;
            b.renderer->ReleaseTexture(key(*old));
            b.pack_bytes -= gone.bytes;
            (*old)->requested = false;                  // (read again when it is drawn again)
            b.pack_images.erase(*old);
            *old = b.pack_sent.back();
            b.pack_sent.pop_back();
        }
        image.bytes = std::bit_ceil(u64(image.image->from->data.size()));       // (as the renderer's pieces of memory are)
        b.pack_bytes += image.bytes;
        b.pack_frame_bytes += image.bytes;
        b.pack_sent.push_back(&entry);
        b.renderer->UploadTexture(key(&entry), image.image);
    }
    image.last_used = b.picture;
    const int made = image.image->made;
    if (made == ps2gpu::GsImage::kFailed) {     // a format the GPU lacks, or no memory: the game's own from now on
        entry.unusable = true;
        b.pack_bytes -= image.bytes;
        std::erase(b.pack_sent, &entry);
        b.pack_images.erase(found);
    }
    return made == ps2gpu::GsImage::kMade ? key(&entry) : 0;
}

/* The renderer's key for the texture the current primitive samples, decoded if
   need be: by the CPU from its copy of local memory, or - when the GPU holds
   the texture's blocks newer (the race reads its own targets' alpha as
   PSMT8H textures, its depth buffer as PSMZ16) - by the GPU from its own,
   rather than wait for them to come back. */
u64 CachedTexture(Bridge& b, const gs::Context& c, u64 texa, u32 tw, u32 th) {
    const u32 tbp = Bits(c.tex0, 0, 14), tbw = Bits(c.tex0, 14, 6), psm = Bits(c.tex0, 20, 6);
    // What decides the decoded texels: where and how it is stored (TBP0, TBW,
    // PSM, TW, TH), how a region mode wraps it (CLAMP), TEXA, the CLUT's
    // contents (wherever it was loaded from).
    u64 key = c.tex0 & 0x3FFFFFFFFull;
    if (Bits(c.clamp, 0, 2) >= 2 || Bits(c.clamp, 2, 2) >= 2) key ^= c.clamp * 0xC2B2AE3D27D4EB4Full;
    key ^= texa * 0x165667B19E3779F9ull;
    const u32 clut_rows = ClutRowsOf(psm, Bits(c.tex0, 56, 5));
    key ^= ClutHash(b, psm, Bits(c.tex0, 56, 5)) * 0x27D4EB2F165667C5ull;
    gs::MipLevels mips = gs::LevelsOf(c);
    if (!gs::MipMode(c)) mips.count = 1;        // levels never read: not decoded
    for (u32 n = 1; n < mips.count; ++n) key ^= (u64(mips.tbp[n]) << 6 | mips.tbw[n]) * (0x9E3779B97F4A7C15ull + n);
    Cached& t = b.textures[key];
    if (!t.renderer_key) {
        t.renderer_key = b.next_texture++;
        // (its image as the renderer makes it: TW wide, its levels below one another)
        u64 rows = 0;
        for (u32 n = 0; n < mips.count; ++n) rows += std::max(1u, th >> n);
        t.bytes = u64(tw) * rows * 4;
        b.texture_bytes += t.bytes;
        b.texture_lru.push_front(key);
        t.lru = b.texture_lru.begin();
        ++b.mutations;
        // Every level's blocks (they follow level 0, as a rule).
        t.begin = 16384;
        t.end = 0;
        for (u32 n = 0; n < mips.count; ++n) {
            u32 h = std::max(1u, th >> n);
            // [Burnout] No row past REGION_CLAMP's last (the clamp is in the key): the game shrinks its depth buffer into
            // the memory that follows it.
            if (mips.count == 1 && Bits(c.clamp, 2, 2) == 2) h = std::min(h, Bits(c.clamp, 34, 10) + 1);
            t.begin = std::min(t.begin, mips.tbp[n]);
            t.end = std::max(t.end, std::min(16384u, mips.tbp[n] + std::max(1u, std::max(1u, mips.tbw[n]) * 64 * h *
                                                                                    PixelBits(psm) / 8 / 256 + 32)));
        }
        b.IndexTexture(&t, true);
    } else {
        b.texture_lru.splice(b.texture_lru.begin(), b.texture_lru, t.lru);
    }
    // The GPU drawing over its blocks since it was decoded makes it out of date
    // as surely as memory written there.
    if (t.owned_seen != b.owned.size()) {
        t.over.clear();
        for (const Owned& o : b.owned)
            if (o.begin < t.end && t.begin < o.full_end) t.over.push_back(&o);
        t.owned_seen = b.owned.size();
    }
    // [Burnout] A texture in the words' top bytes: the glow draws over the race's largest, and leaves those.
    const bool top = psm == gs::PSMT8H || psm == gs::PSMT4HL || psm == gs::PSMT4HH;
    for (const Owned* o : t.over)
        if ((top ? o->drawn_top_serial : o->drawn_serial) > t.decoded_serial && o->begin < t.end && t.begin < o->drawn_end &&
            !HighBitsOf24(psm, o->psm)) {
            // Over its blocks or beside them (as the palettes above).
            if (mips.count == 1 && Undrawn(b, tbp, tbw, tw, th, psm)) t.decoded_serial = b.serial;
            else t.valid = false;
            break;
        }
    // Decoded on the GPU, from its copy of local memory and its CLUT, the
    // CPU's newer blocks and CLUT rows sent over first.
    auto gpu_decode = [&] {
        for (Owned& o : b.owned)
            if (o.gpu_newer && o.dirty_begin < t.end && t.begin < o.dirty_end && !HighBitsOf24(psm, o.psm))
                WriteBack(b, o);
        Coherent(b, t.begin, t.end, true);
        ps2gpu::GsTextureDecode d;
        d.tbp = tbp;
        d.tbw = tbw;
        d.psm = psm;
        d.tw = tw;
        d.th = th;
        d.wms = Bits(c.clamp, 0, 2);
        d.wmt = Bits(c.clamp, 2, 2);
        d.minu = Bits(c.clamp, 4, 10);
        d.maxu = Bits(c.clamp, 14, 10);
        d.minv = Bits(c.clamp, 24, 10);
        d.maxv = Bits(c.clamp, 34, 10);
        d.texa_lo = u32(texa & 0x80FF);
        d.ta1 = Bits(texa, 32, 8);
        d.csa = Bits(c.tex0, 56, 5);
        d.levels = mips.count;
        for (u32 n = 0; n < mips.count; ++n) {
            d.level_tbp[n] = mips.tbp[n];
            d.level_tbw[n] = mips.tbw[n];
        }
        // Through the GPU's CLUT, its rows the GPU lacks sent over first.
        d.clut = nullptr;
        if (clut_rows) {
            b.renderer->ClutRows(b.model.Clut().data(), b.clut_cpu & ~b.clut_gpu);
            b.clut_gpu |= b.clut_cpu;
        }
        ++b.mutations;
        b.renderer->TextureFromMemory(t.renderer_key, d);
        t.decoded_serial = b.serial;
    };
    // [Burnout] The pack's image for this content. (A region repeated is no part of an image's own repeat: gs.frag's Replaced.)
    const auto pack_image = [&]() -> ps2x::TexturePack::Entry* {
        ps2x::TexturePackKey name;
        return b.pack && Bits(c.clamp, 0, 2) != 3 && Bits(c.clamp, 2, 2) != 3 && PackKey(b, c.tex0, &name) ? b.pack->find(name) : nullptr;
    };
    // The GPU has newer blocks, or the CLUT rows it reads are only there:
    // decoded there without a look at the CPU's copy ([Burnout] but for its name).
    if (!t.valid && (GpuHolds(b, t.begin, t.end) || (clut_rows & ~b.clut_cpu))) {
        t.image = pack_image();
        t.made = false;
        t.decoded_serial = b.serial;
        b.Validated(&t);
        t.decoded = false;              // the CPU's copy was not read: no hash to compare
    }
    if (!t.valid) {
        Sync(b, t.begin, t.end, false);
        // Games send the same texels again and again (Burnout 3 its textures
        // every frame, through PATH3): decoded again only if its blocks hold
        // something else than when it was last decoded.
        const u64 content = Hash(b.model.memory.data() + std::size_t(t.begin) * 256,
                                 std::size_t(t.end - t.begin) * 256);
        // Something else: decoded on the GPU all the same (texel by texel on
        // the CPU, the race's streamed textures were a twelfth of the GS
        // thread), the hash kept to compare the next time.
        if (!t.decoded || content != t.content) {
            t.made = false;
            t.content = content;
            t.image = pack_image();
        }
        t.decoded_serial = b.serial;
        b.Validated(&t);
        t.decoded = true;
    }
    if (!b.texture_budget) b.texture_budget = std::max<u64>(b.renderer->TextureBudget(), u64(1) << 20);
    u64 renderer_key = t.image ? PackTexture(b, *t.image) : 0;
    if (!renderer_key) {
        if (!t.made) gpu_decode();
        t.made = true;
        renderer_key = t.renderer_key;
    }
    // Keep the cache bounded: the least recently used go - past 4,096 (a race
    // keeps over 2,048 about, and each one evicted came back decoded again) or
    // past the renderer's budget in bytes (a long game's 4,096 large textures
    // took the GPU's whole memory: its next images were not made, the game's
    // surfaces white). Never this draw's own.
    while (b.textures.size() > 1 && (b.textures.size() > 4096 || b.texture_bytes > b.texture_budget)) {
        const u64 old = b.texture_lru.back();
        if (old == key) break;
        b.texture_lru.pop_back();
        auto found = b.textures.find(old);
        if (found != b.textures.end()) {
            ++b.mutations;
            b.renderer->ReleaseTexture(found->second.renderer_key);
            b.IndexTexture(&found->second, false);
            b.texture_bytes -= std::min(b.texture_bytes, found->second.bytes);
            b.textures.erase(found);
        }
    }
    return renderer_key;
}

/* The renderer's vertex is the first 32 bytes of the GS model's (gs::Vertex). */
static_assert(sizeof(ps2gpu::GsVertex) == 32 && offsetof(ps2gpu::GsVertex, s) == offsetof(gs::Vertex, s) &&
              offsetof(ps2gpu::GsVertex, r) == offsetof(gs::Vertex, r) &&
              offsetof(ps2gpu::GsVertex, fog) == offsetof(gs::Vertex, fog));

ps2gpu::GsVertex Convert(const gs::Vertex& v, bool fst, u32 tw, u32 th) {
    ps2gpu::GsVertex out;
    // (Z clamped to the depth format by the caller; 16 bytes at a time, as it was written)
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&out.x), _mm_load_si128(reinterpret_cast<const __m128i*>(&v.x)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&out.s), _mm_load_si128(reinterpret_cast<const __m128i*>(&v.s)));
    if (fst) {
        // TW and TH are powers of two: dividing by 16 and by them is scaling
        // by a power of two, which the reciprocal does exactly.
        out.s = float(v.u) * (1.0f / float(16 * tw));
        out.t = float(v.v) * (1.0f / float(16 * th));
        out.q = 1.0f;
    }
    return out;
}

/* [Burnout] An antialiased line (AA1). The GS draws the two pixels its position lies
   between at each step, each by the part of it that is covered. */
bool SmoothLine(u64 prim) { return ((prim & 7) == 1 || (prim & 7) == 2) && ((prim >> 7) & 1); }

/* The most vertices Triangles gives. */
constexpr std::size_t kMostVertices = 12;

/* A primitive as triangles: sprites as two (the second vertex's colour), lines
   and points as one pixel wide quads. */
std::size_t Triangles(const gs::Gs::DrawCall& call, bool fst, u32 tw, u32 th, ps2gpu::GsVertex* v, bool* gouraud) {
    const u32 type = u32(call.prim & 7);
    auto quad = [&](ps2gpu::GsVertex a, ps2gpu::GsVertex b) {
        ps2gpu::GsVertex ab = b, ba = b;
        ab.x = b.x; ab.y = a.y; ab.t = a.t;
        ba.x = a.x; ba.y = b.y; ba.s = a.s;
        a.r = b.r; a.g = b.g; a.b = b.b; a.a = b.a; a.fog = b.fog; a.z = b.z;   // flat: the second vertex's, Z too
        v[0] = a; v[1] = ab; v[2] = ba; v[3] = ab; v[4] = b; v[5] = ba;
        *gouraud = true;
        return std::size_t(6);
    };
    if (type == 6 && call.count >= 2)
        return quad(Convert(*call.vertices[0], fst, tw, th), Convert(*call.vertices[1], fst, tw, th));
    // Lines and points as the software GS draws them: a pixel per step along
    // the major axis, at the line's position rounded, both ends included. A
    // pixel n is sampled at n, so the band [p - 0.5, p + 0.5) across the line
    // holds exactly the rounded pixel, and the ends reach half a pixel past.
    if (type == 0 && call.count >= 1) {             // a point: its pixel
        ps2gpu::GsVertex a = Convert(*call.vertices[call.count - 1], fst, tw, th), b = a;
        a.x -= 0.5f;
        a.y -= 0.5f;
        b.x += 0.5f;
        b.y += 0.5f;
        return quad(a, b);
    }
    if ((type == 1 || type == 2) && call.count >= 2) {   // a line: a band one pixel across
        ps2gpu::GsVertex a = Convert(*call.vertices[0], fst, tw, th), b = Convert(*call.vertices[1], fst, tw, th);
        const bool flat = std::fabs(b.x - a.x) >= std::fabs(b.y - a.y);
        // [Burnout] A band of two pixels whose alpha falls from the line to both edges: the
        // coverage takes the place of an alpha of 0x80, or of any without blending (the
        // telephone wires along the roads, which were black and hard).
        // shortcut: a texture's alpha other than 0x80 would scale it, when a game draws such lines.
        if (SmoothLine(call.prim)) {
            const bool blends = (call.prim >> 6) & 1;
            if (!*gouraud) a.r = b.r, a.g = b.g, a.b = b.b, a.a = b.a;
            *gouraud = true;
            const auto edge = [&](ps2gpu::GsVertex p, float by) {
                (flat ? p.y : p.x) += by;
                if (by != 0.0f && (p.a == 0x80 || !blends)) p.a = 0;
                else if (!blends) p.a = 0x80;
                return p;
            };
            for (int side = 0; side < 2; ++side) {
                const float by = side ? 1.0f : -1.0f;
                ps2gpu::GsVertex* q = v + side * 6;
                q[0] = edge(a, 0), q[1] = edge(b, 0), q[2] = edge(a, by), q[3] = q[1], q[4] = edge(b, by), q[5] = q[2];
            }
            return 12;
        }
        float& a_major = flat ? a.x : a.y;
        float& b_major = flat ? b.x : b.y;
        const float reach = b_major >= a_major ? 0.5f : -0.5f;
        a_major -= reach;
        b_major += reach;
        ps2gpu::GsVertex a0 = a, a1 = a, b0 = b, b1 = b;
        if (flat) { a0.y -= 0.5f; b0.y -= 0.5f; a1.y += 0.5f; b1.y += 0.5f; }
        else { a0.x -= 0.5f; b0.x -= 0.5f; a1.x += 0.5f; b1.x += 0.5f; }
        v[0] = a0; v[1] = b0; v[2] = a1; v[3] = b0; v[4] = b1; v[5] = a1;
        return 6;
    }
    if (call.count >= 3) {
        for (int i = 0; i < 3; ++i) v[i] = Convert(*call.vertices[i], fst, tw, th);
        return 3;
    }
    return 0;
}

/* A buffer starting inside another's drawing, at the same width and format
   and a whole row of pages down: that one's image, `offset` rows lower -
   drawn into and sampled at the internal resolution, not a second image
   reconciled with it through memory (at 1x). Burnout 3's splitscreen draws
   player 2's post effects into a frame based at the picture's row 224.
   `across`, when given: a target whole pages across into another too (its
   pixels that many to the right) - Burnout 3's glow draws into the second
   page column of its 128-wide strip buffer (D3 of D2). */
Owned* Containing(Bridge& b, u32 fbp, u32 fbw, u32 psm, u32* offset, u32* across = nullptr) {
    // Inside what a buffer of that width has drawn (in any format), not
    // only its memory: buffers laid end to end (Burnout 3's glow chain,
    // 128x128 each) stay apart.
    const u32 block = fbp * 32;
    bool inside = false;
    for (const Owned& o : b.owned)
        if (!o.depth && o.fbw == fbw && o.begin <= block && block < o.drawn_end) {
            inside = true;
            break;
        }
    if (!inside) return nullptr;
    Owned* best = nullptr;
    for (Owned& o : b.owned) {
        if (o.depth || o.fbw != fbw || o.psm != psm || o.fbp >= fbp) continue;
        const u32 pages_across = (fbp - o.fbp) % std::max(1u, fbw);
        if (pages_across && !across) continue;
        const u32 rows = (fbp - o.fbp) / std::max(1u, fbw) * (Is16(psm) ? 64 : 32);
        if (rows >= o.height || (best && o.fbp < best->fbp)) continue;
        best = &o;
        *offset = rows;
        if (across) *across = pages_across * 64;
    }
    return best;
}

void DrawOn(Bridge& s, const ps2gpu::GsDrawState& state, const ps2gpu::GsVertex* v, std::size_t n) {
    ++s.draws;
    s.renderer->DrawTriangles(state, v, n);
}

/* A sprite's Z into its own colour target's memory (OnDraw's z_as_colour),
   drawn into that target itself: a Z format's page is a 32-bit colour
   page with its 32x16 quarters swapped (the block index's bits 3 and 4), so
   each quarter of the sprite is drawn, as the Z's bytes, where its memory is
   in the target - not into an image of its own in the Z format, which the
   target and it then took turns to bring up to date through memory. The
   race's glow lays its threshold down so, 32 columns as colour and the 32
   next to them as Z: twenty such sprites a frame, each a write-back and a
   reload of both (~110 a frame). Only a sprite of one Z, the target's own
   32-bit image, the view and the target over the same pages - checked by
   each quarter's corners. False: drawn as before. */
bool ZIntoColour(Bridge& s, Owned& target, const ps2gpu::GsDrawState& state, u32 zpsm, const ps2gpu::GsVertex* v,
                 std::size_t n, int x_offset, int y_offset) {
    if (!state.sprite_prim || n != 6 || (zpsm != gs::PSMZ24 && zpsm != gs::PSMZ32)) return false;
    if (target.psm != gs::PSMCT32 || target.fbp != state.fbp || target.fbw != state.fbw) return false;
    for (std::size_t i = 1; i < n; ++i)
        if (v[i].z != v[0].z) return false;
    // In the Z's own view: the target's pixels moved back (Containing).
    float lx = v[0].x, hx = v[0].x, ly = v[0].y, hy = v[0].y;
    for (std::size_t i = 1; i < n; ++i) {
        lx = std::min(lx, v[i].x);
        hx = std::max(hx, v[i].x);
        ly = std::min(ly, v[i].y);
        hy = std::max(hy, v[i].y);
    }
    lx -= float(x_offset), hx -= float(x_offset), ly -= float(y_offset), hy -= float(y_offset);
    // The pixels it covers (their centres inside), inside the scissor.
    const int x0 = std::max(int(std::ceil(lx - 0.5f)), state.scissor_x0 - x_offset);
    const int x1 = std::min(int(std::ceil(hx - 0.5f)), state.scissor_x1 + 1 - x_offset);
    const int y0 = std::max(int(std::ceil(ly - 0.5f)), state.scissor_y0 - y_offset);
    const int y1 = std::min(int(std::ceil(hy - 0.5f)), state.scissor_y1 + 1 - y_offset);
    if (x0 < 0 || y0 < 0) return false;
    if (x1 <= x0 || y1 <= y0) return true;
    // Each quarter of a page it reaches: its corners where the target has
    // their memory, the same move for both - found once for each place (the
    // map of the target's words is remade for each target, and splitscreen's
    // two took turns: 15% of the GS thread).
    const auto key = std::make_tuple(target.fbp, target.fbw, target.width | target.height << 16, state.zbp, state.fbw,
                                     zpsm, x0, y0, x1, y1);
    auto known = s.z_pieces.find(key);
    if (known == s.z_pieces.end()) {
        const std::vector<u32>& pixel =
            s.z_target.For(target.fbp * 32, target.fbw, gs::PSMCT32, target.width, target.height);
        auto where = [&](int x, int y, int* cx, int* cy) {
            u32 nibble = 0;
            const u32 p = pixel[(gs::Memory::Address(state.zbp * 32, state.fbw, u32(x), u32(y), zpsm, &nibble) >> 2) &
                                ((1u << 20) - 1)];
            if (!p) return false;
            *cx = int((p - 1) & 0xFFFF);
            *cy = int((p - 1) >> 16);
            return true;
        };
        Bridge::ZPieces f{true, {}};
        for (int ty = y0 / 16 * 16; ty < y1 && f.ok; ty += 16)
            for (int tx = x0 / 32 * 32; tx < x1 && f.ok; tx += 32) {
                Bridge::ZPiece q{std::max(x0, tx), std::max(y0, ty), std::min(x1, tx + 32), std::min(y1, ty + 16), 0, 0};
                int ax, ay, bx, by;
                if (!where(q.x0, q.y0, &ax, &ay) || !where(q.x1 - 1, q.y1 - 1, &bx, &by)) {
                    f.ok = false;
                    break;
                }
                q.dx = ax - q.x0;
                q.dy = ay - q.y0;
                if (bx - (q.x1 - 1) != q.dx || by - (q.y1 - 1) != q.dy) f.ok = false;
                else f.pieces.push_back(q);
            }
        if (s.z_pieces.size() > 4096) s.z_pieces.clear();
        known = s.z_pieces.emplace(key, std::move(f)).first;
    }
    if (!known->second.ok) return false;
    const std::vector<Bridge::ZPiece>& pieces = known->second.pieces;
    ps2gpu::GsDrawState zs;
    zs.fbp = target.fbp;
    zs.fbw = target.fbw;
    zs.psm = gs::PSMCT32;
    zs.width = target.width;
    zs.height = target.height;
    zs.scissor_x0 = 0;
    zs.scissor_y0 = 0;
    zs.scissor_x1 = int(target.width) - 1;
    zs.scissor_y1 = int(target.height) - 1;
    zs.gouraud = false;
    if (zpsm == gs::PSMZ24) zs.fbmsk = 0xFF000000u;
    const u32 z = v[0].z;
    for (const Bridge::ZPiece& q : pieces) {
        ps2gpu::GsVertex corner{};
        corner.z = 0;
        corner.r = u8(z);
        corner.g = u8(z >> 8);
        corner.b = u8(z >> 16);
        corner.a = u8(z >> 24);
        corner.q = 1;
        const float ax = float(q.x0 + q.dx), ay = float(q.y0 + q.dy);
        const float bx = float(q.x1 + q.dx), by = float(q.y1 + q.dy);
        ps2gpu::GsVertex quad[6] = {corner, corner, corner, corner, corner, corner};
        quad[0].x = ax, quad[0].y = ay;
        quad[1].x = bx, quad[1].y = ay;
        quad[2].x = ax, quad[2].y = by;
        quad[3].x = bx, quad[3].y = ay;
        quad[4].x = bx, quad[4].y = by;
        quad[5].x = ax, quad[5].y = by;
        DrawOn(s, zs, quad, 6);
        Drew(s, target, u32(q.x0 + q.dx), u32(q.x1 + q.dx), u32(q.y1 + q.dy), u32(q.y0 + q.dy), DrawsTop(zs));
    }
    return true;
}

/* GsShuffle: a sprite into a 16-bit view of a 32-bit target, its texels a
   16-bit view of the depth buffer, copied 1:1, done on the target's image
   (ChannelShuffle) - not a 16-bit image of its own, its write-back and the
   target's reload. Burnout 3's fog puts its depth into the picture's alpha
   so, 40 sprites a frame: the 16-bit image, its write-back, the picture's,
   the depth buffer's and two reloads, all at the internal resolution, were
   most of the fog's cost. Only what it does exactly as the GS would: the
   texel unchanged (DECAL, TCC; no blend, or one that gives Cs; no fog), no
   test that could fail and no Z written, nearest texels at their centres,
   inside the texture; the view and the texture at the start of the target
   and the depth buffer or whole pages into them (Containing; Burnout 3's
   player 2); each pixel and texel inside their images, a Z24 texel's top
   byte (not in the image) never read - checked once for each sprite's place.
   False: drawn as it is. */
bool Shuffle(Bridge& s, const gs::Gs::DrawCall& call, const gs::Context& c, u32 frame_psm) {
    if (call.count < 2 || !s.renderer->CanShuffle()) return false;
    const u32 tex_psm = Bits(c.tex0, 20, 6);
    if (tex_psm != gs::PSMZ16 && tex_psm != gs::PSMZ16S) return false;
    if (!Bits(c.tex0, 34, 1) || Bits(c.tex0, 35, 2) != 1) return false;          // TCC, DECAL
    if ((call.prim >> 5) & 1 || !((call.prim >> 8) & 1)) return false;          // no fog; UV
    if (((call.prim >> 6) & 1) && !(Bits(c.alpha, 0, 2) == Bits(c.alpha, 2, 2) && Bits(c.alpha, 6, 2) == 0))
        return false;                                                           // blending to Cs alone
    const u64 test = c.test;
    if (Bits(test, 14, 1)) return false;                                        // DATE
    if (Bits(test, 0, 1) && !(Bits(test, 1, 3) == 1 || (Bits(test, 1, 3) == 0 && Bits(test, 12, 2) == 1)))
        return false;                                                           // ATST ALWAYS, or NEVER with FB_ONLY
    if (Bits(test, 16, 1) && Bits(test, 17, 2) != 1) return false;              // ZTST ALWAYS
    // [Burnout] No Z written: ZMSK, or (Burnout Dominator) the alpha test that never passes.
    if (!Bits(c.zbuf, 32, 1) && !(Bits(test, 0, 1) && Bits(test, 1, 3) == 0)) return false;
    if (Bits(c.tex1, 5, 4)) return false;                                       // MMAG, MMIN nearest
    const gs::Vertex& a = *call.vertices[0];
    const gs::Vertex& b = *call.vertices[1];
    const gs::Vertex& lo = a.x <= b.x ? a : b;
    const gs::Vertex& hi = a.x <= b.x ? b : a;
    const gs::Vertex& top = a.y <= b.y ? a : b;
    const gs::Vertex& bottom = a.y <= b.y ? b : a;
    if (lo.x != std::floor(lo.x) || hi.x != std::floor(hi.x) || top.y != std::floor(top.y) ||
        bottom.y != std::floor(bottom.y) || lo.x < 0 || top.y < 0)
        return false;
    const int x0 = int(lo.x), x1 = int(hi.x), y0 = int(top.y), y1 = int(bottom.y);
    if ((lo.u & 15) != 8 || (top.v & 15) != 8 || int(hi.u) - int(lo.u) != (x1 - x0) * 16 ||
        int(bottom.v) - int(top.v) != (y1 - y0) * 16)
        return false;
    const int du = int(lo.u >> 4) - x0, dv = int(top.v >> 4) - y0;
    // The pixels drawn: the sprite inside the scissor.
    const int qx0 = std::max(x0, int(Bits(c.scissor, 0, 11))), qx1 = std::min(x1, int(Bits(c.scissor, 16, 11)) + 1);
    const int qy0 = std::max(y0, int(Bits(c.scissor, 32, 11))), qy1 = std::min(y1, int(Bits(c.scissor, 48, 11)) + 1);
    if (qx1 <= qx0 || qy1 <= qy0) return true;                                  // nothing drawn
    const int tw = 1 << std::min(Bits(c.tex0, 26, 4), 10u), th = 1 << std::min(Bits(c.tex0, 30, 4), 10u);
    if (qx0 + du < 0 || qy0 + dv < 0 || qx1 + du > tw || qy1 + dv > th) return false;
    const u32 fbp = Bits(c.frame, 0, 9), fbw = std::max(1u, Bits(c.frame, 16, 6));
    const u32 tbp = Bits(c.tex0, 0, 14), tbw = std::max(1u, Bits(c.tex0, 14, 6));
    if (tbp % 32) return false;
    Owned* target = s.owned.Find(Images::Key(fbp, fbw, gs::PSMCT32, false));
    u32 down = 0;
    if (!target) target = Containing(s, fbp, fbw, gs::PSMCT32, &down);
    if (!target || !target->width) return false;
    // The depth buffer the texture starts in: at its ZBP, or whole pages in.
    Owned* depth = nullptr;
    for (Owned& o : s.owned)
        if (o.depth && o.width && o.fbw == tbw && (o.psm == gs::PSMZ24 || o.psm == gs::PSMZ32) && o.fbp <= tbp / 32 &&
            (tbp / 32 - o.fbp) % tbw == 0 && (tbp / 32 - o.fbp) / tbw * 32 < o.height &&
            (!depth || o.fbp > depth->fbp))
            depth = &o;
    if (!depth) return false;
    Owned& t = *target;
    Owned& z = *depth;
    const u32 zpsm = z.psm;
    // Each pixel's word in the target's image, each texel's in the depth
    // buffer's, a Z24 texel's top half never read: once for each place.
    const auto key = std::make_tuple(fbp | t.fbp << 16, fbw, frame_psm, tbp | z.fbp << 16, tbw, tex_psm, qx0, qy0,
                                     qx1, qy1, du, dv, t.width | t.height << 16, z.width | z.height << 16 | zpsm << 28);
    auto known = s.shuffles.find(key);
    if (known == s.shuffles.end()) {
        const std::vector<u32>& tw32 = s.shuffle_target.For(t.fbp * 32, fbw, gs::PSMCT32, t.width, t.height);
        const std::vector<u32>& zw32 = s.shuffle_depth.For(z.fbp * 32, tbw, zpsm, z.width, z.height);
        bool ok = true, in_place = true;
        for (int y = qy0; y < qy1 && ok; ++y)
            for (int x = qx0; x < qx1 && ok; ++x) {
                u32 nibble = 0;
                const u32 dst = gs::Memory::Address(fbp * 32, fbw, u32(x), u32(y), frame_psm, &nibble);
                const u32 src = gs::Memory::Address(tbp, tbw, u32(x + du), u32(y + dv), tex_psm, &nibble);
                const u32 to = tw32[(dst >> 2) & ((1u << 20) - 1)], from = zw32[(src >> 2) & ((1u << 20) - 1)];
                ok = to && from && !(zpsm == gs::PSMZ24 && (src & 2));
                in_place &= to == from && (dst & 2) && !(src & 2);
            }
        if (s.shuffles.size() > 4096) s.shuffles.clear();
        known = s.shuffles.emplace(key, Bridge::Shuffled{ok, in_place}).first;
    }
    if (!known->second.ok) return false;
    const u32 fbmsk = u32(c.frame >> 32);
    u32 write16 = 0;
    for (u32 k = 0; k < 5; ++k) {
        if (!((fbmsk >> (3 + k)) & 1)) write16 |= 1u << k;
        if (!((fbmsk >> (11 + k)) & 1)) write16 |= 1u << (5 + k);
        if (!((fbmsk >> (19 + k)) & 1)) write16 |= 1u << (10 + k);
    }
    if (!(fbmsk >> 31)) write16 |= 0x8000;
    if (!write16) return true;
    Use(s, t.fbp, fbw, gs::PSMCT32, false, t.width, t.height, 1);       // (growing neither)
    Use(s, z.fbp, tbw, zpsm, true, z.width, z.height, 1);
    ps2gpu::GsShuffle sh;
    sh.fbp = t.fbp;
    sh.fbw = fbw;
    sh.view_fbp = fbp;
    sh.view_psm = frame_psm;
    sh.x0 = qx0;
    sh.y0 = qy0;
    sh.x1 = qx1;
    sh.y1 = qy1;
    sh.du = du;
    sh.dv = dv;
    sh.tbp = tbp;
    sh.tbw = tbw;
    sh.tex_psm = tex_psm;
    sh.zbp = z.fbp;
    sh.zwidth = z.width;
    sh.zheight = z.height;
    sh.write16 = write16;
    sh.ta0 = Bits(call.texa, 0, 8);
    sh.ta1 = Bits(call.texa, 32, 8);
    sh.aem = Bits(call.texa, 15, 1) != 0;
    sh.fba = Bits(c.fba, 0, 1) != 0;
    sh.in_place = known->second.in_place;
    s.renderer->ChannelShuffle(sh);
    // The 32-bit pages the 16-bit ones are (a page each way: 64 by 64 16-bit
    // pixels, 64 by 32 32-bit ones).
    Drew(s, t, u32(qx0) / 64 * 64, (u32(qx1) + 63) / 64 * 64, down + (u32(qy1) + 63) / 64 * 32,
         down + u32(qy0) / 64 * 32);
    return true;
}

/* Whether the target the fast state samples is behind memory, in what the state reads of it (Sample). */
bool SourceStale(const Bridge::Fast& fast) {
    return fast.source && fast.source->stale && (fast.state.tex_format != 4 || fast.source->stale_top.any());
}

/* A triangle with no register changed since the primitive before, nor anything else
   that one depended on (Bridge::Fast): most of a frame's, drawn as DrawWhole's own fast
   path would, four numbers at a time. False: not such a one, nothing done. */
bool DrawSame(Bridge& s, const gs::Gs::DrawCall& call) {
    Bridge::Fast& fast = s.fast;
    if (!fast.valid || !fast.triangle || fast.generation != call.generation || fast.mutations != s.mutations ||
        fast.context != call.context || SourceStale(fast))
        return false;
    __m128i first[3], second[3];                // x, y, z, colour; s, t, q, fog
    for (int i = 0; i < 3; ++i) {
        first[i] = _mm_load_si128(reinterpret_cast<const __m128i*>(&call.vertices[i]->x));
        second[i] = _mm_load_si128(reinterpret_cast<const __m128i*>(&call.vertices[i]->s));
    }
    // Its least x and y, and its greatest negated.
    const __m128 ab = _mm_castsi128_ps(_mm_unpacklo_epi64(first[0], first[1]));
    const __m128 cc = _mm_castsi128_ps(_mm_unpacklo_epi64(first[2], first[2]));
    __m128 least = _mm_min_ps(ab, cc), greatest = _mm_max_ps(ab, cc);
    least = _mm_min_ps(least, _mm_movehl_ps(least, least));
    greatest = _mm_max_ps(greatest, _mm_movehl_ps(greatest, greatest));
    const __m128 reach = _mm_xor_ps(_mm_movelh_ps(least, greatest), _mm_set_ps(-0.0f, -0.0f, 0.0f, 0.0f));
    if (_mm_movemask_ps(_mm_cmpgt_ps(reach, _mm_load_ps(fast.outside)))) return true;   // wholly outside the scissor
    // Inside the scissor, rounded down: the negated ends come out rounded up.
    const __m128 held = _mm_max_ps(reach, _mm_load_ps(fast.inside));
    const __m128i cut = _mm_cvttps_epi32(held);
    alignas(16) std::int32_t area[4];           // x0, y0, -x1, -y1
    _mm_store_si128(reinterpret_cast<__m128i*>(area),
                    _mm_add_epi32(cut, _mm_castps_si128(_mm_cmplt_ps(held, _mm_cvtepi32_ps(cut)))));
    const u32 x0 = u32(area[0]), y0 = u32(area[1]), x1 = u32(-area[2]), y1 = u32(-area[3]);
    if (std::max(1u, y1) > fast.rows) return false;

    alignas(16) ps2gpu::GsVertex v[3];
    const __m128i most = _mm_load_si128(reinterpret_cast<const __m128i*>(fast.most)), sign = _mm_set1_epi32(int(0x80000000u));
    for (int i = 0; i < 3; ++i) {
        const __m128i over = _mm_cmpgt_epi32(_mm_xor_si128(first[i], sign), _mm_xor_si128(most, sign));
        _mm_store_si128(reinterpret_cast<__m128i*>(&v[i].x),
                        _mm_or_si128(_mm_and_si128(over, most), _mm_andnot_si128(over, first[i])));
        if (fast.uv) {
            const __m128i uv = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(&call.vertices[i]->u));
            const __m128 st = _mm_mul_ps(_mm_cvtepi32_ps(uv), _mm_load_ps(fast.per_texel));
            const __m128i q_fog = _mm_unpacklo_epi32(_mm_castps_si128(_mm_set_ss(1.0f)), _mm_srli_si128(second[i], 12));
            second[i] = _mm_unpacklo_epi64(_mm_castps_si128(st), q_fog);
        }
        _mm_store_si128(reinterpret_cast<__m128i*>(&v[i].s), second[i]);
    }
    // (as in DrawWhole)
    if (fast.last_draw == s.draws) {
        ++s.draws;
        s.renderer->DrawTrianglesAgain(fast.state, v, 3);
    } else {
        DrawOn(s, fast.state, v, 3);
    }
    fast.last_draw = s.draws;
    if (fast.draws_colour) Drew(s, *fast.target, x0, x1, y1, y0, DrawsTop(fast.state));
    if (fast.depth) Drew(s, *fast.depth, x0, x1, y1, y0, fast.depth->psm != gs::PSMZ24);
    return true;
}

// (Apart: what it keeps on the stack, DrawSame's callers need not.)
PS2HOST_NOINLINE void DrawWhole(Bridge& s, const gs::Gs::DrawCall& call);

/* A primitive of the GS model's (Gs::on_draw): the images it draws into and reads
   brought up to date, its state and triangles to the renderer. */
void OnDraw(Bridge& s, const gs::Gs::DrawCall& call) {
    if (!DrawSame(s, call)) DrawWhole(s, call);
}

void DrawWhole(Bridge& s, const gs::Gs::DrawCall& call) {
    const u32 type = u32(call.prim & 7);
    if (type == 7) return;
    const gs::Context& c = *call.context;
    // The frame and scissor as the registers have them; the draw's whole
    // state (a large struct) is made past the fast path below, which reuses
    // the one before.
    const u32 frame_psm = Bits(c.frame, 24, 6), frame_width = std::min(2048u, std::max(1u, Bits(c.frame, 16, 6)) * 64);
    // A FRAME no GS draws into (a format of textures', or none): not a game's but
    // a broken packet's - each one an image made and kept, its pages over the
    // textures there. Nothing drawn, nothing made.
    switch (frame_psm) {
        case gs::PSMCT32: case gs::PSMCT24: case gs::PSMCT16: case gs::PSMCT16S:
        case gs::PSMZ32: case gs::PSMZ24: case gs::PSMZ16: case gs::PSMZ16S:
            break;
        default:
            return;
    }
    // The rows a page holds twice over in a 16-bit format: a 16-bit view of a
    // 448-row picture is 896 rows (Burnout 3 writes its depth into the
    // picture's alpha through one - at 512 rows, the lower half went unwritten,
    // its haze and the sun's halo with it).
    const u32 frame_height = Is16(frame_psm) ? 1024 : 512;
    const int scissor_x0 = int(Bits(c.scissor, 0, 11)), scissor_x1 = int(Bits(c.scissor, 16, 11));
    const int scissor_y0 = int(Bits(c.scissor, 32, 11)), scissor_y1 = int(Bits(c.scissor, 48, 11));
    const bool fst = (call.prim >> 8) & 1;
    const u32 tw = 1u << std::min(Bits(c.tex0, 26, 4), 10u), th = 1u << std::min(Bits(c.tex0, 30, 4), 10u);
    // The primitive as triangles, and the pixels it can reach.
    ps2gpu::GsVertex v[kMostVertices];
    bool gouraud = (call.prim >> 3) & 1;
    const std::size_t n = Triangles(call, fst, tw, th, v, &gouraud);
    if (!n) return;
    // The vertices' extremes, then rounded once (floor, ceil and the clamp
    // keep order: the same bounds as rounding each vertex).
    float low_x = float(frame_width), high_x = 0, low_y = float(frame_height), high_y = 0;
    for (std::size_t i = 0; i < n; ++i) {
        low_x = std::min(low_x, v[i].x);
        high_x = std::max(high_x, v[i].x);
        low_y = std::min(low_y, v[i].y);
        high_y = std::max(high_y, v[i].y);
    }
    u32 x0 = u32(std::clamp(std::floor(low_x), 0.0f, float(frame_width)));
    // Exclusive: the GS draws the pixels whose centres lie before the far edge.
    u32 x1 = u32(std::clamp(std::ceil(high_x), 0.0f, float(frame_width)));
    u32 y0 = u32(std::clamp(std::floor(low_y), 0.0f, float(frame_height)));
    u32 y1 = u32(std::clamp(std::ceil(high_y), 0.0f, float(frame_height)));
    y0 = std::max(y0, u32(std::max(scissor_y0, 0)));
    x0 = std::max(x0, u32(std::max(scissor_x0, 0)));
    x1 = std::min(x1, u32(scissor_x1 + 1));
    y1 = std::min(y1, u32(scissor_y1 + 1));
    // Wholly outside the scissor (or the buffer): nothing to draw, and no
    // image to bring up to date for it. Burnout 3's garage sends thousands
    // a frame to FRAME 0, FBW 1, whose colour and Z alias the same page.
    float lo_x = v[0].x, lo_y = v[0].y, hi_x = v[0].x, hi_y = v[0].y;
    for (std::size_t i = 1; i < n; ++i) {
        lo_x = std::min(lo_x, v[i].x);
        lo_y = std::min(lo_y, v[i].y);
        hi_x = std::max(hi_x, v[i].x);
        hi_y = std::max(hi_y, v[i].y);
    }
    const float left = float(std::max(scissor_x0, 0)), top = float(std::max(scissor_y0, 0));
    const float right = float(std::min(scissor_x1, int(frame_width) - 1));
    const float bottom = float(std::min(scissor_y1, int(frame_height) - 1));
    if (std::floor(hi_x) < left || std::ceil(lo_x) > right || std::floor(hi_y) < top || std::ceil(lo_y) > bottom)
        return;
    if (Bits(c.test, 16, 1) && Bits(c.test, 17, 2) == 0) return;    // ZTST NEVER: every pixel fails
    if (type == 6 && Is16(frame_psm) && ((call.prim >> 4) & 1) && Shuffle(s, call, c, frame_psm))
        return;
    const u32 rows = std::max(1u, y1);
    // The state of the primitive before again, if it is the same.
    Bridge::Fast& fast = s.fast;
    // No register written since the fast state's (a strip's primitives, most
    // of a frame's): its registers are these, without gathering and
    // comparing them each primitive.
    const bool same_registers = fast.valid && fast.generation == call.generation;
    u64 regs[13];
    auto gather = [&] {
        const u64 now[13] = {call.prim, c.frame, c.scissor, c.tex0, c.tex1, c.clamp, c.alpha, c.test, c.zbuf,
                             call.texa, call.fogcol | (u64(call.pabe) << 63), c.miptbp1 ^ (c.miptbp2 * 31), call.dimx};
        std::memcpy(regs, now, sizeof regs);
    };
    if (!same_registers) gather();
    if (fast.valid && fast.mutations == s.mutations && fast.context == call.context &&
        rows <= fast.rows && (same_registers || std::memcmp(regs, fast.regs, sizeof regs) == 0) &&
        !SourceStale(fast)) {
        fast.generation = call.generation;
        ps2gpu::GsDrawState& st = fast.state;      // (the renderer copies what it keeps)
        st.gouraud = gouraud;
        for (std::size_t i = 0; i < n; ++i) v[i].z = std::min(v[i].z, fast.zmax);
        if (fast.y_offset) {
            for (std::size_t i = 0; i < n; ++i) v[i].y += float(fast.y_offset);
            y0 += fast.y_offset;
            y1 += fast.y_offset;
        }
        if (fast.t_offset)
            for (std::size_t i = 0; i < n; ++i) v[i].t += float(fast.t_offset) * v[i].q / float(fast.th);
        // The renderer's last draw this state's (but for gouraud) when
        // nothing has drawn since the one before this.
        if (fast.last_draw == s.draws) {
            ++s.draws;
            s.renderer->DrawTrianglesAgain(st, v, n);
        } else {
            DrawOn(s, st, v, n);
        }
        fast.last_draw = s.draws;
        if (fast.draws_colour) Drew(s, *fast.target, x0, x1, y1, y0, DrawsTop(fast.state));
        if (fast.depth) Drew(s, *fast.depth, x0, x1, y1, y0, fast.depth->psm != gs::PSMZ24);
        return;
    }
    if (same_registers) gather();
    fast.valid = false;
    if (c.frame & kDepthDone)
        if (Owned* z = s.owned.Find(Images::Key(Bits(c.zbuf, 0, 9), std::max(1u, Bits(c.frame, 16, 6)), 0x30 | Bits(c.zbuf, 24, 4), true)); z && !z->done) DepthDone(s, *z);
    ps2gpu::GsDrawState state;
    state.fbp = Bits(c.frame, 0, 9);
    state.fbw = std::max(1u, Bits(c.frame, 16, 6));
    state.psm = frame_psm;
    state.fbmsk = u32(c.frame >> 32);
    state.width = frame_width;
    state.height = frame_height;
    state.scissor_x0 = scissor_x0;
    state.scissor_x1 = scissor_x1;
    state.scissor_y0 = scissor_y0;
    state.scissor_y1 = scissor_y1;
    state.gouraud = gouraud;
    state.textured = (call.prim >> 4) & 1;
    state.sprite = type == 6 && s.renderer->Scale() > 1;     // (at 1x it would only split batches)
    state.sprite_prim = type == 6;
    Owned* target = nullptr;
    Owned* tex_source = nullptr;
    u32 y_offset = 0, t_offset = 0, x_offset = 0;
    u32 draw_rows = rows;
    u32 z_shift = 0;                    // the depth buffer's pages, moved with the target
    if (!s.owned.Find(Images::Key(state.fbp, state.fbw, state.psm, false))) {
        Owned* base = Containing(s, state.fbp, state.fbw, state.psm, &y_offset, &x_offset);
        // Pages across: the draw inside the base's width.
        if (base && x_offset && x1 + x_offset > base->fbw * 64) base = nullptr;
        // Its depth buffer as far into the base's (Burnout 3's player 2 has
        // its Z 224 rows into the picture's depth buffer too): there, or the
        // buffer stays apart - or, pages across (no depth buffer moves so),
        // a Z that only goes into the target's own memory (ZTST ALWAYS:
        // ZIntoColour) or none.
        if (base && Bits(c.test, 16, 1)) {
            const u32 pages = state.fbp - base->fbp, zbp = Bits(c.zbuf, 0, 9);
            const u32 zpsm_early = 0x30 | Bits(c.zbuf, 24, 4);
            const auto colour = Blocks(state.fbp, state.fbw, state.psm, rows);
            const auto z = Blocks(zbp, state.fbw, zpsm_early, rows);
            const bool z_inside = Bits(c.test, 17, 2) == 1 &&
                                  (Bits(c.zbuf, 32, 1) || (colour.first < z.second && z.first < colour.second) ||
                                   (base->begin < z.second && z.first < base->full_end));
            if (!x_offset && zbp >= pages && s.owned.Find(Images::Key(zbp - pages, state.fbw, zpsm_early, true)))
                z_shift = pages;
            else if (!(x_offset && z_inside)) base = nullptr, y_offset = 0, x_offset = 0;
        }
        if (base && x_offset) {
            state.scissor_x0 += int(x_offset);
            state.scissor_x1 += int(x_offset);
            for (std::size_t i = 0; i < n; ++i) v[i].x += float(x_offset);
            x0 += x_offset;
            x1 += x_offset;
        }
        if (base) {
            state.fbp = base->fbp;
            state.scissor_y0 += int(y_offset);
            state.scissor_y1 += int(y_offset);
            for (std::size_t i = 0; i < n; ++i) v[i].y += float(y_offset);
            y0 += y_offset;
            y1 += y_offset;
            draw_rows = std::max(1u, y1);
        }
    }
    target = &Use(s, state.fbp, state.fbw, state.psm, false, state.width, state.height, draw_rows);
    if (state.textured) {
        const u32 tex_psm = Bits(c.tex0, 20, 6), tbp_blocks = Bits(c.tex0, 0, 14);
        // A target read as PSMT8H (Burnout 3's glow and blur passes, ~900 a
        // picture in a race) indexes the GPU's CLUT by its alpha byte in the
        // shader (4): it was swizzled into GPU memory and decoded again each
        // time.
        const u32 tex_format = tex_psm == gs::PSMCT32 ? 0 : tex_psm == gs::PSMCT24 ? 1
                             : (tex_psm == gs::PSMCT16 || tex_psm == gs::PSMCT16S) ? 2
                             : tex_psm == gs::PSMT8H ? 4 : 3;
        state.tw = tw;
        state.th = th;
        // A texture that is a target the GPU has drawn is sampled from it
        // (render to texture).
        if (tex_format != 3 && tbp_blocks % 32 == 0) {
            const u32 candidates[2] = {tex_format == 2 ? tex_psm : gs::PSMCT32,
                                       tex_format == 2 ? tex_psm : tex_format == 4 ? gs::PSMCT32 : gs::PSMCT24};
            const u32 tex_fbw = Bits(c.tex0, 14, 6);
            for (u32 psm : candidates) {
                u32 tex_fbp = tbp_blocks / 32;
                // Inside another target (Containing): that one, its rows lower.
                Owned* found = s.owned.Find(Images::Key(tex_fbp, tex_fbw, psm, false));
                if (!found) {
                    u32 offset = 0;
                    if (Owned* base = Containing(s, tex_fbp, tex_fbw, psm, &offset)) {
                        tex_fbp = base->fbp;
                        t_offset = offset;
                        for (std::size_t i = 0; i < n; ++i) v[i].t += float(offset) * v[i].q / float(th);
                        found = base;
                    }
                }
                if (!found) {
                    if (t_offset)
                        for (std::size_t i = 0; i < n; ++i) v[i].t -= float(t_offset) * v[i].q / float(th);
                    t_offset = 0;
                    continue;
                }
                Owned& source = *found;
                Pages sampled;
                if (SampledPages(source, c.clamp, tw, th, v, n, &sampled))
                    Sample(s, source, sampled, tex_format == 4);
                else
                    Use(s, tex_fbp, tex_fbw, psm, false, source.width, source.height, 1);       // sampling grows nothing
                tex_source = &source;
                if (tex_format == 4 && ClutRowsCpuOnly(s)) {
                    // The CLUT rows only the CPU has, over to the GPU's first.
                    s.renderer->ClutRows(s.model.Clut().data(), s.clut_cpu & ~s.clut_gpu);
                    s.clut_gpu |= s.clut_cpu;
                }
                state.texture_target = true;
                state.tex_fbp = tex_fbp;
                state.tex_fbw = tex_fbw;
                state.tex_target_psm = psm;
                break;
            }
            state.tex_format = tex_format;
            state.ta0 = Bits(call.texa, 0, 8);
            state.ta1 = Bits(call.texa, 32, 8);
            state.aem = Bits(call.texa, 15, 1) != 0;
        }
        if (!state.texture_target) state.texture = CachedTexture(s, c, call.texa, tw, th);
        state.tfx = ps2gpu::TextureFunction(Bits(c.tex0, 35, 2));
        state.tcc = Bits(c.tex0, 34, 1) != 0;
        const int k = int(std::int32_t(Bits(c.tex1, 32, 12) << 20) >> 20);
        const u32 mmin = Bits(c.tex1, 6, 3);
        state.bilinear = k <= 0 ? Bits(c.tex1, 5, 1) != 0 : (mmin == 1 || mmin == 4 || mmin == 5);
        // Mipmapped, per pixel (gs.frag's Sample): the levels decoded with it
        // (CachedTexture). A texture of K alone that never minifies, as before.
        state.mip = !state.texture_target ? gs::MipMode(c) : 0;
        state.wms = Bits(c.clamp, 0, 2);
        state.wmt = Bits(c.clamp, 2, 2);
        state.minu = Bits(c.clamp, 4, 10);
        state.maxu = Bits(c.clamp, 14, 10);
        state.minv = Bits(c.clamp, 24, 10);
        state.maxv = Bits(c.clamp, 34, 10);
        if (t_offset && state.wmt == 2) {       // REGION_CLAMP's rows, as far down
            state.minv += t_offset;
            state.maxv += t_offset;
        }
    }
    state.alpha_test = Bits(c.test, 0, 1) != 0;
    state.atst = Bits(c.test, 1, 3);
    state.aref = Bits(c.test, 4, 8);
    state.afail = Bits(c.test, 12, 2);
    state.date = Bits(c.test, 14, 1) != 0 && state.psm != gs::PSMCT24;
    state.datm = Bits(c.test, 15, 1);
    const bool smooth_line = SmoothLine(call.prim);
    state.blend = ((call.prim >> 6) & 1) || smooth_line;
    state.a = ps2gpu::BlendColour(std::min(2u, Bits(c.alpha, 0, 2)));
    state.b = ps2gpu::BlendColour(std::min(2u, Bits(c.alpha, 2, 2)));
    state.c = ps2gpu::BlendAlpha(std::min(2u, Bits(c.alpha, 4, 2)));
    state.d = ps2gpu::BlendColour(std::min(2u, Bits(c.alpha, 6, 2)));
    state.fix = Bits(c.alpha, 32, 8);
    state.pabe = call.pabe;
    if (Is16(state.psm) && call.dimx) {
        if (ps2x::hostSettings().dithering) state.dimx = call.dimx;
        else state.whole = true;
    }
    // [Burnout] GsDrawState::reduces: a small sprite, whole pixels, that shrinks part of its target by half or so.
    // (Small: the glow's own halvings, over the whole picture, stay as fine as the target.)
    if (state.sprite && tex_source && tex_source == target) {
        float lo[4] = {1e9f, 1e9f, 1e9f, 1e9f}, hi[4] = {-1e9f, -1e9f, -1e9f, -1e9f};      // x, y, u, v
        for (std::size_t i = 0; i < n; ++i) {
            const float at[4] = {v[i].x, v[i].y, v[i].s / v[i].q * float(state.tw), v[i].t / v[i].q * float(state.th)};
            for (int k = 0; k < 4; ++k) lo[k] = std::min(lo[k], at[k]), hi[k] = std::max(hi[k], at[k]);
        }
        state.reduces = true;
        for (int k = 0; k < 2; ++k)
            state.reduces = state.reduces && lo[k] == std::floor(lo[k]) && hi[k] == std::floor(hi[k]) &&
                            hi[k] - lo[k] <= 16.0f && hi[k + 2] - lo[k + 2] >= 1.5f * (hi[k] - lo[k]);
    }
    // [Burnout] A sprite of one colour blended by an alpha over 0x80 (the race's last colour filter: 141 / 128): FIX's
    // then, which the shader blends - the blender clamps a factor at 1.
    const bool one_alpha = type == 6 && state.blend && !state.textured && !state.pabe && state.c == ps2gpu::BlendAlpha::Source;
    if (one_alpha && v[0].a > 0x80) {
        state.c = ps2gpu::BlendAlpha::Fix;
        state.fix = v[0].a;
    }
    state.fog = (call.prim >> 5) & 1;
    state.fogcol = u32(call.fogcol & 0xFFFFFF);
    // Depth: ZTE with ZBUF.
    const u32 zpsm = 0x30 | Bits(c.zbuf, 24, 4);
    const u32 zmax = zpsm == gs::PSMZ32 ? 0xFFFFFFFFu : zpsm == gs::PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
    state.depth = Bits(c.test, 16, 1) != 0;
    state.ztst = Bits(c.test, 17, 2);
    state.zbp = Bits(c.zbuf, 0, 9) - z_shift;
    state.depth_write = Bits(c.zbuf, 32, 1) == 0;
    // An alpha test failing every pixel (ATST NEVER) writes Z only for AFAIL
    // ZB_ONLY: otherwise none, whatever ZMSK says. Burnout 3's glow passes
    // (ATST NEVER, FB_ONLY, ZTST ALWAYS, ZMSK 0) were taken as writing their
    // depth buffer - over the glow images' own memory: each pass made those
    // stale, and reloaded the depth buffer (at 4x, a third of the GPU's time
    // went to moving pictures to and from its memory).
    if (state.alpha_test && state.atst == 0 && state.afail != 2) state.depth_write = false;
    if (smooth_line) state.depth_write = false;     // [Burnout] (pixels covered in part leave no Z)
    // ZTST ALWAYS with ZMSK: the depth buffer plays no part. Burnout 3's race
    // blurs into scratch targets at its depth buffer's address with ZBUF left
    // there; treating that as a depth buffer would bring it up to date - a
    // write-back and a reload - for every one of their draws.
    if (state.depth && state.ztst == 1 && !state.depth_write) state.depth = false;
    // ZTST ALWAYS into a depth buffer over the colour target's own memory:
    // the GS writes each pixel's colour and its Z into the same memory, the Z
    // in its own layout - other words of it. As a depth buffer that is no
    // use; as memory it is: the race's glow passes lay their threshold grey
    // down this way, as colour and again as Z (the Z = the grey). So the Z
    // is drawn as colour into a view of that memory in the Z format, which
    // GPU memory reconciles with the colour like any two views.
    bool z_as_colour = false;
    if (state.depth && state.ztst == 1) {
        const auto colour = Blocks(state.fbp, state.fbw, state.psm, rows);
        const auto z = Blocks(state.zbp, state.fbw, zpsm, rows);
        if (colour.first < z.second && z.first < colour.second) {
            state.depth = false;
            // An alpha test that fails every pixel writes Z only for AFAIL
            // ZB_ONLY (the race's glow passes: ATST NEVER, FB_ONLY - no Z).
            const bool none_pass = state.alpha_test && state.atst == 0;
            z_as_colour = state.depth_write && (!none_pass || state.afail == 2);
        }
    }
    Owned* depth = nullptr;
    if (state.depth)
        depth = &Use(s, state.zbp, state.fbw, zpsm, true, state.width, 512, rows);      // (the renderer's kDepthRows)

    for (std::size_t i = 0; i < n; ++i) v[i].z = std::min(v[i].z, zmax);
    DrawOn(s, state, v, n);
    // FBMSK over every bit the format stores: the colour is not written.
    const u32 stored = state.psm == gs::PSMCT24 ? 0xFFFFFFu : Is16(state.psm) ? 0x80F8F8F8u : 0xFFFFFFFFu;
    const bool draws_colour = (state.fbmsk & stored) != stored;
    if (draws_colour) Drew(s, *target, x0, x1, y1, y0, DrawsTop(state));
    if (depth && state.depth_write) Drew(s, *depth, x0, x1, y1, y0, zpsm != gs::PSMZ24);
    // The next primitive may take the fast path - unless this one's
    // texture is a target, lies over what it draws (each primitive
    // makes it stale), or its Z goes in as colour.
    bool may = !z_as_colour && !x_offset;
    // A target that samples itself (feedback) sees each primitive's
    // drawing in the next: those go the whole way.
    if (state.texture_target && tex_source == target) may = false;
    // (Its alpha is in its state: another's is not.)
    if (one_alpha) may = false;
    u32 texture_begin = 0, texture_end = 0;         // its blocks, not a target's
    if (may && state.textured && !state.texture_target) {
        const u32 tbp = Bits(c.tex0, 0, 14), tbw = Bits(c.tex0, 14, 6), tpsm = Bits(c.tex0, 20, 6);
        const u32 tend = std::min(16384u, tbp + std::max(1u, tbw * 64 * th * PixelBits(tpsm) / 8 / 256 + 32));
        // Over the rows a fast primitive can draw (it reaches no further
        // than this one's rows), not all the target could hold: the
        // race keeps textures past its depth buffer's 448 rows.
        const u32 colour_end = Blocks(state.fbp, state.fbw, state.psm, draw_rows).second;
        if (target->begin < tend && tbp < colour_end) may = false;
        if (depth && depth->begin < tend && tbp < Blocks(depth->fbp, depth->fbw, depth->psm, rows).second)
            may = false;
        texture_begin = tbp;
        texture_end = tend;
    }
    if (may) {
        fast.valid = true;
        fast.generation = call.generation;
        fast.mutations = s.mutations;
        fast.context = call.context;
        std::memcpy(fast.regs, regs, sizeof regs);
        // [Burnout] It may reach further down than this one, as far as all of the
        // above comes out the same: to the end of the page row this one ends in
        // (a buffer counts in whole ones), or of the rows its images have used,
        // the texture clear of those too. A strip going down the screen went
        // the whole way at each of its triangles.
        fast.rows = (rows + 31) / 32 * 32;
        const auto used = [](const Owned& o) { return (o.end - o.begin) / (std::max(1u, o.fbw) * 32) * (Is16(o.psm) ? 64 : 32); };
        const u32 all = std::min(used(*target), depth ? used(*depth) : ~0u);
        if (all > fast.rows && !y_offset && !z_shift && !(depth && state.ztst == 1) &&
            !(texture_end && ((target->begin < texture_end && texture_begin < Blocks(state.fbp, state.fbw, state.psm, all).second) ||
                              (depth && depth->begin < texture_end &&
                               texture_begin < Blocks(depth->fbp, depth->fbw, depth->psm, all).second))))
            fast.rows = all;
        fast.zmax = zmax;
        fast.state = state;
        fast.last_draw = s.draws;       // (the draw just made, above)
        fast.target = target;
        fast.depth = depth && state.depth_write ? depth : nullptr;
        fast.source = state.texture_target ? tex_source : nullptr;
        fast.draws_colour = draws_colour;
        fast.y_offset = y_offset;
        fast.t_offset = t_offset;
        fast.th = th;
        fast.triangle = type >= 3 && type <= 5 && !y_offset && !t_offset;
        const float ends[4] = {left, top, right, bottom};
        for (int i = 0; i < 2; ++i) {
            fast.outside[i] = ends[i + 2];
            fast.outside[i + 2] = -ends[i];
            fast.inside[i] = ends[i];
            fast.inside[i + 2] = -(ends[i + 2] + 1.0f);
        }
        const u32 most[4] = {~0u, ~0u, zmax, ~0u};
        std::memcpy(fast.most, most, sizeof most);
        fast.uv = fst;
        fast.per_texel[0] = 1.0f / float(16 * tw);
        fast.per_texel[1] = 1.0f / float(16 * th);
    }
    if (z_as_colour && z_shift == 0 &&
        ZIntoColour(s, *target, state, zpsm, v, n, int(x_offset), int(y_offset))) {
        // (drawn into the target where the Z's memory is)
    } else if (z_as_colour) {
        // The Z, as the bytes the Z format stores, into the Z-format view.
        ps2gpu::GsDrawState zs;
        zs.fbp = state.zbp;
        zs.fbw = state.fbw;
        zs.psm = zpsm;
        zs.width = state.width;
        zs.height = state.height;
        zs.scissor_x0 = state.scissor_x0 - int(x_offset);
        zs.scissor_y0 = state.scissor_y0;
        zs.scissor_x1 = state.scissor_x1 - int(x_offset);
        zs.scissor_y1 = state.scissor_y1;
        zs.gouraud = state.gouraud;
        if (zpsm == gs::PSMZ24) zs.fbmsk = 0xFF000000u;
        ps2gpu::GsVertex zv[kMostVertices];
        for (std::size_t i = 0; i < n; ++i) {
            zv[i] = v[i];
            zv[i].x -= float(x_offset);         // (the Z's own view: not moved with the target)
            const u32 z = v[i].z;
            const u32 c = Is16(zpsm) ? From16(z & 0xFFFF) : z;
            zv[i].r = u8(c);
            zv[i].g = u8(c >> 8);
            zv[i].b = u8(c >> 16);
            zv[i].a = u8(c >> 24);
        }
        Owned& view = Use(s, zs.fbp, zs.fbw, zs.psm, false, zs.width, zs.height, rows);
        DrawOn(s, zs, zv, n);
        Drew(s, view, x0 - x_offset, x1 - x_offset, y1, y0, DrawsTop(zs));
    }
}

/* Every image dropped by the renderer: they come back from local memory. */
void ImagesDropped(Bridge& b) {
    for (Owned& o : b.owned) {
        o.stale = true;
        o.stale_beyond = false;
        o.why = 0;
        o.by16 = false;
        o.stale_row0 = 0;
        o.stale_row1 = ~0u;
        o.stale_pages.set();
        o.stale_top.set();
        o.done = false;
        o.gpu_newer = false;
        o.dirty_begin = ~0u;
        o.dirty_end = 0;
        o.dirty_pages.reset();
        o.checked = 0;
    }
    ++b.newer_epoch;
    ++b.mutations;
}

/* The device lost (a driver restarted): it and the renderer made again, what the GPU
   alone held gone - the pictures come back as the game draws them again. Tried three
   times, a while between (a driver restarting takes one); one lost five times within a
   minute is not made again: std::runtime_error. */
void RecoverLostGpu(Bridge& b) {
    const u32 scale = b.renderer->Scale();
    std::fprintf(stderr, "[gs] the GPU's device was lost: the renderer is made again\n");
    ps2gpu::StopShowing();              // [Burnout] (the window's OpenGL shows the frames from there on)
    b.renderer.reset();                 // (its thread joined: nothing of it left on the device)
    const auto now = std::chrono::steady_clock::now();
    b.losses.push_back(now);
    while (now - b.losses.front() > std::chrono::seconds(60)) b.losses.pop_front();
    std::string error = "lost five times within a minute";
    for (int attempt = 0; attempt < 3 && !b.renderer && b.losses.size() < 5; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(500 << attempt));
        b.gpu.reset();
        ps2gpu::DeviceMadeAgain();
        b.gpu = ps2gpu::CreateGpu(&error);
        if (b.gpu) b.renderer = ps2gpu::CreateGsRenderer(*b.gpu, &error, b.pack != nullptr);
    }
    if (!b.renderer) throw std::runtime_error("the GPU's device was lost and could not be made again: " + error);
    b.renderer = ps2gpu::MakeThreadedGsRenderer(std::move(b.renderer));
    b.renderer->SetScale(scale);
    ImagesDropped(b);
    std::fill(b.blocks.begin(), b.blocks.end(), Bridge::kCpuNewer);
    std::fill(b.drawn.begin(), b.drawn.end(), u8(0));
    b.patch.blocks.clear();
    b.clut_cpu = 0xFFFF;
    b.clut_gpu = 0;
    b.textures.clear();
    b.texture_lru.clear();
    for (auto& page : b.texture_pages) page.clear();
    b.texture_bytes = 0;
    b.texture_budget = 0;
    for (auto& [entry, image] : b.pack_images) entry->requested = false;
    b.pack_images.clear();
    b.pack_sent.clear();
    b.pack_bytes = 0;
}

}  // namespace bridge
using namespace bridge;

struct GpuGs::State : Bridge {};

GpuGs::GpuGs(ps2x::TexturePack* pack) : state_(std::make_unique<State>()) {
    Bridge& b = *state_;
    std::string error;
    b.pack = pack;
    b.gpu = ps2gpu::CreateGpu(&error);
    if (b.gpu) b.renderer = ps2gpu::CreateGsRenderer(*b.gpu, &error, b.pack != nullptr);
    if (!b.renderer) {
        ps2gpu::StopShowing();          // [Burnout] (the device goes with this: the window must not find it)
        throw std::runtime_error(error);
    }
    // Vulkan's recording on a thread of its own, beside the GS thread's.
    b.renderer = ps2gpu::MakeThreadedGsRenderer(std::move(b.renderer));
    gs::Gs& g = b.model;
    g.on_draw = [&b](const gs::Gs::DrawCall& call) { OnDraw(b, call); };
    g.on_memory = [&b](u32 begin, u32 end, bool write) { Sync(b, begin, end, write); };
    g.on_write = [&b](u32 begin, u32 end, const u8* cover) { SyncWrite(b, begin, end, cover); };
    g.on_clut_load = [&b](u64 tex0, u64 texa) { return LoadClut(b, tex0, texa); };
    g.on_transfer_done = [&b] { ApplyPatch(b); };
}

GpuGs::~GpuGs() = default;

gs::Gs& GpuGs::model() { return state_->model; }
std::string GpuGs::Describe() const { return state_->gpu->Describe(); }
void GpuGs::SyncMemory(u32 begin, u32 end, bool write) { Sync(*state_, begin, end, write); }

void GpuGs::SetScale(u32 scale) {
    Bridge& b = *state_;
    if (scale == b.renderer->Scale()) return;
    for (Owned& o : b.owned)
        if (o.gpu_newer) WriteBack(b, o);
    b.renderer->SetScale(scale);
    ImagesDropped(b);
}

std::shared_ptr<ps2gpu::GsPicture> GpuGs::ReadPicture(u32 fbp, u32 fbw, u32 psm, u32 x, u32 y, u32 width, u32 height,
                                                      std::optional<ps2gpu::GsPicture::Shown> shown) {
    Bridge& b = *state_;
    if (ps2gpu::DeviceLost()) RecoverLostGpu(b);
    // As OnDraw makes a target: one the game draws and shows is one image.
    Use(b, fbp, fbw, psm, false, std::min(2048u, fbw * 64), Is16(psm) ? 1024 : 512, y + height);
    auto picture = std::make_shared<ps2gpu::GsPicture>();
    picture->shown = shown;
    b.renderer->ReadTarget(fbp, fbw, psm, x, y, width, height, picture);
    return picture;
}

void GpuGs::EndFrame() {
    if (ps2gpu::DeviceLost()) RecoverLostGpu(*state_);
    ++state_->picture;
    for (Owned& o : state_->owned) o.done = false;
    state_->pack_frame_bytes = 0;
    if (state_->pack)
        for (auto read = state_->pack->takeLoaded(); read.entry; read = state_->pack->takeLoaded())
            if (read.image) {
                auto image = std::make_shared<ps2gpu::GsImage>();
                image->from = std::move(read.image);
                state_->pack_images[read.entry].image = std::move(image);
            }
    state_->renderer->Kick();
}

}  // namespace ps2host
