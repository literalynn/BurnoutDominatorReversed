/*
 * The GS's front end (gs.h): registers, primitives' vertices, image transfers and
 * the CLUT. The GIF's tags are decoded in gs_decode.h, local memory's layout is in
 * gs_memory.cpp.
 */

#include "gs.h"
#include "gs_decode.h"

#include <algorithm>
#include <cstring>

namespace ps2host {
namespace gs {

namespace {

u32 Bits(u64 value, int low, int count) { return u32((value >> low) & ((1ull << count) - 1)); }

u32 BitsPerPixel(u32 psm) {
    switch (psm) {
        case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
        case PSMT8: return 8;
        case PSMT4: return 4;
        default: return 32;
    }
}

u32 From16(u32 c, u64 texa) {
    const u32 r = (c & 31) << 3, g = ((c >> 5) & 31) << 3, b = ((c >> 10) & 31) << 3;
    const u32 a = (c & 0x8000) ? Bits(texa, 32, 8) : ((Bits(texa, 15, 1) && !(c & 0x7FFF)) ? 0 : Bits(texa, 0, 8));
    return r | g << 8 | b << 16 | a << 24;
}

}  // namespace

MipLevels LevelsOf(const Context& c) {
    MipLevels m;
    m.tbp[0] = Bits(c.tex0, 0, 14);
    m.tbw[0] = Bits(c.tex0, 14, 6);
    const u32 mxl = std::min(Bits(c.tex1, 2, 3), 6u), mmin = Bits(c.tex1, 6, 3);
    if (mxl == 0 || mmin < 2 || mmin > 5) return m;
    m.count = mxl + 1;
    const u32 tw = 1u << std::min(Bits(c.tex0, 26, 4), 10u), th = 1u << std::min(Bits(c.tex0, 30, 4), 10u);
    const u32 bits = BitsPerPixel(Bits(c.tex0, 20, 6));
    for (u32 n = 1; n <= mxl; ++n) {
        if (n <= 3 && Bits(c.tex1, 9, 1)) {
            const u32 w = std::max(1u, tw >> (n - 1)), h = std::max(1u, th >> (n - 1));
            m.tbp[n] = m.tbp[n - 1] + w * h * bits / 8 / 256;
            m.tbw[n] = std::max(1u, m.tbw[n - 1] / 2);
        } else {
            const u64 r = n <= 3 ? c.miptbp1 : c.miptbp2;
            const int shift = int((n - 1) % 3) * 20;
            m.tbp[n] = Bits(r, shift, 14);
            m.tbw[n] = Bits(r, shift + 14, 6);
        }
    }
    return m;
}

u32 MipMode(const Context& c) {
    const int k = int(s32(Bits(c.tex1, 32, 12) << 20) >> 20);
    if (LevelsOf(c).count == 1 || (Bits(c.tex1, 0, 1) && k <= 0)) return 0;
    return 2u | std::min(Bits(c.tex1, 2, 3), 6u) << 2 | Bits(c.tex1, 6, 3) << 5 | Bits(c.tex1, 5, 1) << 8 |
           Bits(c.tex1, 0, 1) << 9 | Bits(c.tex1, 19, 2) << 10 | Bits(c.tex1, 32, 12) << 16;
}

void Gs::Packet(int path, const u8* data, u32 qwords) { GifDecode<Gs>::Packet(gif, *this, path, data, qwords); }

// ---------------------------------------------------------------- registers

void Gs::WriteRegister(u32 address, u64 value) { GifDecode<Gs>::Register(gif, *this, address, value); }

/* Where the decoding writes a vertex (GifDecode::Position). */
Vertex& Gs::NextVertex() {
    if (queued_ == 3) {                         // keep the newest two
        DropOldest();
        queued_ = 2;
    }
    return vertices_[order_ >> (8 * queued_) & 0xFF];
}

/* The vertex written there: queued, and the primitive drawn once there are
   enough (Kick). */
void Gs::PushVertex(bool draw) {
    ++queued_;
    Kick(draw);
}

void Gs::Kick(bool draw) {
    const u32 type = Prim() & 7;
    switch (type) {
        case 0:                                         // point
            if (draw) Draw();
            queued_ = 0;
            break;
        case 1: case 6:                                 // line, sprite
            if (queued_ < 2) return;
            if (draw) Draw();
            queued_ = 0;
            break;
        case 2:                                         // line strip
            if (queued_ < 2) return;
            if (draw) Draw();
            DropOldest();
            queued_ = 1;
            break;
        case 3:                                         // triangle
            if (queued_ < 3) return;
            if (draw) Draw();
            queued_ = 0;
            break;
        case 4:                                         // triangle strip
            if (queued_ < 3) return;
            if (draw) Draw();
            DropOldest();
            queued_ = 2;
            break;
        case 5:                                         // triangle fan
            if (queued_ < 3) return;
            if (draw) Draw();
            order_ = (order_ & 0xFF) | (order_ & 0xFF00) << 8 | order_ >> 16 << 8;      // the first stays
            queued_ = 2;
            break;
        default:
            queued_ = 0;
            break;
    }
}

void Gs::Draw() {
    const Vertex* const queue[3] = {Queued(0), Queued(1), Queued(2)};
    if (on_draw)
        on_draw(DrawCall{Prim(), &Ctx(), s_.texa, queue, queued_, s_.fogcol, (s_.pabe & 1) != 0, register_changes_,
                         (s_.dthe & 1) ? s_.dimx : 0});
}

/* The registers the GS keeps (every one but those only the decoding reads). */
void Gs::Apply(u32 address, u64 value) {
    // [Burnout] Counted when it changes something: a game writes the PRIM it had before every strip.
    const auto set = [this](u64& kept, u64 now) {
        register_changes_ += kept != now;
        kept = now;
    };
    switch (address) {
        case 0x00: set(s_.prim, value); queued_ = 0; break;
        case 0x06: case 0x07:
            set(s_.ctx[address - 0x06].tex0, value);
            LoadClut(value);
            break;
        case 0x08: case 0x09: set(s_.ctx[address - 0x08].clamp, value); break;
        case 0x14: case 0x15: set(s_.ctx[address - 0x14].tex1, value); break;
        case 0x34: case 0x35: set(s_.ctx[address - 0x34].miptbp1, value); break;
        case 0x36: case 0x37: set(s_.ctx[address - 0x36].miptbp2, value); break;
        case 0x16: case 0x17: {
            // TEX2: TEX0's format and CLUT fields only.
            u64& tex0 = s_.ctx[address - 0x16].tex0;
            const u64 mask = (0x3Full << 20) | (0x7FFFFFFull << 37);
            set(tex0, (tex0 & ~mask) | (value & mask));
            LoadClut(tex0);
            break;
        }
        case 0x18: case 0x19: set(s_.ctx[address - 0x18].xyoffset, value); break;
        case 0x1A: set(s_.prmodecont, value); break;
        case 0x1B: set(s_.prmode, value); break;
        case 0x1C: s_.texclut = value; break;
        case 0x3B: set(s_.texa, value); break;
        case 0x3D: set(s_.fogcol, value); break;
        case 0x40: case 0x41: set(s_.ctx[address - 0x40].scissor, value); break;
        case 0x42: case 0x43: set(s_.ctx[address - 0x42].alpha, value); break;
        case 0x22: s_.scanmsk = value; break;
        case 0x44: set(s_.dimx, value); break;
        case 0x45: set(s_.dthe, value); break;
        case 0x46: set(s_.colclamp, value); break;
        case 0x47: case 0x48: set(s_.ctx[address - 0x47].test, value); break;
        case 0x49: set(s_.pabe, value); break;
        case 0x4A: case 0x4B: set(s_.ctx[address - 0x4A].fba, value); break;
        case 0x4C: case 0x4D: set(s_.ctx[address - 0x4C].frame, value); break;
        case 0x4E: case 0x4F: set(s_.ctx[address - 0x4E].zbuf, value); break;
        case 0x50: s_.bitbltbuf = value; break;
        case 0x51: s_.trxpos = value; break;
        case 0x52: s_.trxreg = value; break;
        case 0x53:
            s_.trxdir = value & 3;
            s_.trx_x = 0;
            s_.trx_y = 0;
            s_.read_bytes = 0;
            s_.trx_active = s_.trxdir == 0;
            if (on_memory) {
                const u32 w = Bits(s_.trxreg, 0, 12), h = Bits(s_.trxreg, 32, 12);
                if (s_.trxdir == 0 || s_.trxdir == 2)       // into local memory
                    Touch(Bits(s_.bitbltbuf, 32, 14), Bits(s_.bitbltbuf, 48, 6), Bits(s_.bitbltbuf, 56, 6),
                          Bits(s_.trxpos, 32, 11), Bits(s_.trxpos, 48, 11), w, h, true);
                if (s_.trxdir == 1 || s_.trxdir == 2)       // out of it
                    Touch(Bits(s_.bitbltbuf, 0, 14), Bits(s_.bitbltbuf, 16, 6), Bits(s_.bitbltbuf, 24, 6),
                          Bits(s_.trxpos, 0, 11), Bits(s_.trxpos, 16, 11), w, h, false);
            }
            if (s_.trxdir == 2) {
                LocalToLocal();
                if (on_transfer_done) on_transfer_done();
            }
            break;
        case 0x54: Transfer(value); break;
        case 0x60: case 0x61: case 0x62: if (on_signal) on_signal(address, value); break;
        default: break;
    }
}

// ---------------------------------------------------------------- transfers

void Gs::Transfer(u64 value) {
    // [Burnout] 64 bits: upstream took a whole quadword here, the second half zero.
    u8 bytes[8];
    std::memcpy(bytes, &value, 8);
    Pixels(bytes, 8);
}

void Gs::Image(const u8* data, u32 qwords) { Pixels(data, std::size_t(qwords) * 16); }

/* HWREG or IMAGE data, a multiple of 8 bytes. */
void Gs::Pixels(const u8* data, std::size_t bytes_left) {
    if (!s_.trx_active) return;
    const u32 dbp = Bits(s_.bitbltbuf, 32, 14), dbw = Bits(s_.bitbltbuf, 48, 6), psm = Bits(s_.bitbltbuf, 56, 6);
    const u32 dx = Bits(s_.trxpos, 32, 11), dy = Bits(s_.trxpos, 48, 11);
    const u32 w = Bits(s_.trxreg, 0, 12), h = Bits(s_.trxreg, 32, 12);
    if (!w || !h) { s_.trx_active = false; return; }
    // Up to 256 bytes' pixels at a time, then written a row's run at a
    // time (WriteRun: one call, not one a pixel).
    constexpr u32 kChunk = 256;
    u32 pixels[2 * kChunk];
    for (const u8* bytes = data; bytes_left && s_.trx_active; bytes += kChunk) {
        const u32 size = u32(std::min<std::size_t>(kChunk, bytes_left));
        bytes_left -= size;
        u32 n = 0;
        switch (psm) {
            case PSMCT32: case PSMZ32:
                std::memcpy(pixels, bytes, size);       // little-endian words, as the GS takes them
                n = size / 4;
                break;
            case PSMCT24: case PSMZ24:
                // 24-bit pixels run across quadwords: gather bytes.
                for (u32 i = 0; i < size; ++i) {
                    s_.trx_partial |= u32(bytes[i]) << (8 * s_.trx_partial_bytes);
                    if (++s_.trx_partial_bytes == 3) { pixels[n++] = s_.trx_partial; s_.trx_partial = 0; s_.trx_partial_bytes = 0; }
                }
                break;
            case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
                for (u32 i = 0; i < size; i += 2) {
                    std::uint16_t half;
                    std::memcpy(&half, bytes + i, 2);
                    pixels[n++] = half;
                }
                break;
            case PSMT8: case PSMT8H:
                for (u32 i = 0; i < size; ++i) pixels[n++] = bytes[i];
                break;
            case PSMT4: case PSMT4HL: case PSMT4HH:
                for (u32 i = 0; i < size; ++i) { pixels[n++] = bytes[i] & 15; pixels[n++] = bytes[i] >> 4; }
                break;
            default:
                s_.trx_active = false;
                break;
        }
        for (u32 i = 0; i < n && s_.trx_active;) {
            const u32 x = (dx + s_.trx_x) % 2048, y = (dy + s_.trx_y) % 2048;
            const u32 run = std::min({n - i, w - s_.trx_x, 2048 - x});
            memory.WriteRun(dbp, dbw, x, y, psm, pixels + i, run);
            i += run;
            s_.trx_x += run;
            if (s_.trx_x == w) {
                s_.trx_x = 0;
                if (++s_.trx_y == h) {
                    s_.trx_active = false;
                    if (on_transfer_done) on_transfer_done();
                }
            }
        }
    }
}

u32 Gs::TransferBytes() const {
    const u32 psm = Bits(s_.bitbltbuf, s_.trxdir == 1 ? 24 : 56, 6);
    const u32 bits = psm == PSMCT24 || psm == PSMZ24 ? 24
                   : psm == PSMT8H ? 8
                   : psm == PSMT4HL || psm == PSMT4HH ? 4 : BitsPerPixel(psm);
    return (Bits(s_.trxreg, 0, 12) * Bits(s_.trxreg, 32, 12) * bits + 7) / 8;
}

u32 Gs::Download(u8* out, u32 max) {
    if (s_.trxdir != 1) return 0;
    const u32 bytes = TransferBytes(), count = std::min(max, bytes - std::min(bytes, s_.read_bytes));
    const u32 bp = Bits(s_.bitbltbuf, 0, 14), bw = Bits(s_.bitbltbuf, 16, 6), psm = Bits(s_.bitbltbuf, 24, 6);
    const u32 sx = Bits(s_.trxpos, 0, 11), sy = Bits(s_.trxpos, 16, 11), w = Bits(s_.trxreg, 0, 12);
    const u32 bits = count ? u32(u64(bytes) * 8 / (u64(w) * Bits(s_.trxreg, 32, 12))) : 0;
    auto pixel = [&](u32 n) { return memory.Read(bp, bw, (sx + n % w) % 2048, (sy + n / w) % 2048, psm); };
    for (u32 i = 0; i < count; ++i) {
        const u32 at = s_.read_bytes++;
        out[i] = bits == 4 ? u8((pixel(at * 2) & 15) | (pixel(at * 2 + 1) & 15) << 4)
                           : u8(pixel(at / (bits / 8)) >> (at % (bits / 8) * 8));
    }
    return count;
}

void Gs::LocalToLocal() {
    const u32 sbp = Bits(s_.bitbltbuf, 0, 14), sbw = Bits(s_.bitbltbuf, 16, 6), spsm = Bits(s_.bitbltbuf, 24, 6);
    const u32 dbp = Bits(s_.bitbltbuf, 32, 14), dbw = Bits(s_.bitbltbuf, 48, 6), dpsm = Bits(s_.bitbltbuf, 56, 6);
    const u32 sx = Bits(s_.trxpos, 0, 11), sy = Bits(s_.trxpos, 16, 11);
    const u32 dx = Bits(s_.trxpos, 32, 11), dy = Bits(s_.trxpos, 48, 11);
    const u32 w = Bits(s_.trxreg, 0, 12), h = Bits(s_.trxreg, 32, 12);
    std::vector<u32> copy(std::size_t(w) * h);
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) copy[y * w + x] = memory.Read(sbp, sbw, (sx + x) % 2048, (sy + y) % 2048, spsm);
    for (u32 y = 0; y < h; ++y)
        for (u32 x = 0; x < w; ++x) memory.Write(dbp, dbw, (dx + x) % 2048, (dy + y) % 2048, dpsm, copy[y * w + x]);
}

// ---------------------------------------------------------------- CLUT

void Gs::LoadClut(u64 tex0) {
    const u32 psm = Bits(tex0, 20, 6), cld = Bits(tex0, 61, 3);
    if (psm != PSMT8 && psm != PSMT4 && psm != PSMT8H && psm != PSMT4HL && psm != PSMT4HH) return;
    const u32 cbp = Bits(tex0, 37, 14), cpsm = Bits(tex0, 51, 4), csa = Bits(tex0, 56, 5);
    bool load = cld == 1 || cld == 2 || cld == 3;
    if (cld == 4) load = cbp != s_.cbp0;
    if (cld == 5) load = cbp != s_.cbp1;
    if (cld == 2 || cld == 4) s_.cbp0 = cbp;
    if (cld == 3 || cld == 5) s_.cbp1 = cbp;
    if (!load) return;
    ++clut_loads_;
    if (on_clut_load && on_clut_load(tex0, s_.texa)) return;
    if (on_memory) on_memory(cbp, cbp + 8, false);
    const bool eight = psm == PSMT8 || psm == PSMT8H;
    const u32 count = eight ? 256 : 16;
    // CSM2 (TEX0 bit 55): the CLUT is one row of a CT16 buffer, entry i at
    // (TEXCLUT COU * 16 + i, COV) in a buffer CBW wide - no swizzle, no CSA.
    const bool csm2 = Bits(tex0, 55, 1);
    const u32 cbw = csm2 ? std::max<u32>(1, Bits(s_.texclut, 0, 6)) : 1;
    const u32 format = cpsm == 0 ? PSMCT32 : cpsm;
    if (!csm2 && (format == PSMCT32 || format == PSMCT24 || format == PSMCT16 || format == PSMCT16S)) {
        // CSM1, the usual: every entry inside the CLUT's first page, so its
        // byte is the base block's (cbp * 256) plus where the page puts it -
        // the same each load: the entries' offsets once a format, the bytes
        // read straight (Burnout 3 loads ~650 CLUTs a frame in a pile-up,
        // 256 Memory::Read each were a twentieth of the GS thread).
        struct Offsets {
            u32 at[4][2][256];      // [format: CT32, CT24, CT16, CT16S][eight][entry]
            Offsets() {
                const u32 formats[4] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S};
                for (u32 f = 0; f < 4; ++f)
                    for (u32 e = 0; e < 2; ++e)
                        for (u32 i = 0; i < (e ? 256u : 16u); ++i) {
                            const u32 p = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
                            u32 nibble = 0;
                            at[f][e][i] = e ? Memory::Address(0, 1, p % 16, p / 16, formats[f], &nibble)
                                            : Memory::Address(0, 1, i % 8, i / 8, formats[f], &nibble);
                        }
            }
        };
        static const Offsets offsets;
        const u32 f = format == PSMCT32 ? 0 : format == PSMCT24 ? 1 : format == PSMCT16 ? 2 : 3;
        const u32* at = offsets.at[f][eight ? 1 : 0];
        const u8* bytes = memory.data();
        const u32 base = cbp * 256;
        constexpr u32 kMemoryMask = (4u << 20) - 1;
        for (u32 i = 0; i < count; ++i) {
            const u8* p = bytes + ((base + at[i]) & kMemoryMask);
            u32 color;
            if (f == 0) {
                color = u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16 | u32(p[3]) << 24;
            } else if (f == 1) {
                const u32 rgb = u32(p[0]) | u32(p[1]) << 8 | u32(p[2]) << 16;
                color = rgb | ((Bits(s_.texa, 15, 1) && !rgb) ? 0 : Bits(s_.texa, 0, 8)) << 24;
            } else {
                color = From16(u32(p[0]) | u32(p[1]) << 8, s_.texa);
            }
            clut_[eight ? i : (csa * 16 + i) % 256] = color;
        }
        return;
    }
    for (u32 i = 0; i < count; ++i) {
        // CSM1: an 8-bit CLUT is a 16x16 image with index bits 3 and 4 swapped;
        // a 4-bit one an 8x2 image.
        u32 x, y;
        if (csm2) {
            x = Bits(s_.texclut, 6, 6) * 16 + i;
            y = Bits(s_.texclut, 12, 10);
        } else if (eight) {
            const u32 p = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
            x = p % 16;
            y = p / 16;
        } else {
            x = i % 8;
            y = i / 8;
        }
        const u32 raw = memory.Read(cbp, cbw, x, y, cpsm == 0 ? PSMCT32 : cpsm);
        u32 color;
        if (cpsm == PSMCT32) {
            color = raw;
        } else if (cpsm == PSMCT24) {
            // A 24-bit CLUT (Mister Mosquito's 8-bit textures): its colour,
            // and TEXA's alpha as for a 24-bit texel - as the GPU's load does.
            const u32 rgb = raw & 0xFFFFFF;
            color = rgb | ((Bits(s_.texa, 15, 1) && !rgb) ? 0 : Bits(s_.texa, 0, 8)) << 24;
        } else {
            color = From16(raw, s_.texa);
        }
        clut_[eight || csm2 ? i : (csa * 16 + i) % 256] = color;
    }
}

void Gs::Touch(u32 bp, u32 bw, u32 psm, u32 x, u32 y, u32 w, u32 h, bool write) const {
    if (!on_memory) return;
    last_transfer = TouchSeen{bp, bw, psm, x, y, w, h};
    // Whole rows of pages: buffers are laid out a page (8 KB, 32 blocks) at a
    // time, rows of FBW pages, 32 to 128 pixels tall by format.
    const u32 page_rows = (psm == PSMCT32 || psm == PSMCT24 || psm == PSMZ32 || psm == PSMZ24) ? 32
                        : (psm == PSMT4) ? 128 : 64;
    const u32 pages_wide = std::max(1u, (psm == PSMT8 || psm == PSMT4) ? bw / 2 : bw);
    const u32 rows = (y + h + page_rows - 1) / page_rows;
    const u32 begin = bp, end = bp + rows * pages_wide * 32;
    // Written, which blocks the rectangle covers, whole or in part, a block's
    // pixels at a time (8x8 32-bit, 16x8 16-bit, 16x16 8-bit, 32x16 4-bit):
    // only those in part need what was there (with --gpu, brought back from
    // the GPU, which waits for it). Formats that write part of a pixel
    // (8H, 4HL, 4HH), and a rectangle past the buffer's width, as before.
    u32 cw = 0, ch = 0;
    switch (psm) {
        case PSMCT32: case PSMCT24: case PSMZ32: case PSMZ24: cw = 8; ch = 8; break;
        case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: cw = 16; ch = 8; break;
        case PSMT8: cw = 16; ch = 16; break;
        case PSMT4: cw = 32; ch = 16; break;
        default: break;
    }
    if (!write || !on_write || !cw || !bw || x + w > bw * 64 || end > 16384 || end <= begin) {
        on_memory(begin, end, write);
        return;
    }
    std::vector<u8> cover(end - begin, 0);
    for (u32 cy = y / ch * ch; cy < y + h; cy += ch)
        for (u32 cx = x / cw * cw; cx < x + w; cx += cw) {
            u32 nibble = 0;
            const u32 block = Memory::Address(bp, bw, cx, cy, psm, &nibble) / 256;
            if (block < begin || block >= end) {        // (not expected: as before)
                on_memory(begin, end, write);
                return;
            }
            const bool whole = cx >= x && cx + cw <= x + w && cy >= y && cy + ch <= y + h;
            u8& c = cover[block - begin];
            c = std::max<u8>(c, whole ? 2 : 1);
        }
    on_write(begin, end, cover.data());
}

void Gs::Restore(const State& state) {
    s_ = state;
    queued_ = 0;
    ++register_changes_;
    // CLD 1: load, whatever was loaded last (s_.cbp0, s_.cbp1 untouched).
    for (const Context& c : s_.ctx) LoadClut((c.tex0 & ~(7ull << 61)) | 1ull << 61);
}

}  // namespace gs
}  // namespace ps2host
