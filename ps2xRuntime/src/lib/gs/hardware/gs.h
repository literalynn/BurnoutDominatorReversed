/*
 * The Graphics Synthesizer's front end (ps2-port-engine's GS model, see README.md):
 * GIF packets from the three paths set GS registers, upload images into the GS's
 * 4 MB of local memory and make primitives, which go to on_draw: the GPU draws them
 * (gpu_bridge.cpp). [Burnout] Upstream's software rasterizer, picture output and
 * recordings are left out.
 *
 * Local memory is laid out as the GS lays it out - pages, blocks and columns
 * in the order its manual gives for each pixel format (gs_memory.cpp) - since
 * games address it directly: a texture uploaded as one format and read as
 * another must come out as on the console.
 */

#ifndef PS2HOST_GS_H
#define PS2HOST_GS_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace ps2host {
namespace gs {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;

// Pixel storage formats (PSM).
enum Psm : u32 {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

/* Local memory: 4 MB, addressed by (base pointer in 256-byte blocks, buffer
   width in 64-pixel units, x, y, format). */
class Memory {
public:
    Memory() : bytes_(4u << 20) {}
    u32 Read(u32 bp, u32 bw, u32 x, u32 y, u32 psm) const;
    void Write(u32 bp, u32 bw, u32 x, u32 y, u32 psm, u32 value);
    /* `count` pixels of row y from x on (no wrap past 2047), as Write each. */
    void WriteRun(u32 bp, u32 bw, u32 x, u32 y, u32 psm, const u32* values, u32 count);
    u8* data() { return bytes_.data(); }
    const u8* data() const { return bytes_.data(); }

    /* The byte address of a pixel (for 4-bit formats, of its byte; *nibble
       says which half). Exposed for tests. */
    static u32 Address(u32 bp, u32 bw, u32 x, u32 y, u32 psm, u32* nibble);
    /* The same from the manual's block and column tables, step by step:
       Address is it precomputed a page at a time (tests compare the two). */
    static u32 AddressReference(u32 bp, u32 bw, u32 x, u32 y, u32 psm, u32* nibble);

private:
    std::vector<u8> bytes_;
};

/* [Burnout] Its first 32 bytes are the renderer's vertex (GsVertex), and both are
   written and read 16 bytes at a time: a field alone, read back with its
   neighbours at once, waits for the store to leave the core's queue. */
struct alignas(16) Vertex {
    float x = 0, y = 0;         // pixels, after XYOFFSET
    u32 z = 0;
    u8 r = 0, g = 0, b = 0, a = 0;
    float s = 0, t = 0, q = 1;  // ST/Q
    u32 fog = 0;
    u32 u = 0, v = 0;           // UV, 1/16 texel
};

struct Context {                // one of the two drawing contexts
    u64 tex0 = 0, clamp = 0, tex1 = 0, xyoffset = 0, scissor = 0, alpha = 0;
    u64 test = 0, fba = 0, frame = 0, zbuf = 0;
    u64 miptbp1 = 0, miptbp2 = 0;   // mipmap levels 1-3 and 4-6: TBP and TBW of each
};

/* TEX1's mipmapping. The levels a primitive samples: MXL + 1 when MMIN picks
   among them (2-5), else level 0 alone - and where each lies: MIPTBP1/2's TBP
   and TBW, or for levels 1-3 with MTBA each straight after the one before
   (TBW halved, at least 1). Level n is TW-n by TH-n. */
struct MipLevels {
    u32 count = 1;
    u32 tbp[7] = {}, tbw[7] = {};
};
MipLevels LevelsOf(const Context& c);
/* How a pixel picks among them, packed (the GPU's GsDrawState::mip): 0 none -
   MMAG or MMIN by K alone, as the whole primitive - else bit 1, MXL in bits
   2-4, MMIN 5-7, MMAG 8, LCM 9, L 10-11, K 16-27. A primitive of K alone that
   never minifies has none. */
u32 MipMode(const Context& c);
/* What the GIF's decoding keeps (gs_decode.h): each path's place in its
   packet, the registers only it reads (RGBAQ, ST, UV, FOG, Q) and its own copies
   of those that place a vertex (PRIM, PRMODE, PRMODECONT, XYOFFSET). */
struct GifState {
    struct Path {
        u64 tag_low = 0, tag_high = 0;
        u32 loops = 0, reg = 0, nregs = 0, format = 0;      // loops: those left
    };
    Path paths[4];
    float q = 1;
    u64 rgbaq = 0, st = 0, uv = 0;
    u8 fog = 0;                                 // FOG: F for XYZ2/XYZ3 vertices
    u64 prim = 0, prmode = 0, prmodecont = 1, xyoffset[2] = {};
};

class Gs {
public:
    Memory memory;

    /* A GS register write by address (A+D, REGLIST, or the GIF's own). */
    void WriteRegister(u32 address, u64 value);
    /* `qwords` quadwords of GIF data on a path (1, 2 or 3). */
    void Packet(int path, const u8* data, u32 qwords);

    /* The decoding's state (gs_decode.h) and what it hands on: a register the
       GS keeps, a vertex (written into NextVertex; `draw`: XYZ2, it may draw),
       IMAGE data. */
    GifState gif;
    void Apply(u32 address, u64 value);
    Vertex& NextVertex();
    void PushVertex(bool draw);
    void Image(const u8* data, u32 qwords);

    /* Every primitive, for the renderer: PRIM, the context it draws with,
       TEXA, and its vertices (3 for a triangle, 2 for a sprite). */
    struct DrawCall {
        u64 prim;
        const Context* context;
        u64 texa;
        const Vertex* const* vertices;
        u32 count;
        u64 fogcol;
        bool pabe;
        u64 generation;     // Apply's count of registers changed: the same, none did
        u64 dimx;           // [Burnout] DIMX with DTHE on, else 0
    };
    std::function<void(const DrawCall&)> on_draw;
    /* The renderer draws; to keep its images and local memory in step it
       hears of every other access to local memory first - blocks
       [begin, end), read or written: image transfers, local copies, CLUT
       loads. */
    std::function<void(u32 begin, u32 end, bool write)> on_memory;
    /* An image transfer about to write blocks [begin, end), when set (else
       on_memory): cover[i] for block begin + i - 0 not written, 1 written in
       part, 2 written whole. A block written whole needs nothing of what was
       there before. */
    std::function<void(u32 begin, u32 end, const u8* cover)> on_write;
    /* A CLUT load (TEX0 with its CLD, and TEXA) about to happen; true if the
       renderer made it from its own copy of local memory - the model's CLUT
       then keeps its old entries for those (on_memory is not called, and
       nothing reads them but that renderer). */
    std::function<bool(u64 tex0, u64 texa)> on_clut_load;
    /* A transfer into local memory that Touch announced is done: its last
       pixel written (the bridge patches what the GPU holds newer then). */
    std::function<void()> on_transfer_done;
    /* [Burnout] SIGNAL, FINISH and LABEL (0x60-0x62). */
    std::function<void(u32 address, u64 value)> on_signal;

    /* The CLUT as the last TEX0 loaded it. */
    const std::array<u32, 256>& Clut() const { return clut_; }
    /* Changes whenever a CLUT is loaded. */
    u64 clut_loads() const { return clut_loads_; }

    /* The transfer Touch last looked at. */
    struct TouchSeen { u32 bp, bw, psm, x, y, w, h; };
    mutable TouchSeen last_transfer{};

    /* [Burnout] What the registers hold, together: save states keep it. */
    struct State {
        Context ctx[2];
        u64 prim = 0, prmode = 0, prmodecont = 1;
        u64 texclut = 0, texa = 0, fogcol = 0, dimx = 0, dthe = 0, colclamp = 1, pabe = 0, scanmsk = 0;
        u64 bitbltbuf = 0, trxpos = 0, trxreg = 0, trxdir = 3;
        u32 trx_x = 0, trx_y = 0;       // the transfer's next pixel
        bool trx_active = false;        // a host-to-local transfer waits for more data
        u32 trx_partial = 0, trx_partial_bytes = 0;     // 24-bit pixels across quadwords
        u32 cbp0 = 0, cbp1 = 0;         // CLUT bases CLD compares with
        u32 read_bytes = 0;             // a local-to-host transfer's, handed over so far
    };
    const State& state() const { return s_; }
    /* [Burnout] The current transfer's size in bytes, and a local-to-host one's
       next bytes, `max` at most (TRXDIR brought its pixels up to date). */
    u32 TransferBytes() const;
    u32 Download(u8* out, u32 max);
    /* The registers put back and the vertex queue emptied. The CLUT is read again
       from local memory, where the contexts' TEX0s say. */
    void Restore(const State& state);

private:
    void Kick(bool draw);
    void Draw();
    void Transfer(u64 value);                   // HWREG: 64 bits
    void Pixels(const u8* data, std::size_t bytes_left);
    /* Tells on_memory of a rectangle of a buffer about to be read or written. */
    void Touch(u32 bp, u32 bw, u32 psm, u32 x, u32 y, u32 w, u32 h, bool write) const;
    void LocalToLocal();
    void LoadClut(u64 tex0);
    u64 Prim() const { return (s_.prmodecont & 1) ? s_.prim : ((s_.prim & 7) | (s_.prmode & ~7ull)); }
    const Context& Ctx() const { return s_.ctx[(Prim() >> 9) & 1]; }

    State s_;
    u64 register_changes_ = 0;                  // Apply's (DrawCall::generation)
    // The vertex queue: places that stay, their order (a byte each, the
    // oldest lowest) that changes.
    Vertex vertices_[3];
    u32 order_ = 0x020100;
    u32 queued_ = 0;
    const Vertex* Queued(u32 i) const { return &vertices_[order_ >> (8 * i) & 0xFF]; }
    void DropOldest() { order_ = order_ >> 8 | (order_ & 0xFF) << 16; }
    std::array<u32, 256> clut_{};               // loaded per TEX0's CLD
    u64 clut_loads_ = 0;
};

}  // namespace gs
}  // namespace ps2host

#endif  /* PS2HOST_GS_H */
