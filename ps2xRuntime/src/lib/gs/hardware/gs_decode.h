/*
 * The GIF's decoding (gs.h's GifState): tags, PACKED, REGLIST and IMAGE
 * data, and the vertices the XYZ registers make - what turns a GIF packet
 * into register writes, vertices and image data. It hands them to a Sink (Gs):
 *
 *   Apply(address, value)      a register write the GS model keeps (every
 *                              register but RGBAQ, ST, UV, FOG and the XYZs,
 *                              which only the decoding reads)
 *   PushVertex(vertex, draw)   a vertex, and whether it draws (XYZ2) or
 *                              only joins the queue (XYZ3)
 *   Image(data, qwords)        IMAGE data, whole quadwords
 *
 * A GIF tag (GS User's Manual, chapter 7) is a quadword:
 *   bits 0-14 NLOOP, 15 EOP, 46 PRE, 47-57 PRIM, 58-59 FLG, 60-63 NREG,
 *   64-127 REGS (NREG 4-bit register descriptors)
 * FLG 0 PACKED: a quadword per register, in the descriptor's packed format;
 * 1 REGLIST: a 64-bit register value per descriptor, two per quadword;
 * 2 IMAGE (and 3): NLOOP quadwords of image data for HWREG.
 */

#ifndef PS2HOST_GS_DECODE_H
#define PS2HOST_GS_DECODE_H

#include <algorithm>
#include <cstring>

#include "gs.h"

namespace ps2host {
namespace gs {

template <class Sink>
struct GifDecode {
    static u32 Bits(u64 value, int low, int count) { return u32((value >> low) & ((1ull << count) - 1)); }
    static float AsFloat(u32 bits) {
        float f;
        std::memcpy(&f, &bits, 4);
        return f;
    }

    static u64 Load(const u8* p) {
        u64 v;
        std::memcpy(&v, p, 8);
        return v;
    }

    static void Packet(GifState& s, Sink& k, int path, const u8* data, u32 qwords) {
        GifState::Path& p = s.paths[path];
        for (const u8* end = data + std::size_t(qwords) * 16; data != end;) {
            if (!p.loops) {
                Tag(s, k, p, Load(data), Load(data + 8));
                data += 16;
            } else if (p.format == 0) {
                data = PackedRun(s, k, p, data, end);
            } else if (p.format == 1) {
                Reglist(s, k, p, Load(data), Load(data + 8));
                data += 16;
            } else {
                const u32 n = std::min(p.loops, u32((end - data) / 16));
                k.Image(data, n);
                p.loops -= n;
                data += std::size_t(n) * 16;
            }
        }
    }

    static void Tag(GifState& s, Sink& k, GifState::Path& p, u64 low, u64 high) {
        p.tag_low = low;
        p.tag_high = high;
        p.loops = Bits(low, 0, 15);
        p.format = Bits(low, 58, 2);
        p.nregs = Bits(low, 60, 4);
        if (!p.nregs) p.nregs = 16;
        p.reg = 0;
        s.q = 1.0f;
        if (Bits(low, 46, 1) && p.format == 0) Register(s, k, 0x00, Bits(low, 47, 11));
    }

    /* PACKED quadwords until the tag's loops end or the data does (a
       quadword left at least): each register's descriptor from the tag once,
       the place in the loop in locals (a quadword's descriptor shifted out of
       the tag, and the tag's fields read again, each time were most of the
       decoding). Returns where it stopped. */
    static const u8* PackedRun(GifState& s, Sink& k, GifState::Path& p, const u8* data, const u8* end) {
        u32 descriptors[16];
        const u32 nregs = p.nregs;
        for (u32 r = 0; r < nregs; ++r) descriptors[r] = u32(p.tag_high >> (4 * r)) & 15;
        u32 reg = p.reg, loops = p.loops;
        while (loops && data != end) {
            Packed(s, k, descriptors[reg], Load(data), Load(data + 8));
            data += 16;
            if (++reg == nregs) {
                reg = 0;
                --loops;
            }
        }
        p.reg = reg;
        p.loops = loops;
        return data;
    }

    static void Reglist(GifState& s, Sink& k, GifState::Path& p, u64 low, u64 high) {
        for (u64 value : {low, high}) {
            if (!p.loops) break;
            const u32 descriptor = u32(p.tag_high >> (4 * p.reg)) & 15;
            if (descriptor != 0xE && descriptor != 0xF) Register(s, k, descriptor, value);
            if (++p.reg == p.nregs) { p.reg = 0; --p.loops; }
        }
    }

    static void Packed(GifState& s, Sink& k, u32 descriptor, u64 low, u64 high) {
        switch (descriptor) {
            case 0x0: Register(s, k, 0x00, low & 0x7FF); break;
            case 0x1: {                                     // RGBA, Q from ST
                u32 qbits;
                std::memcpy(&qbits, &s.q, 4);
                s.rgbaq = Bits(low, 0, 8) | Bits(low, 32, 8) << 8 | u64(Bits(high, 0, 8)) << 16 |
                          u64(Bits(high, 32, 8)) << 24 | u64(qbits) << 32;
                break;
            }
            case 0x2: s.st = low; s.q = AsFloat(u32(high)); break;   // Q waits for the next RGBA
            case 0x3: s.uv = Bits(low, 0, 14) | u64(Bits(low, 32, 14)) << 16; break;
            case 0x4: case 0xC: {                           // XYZF2 / XYZF3
                const u64 value = Bits(low, 0, 16) | u64(Bits(low, 32, 16)) << 16 |
                                  u64(Bits(high, 4, 24)) << 32 | u64(Bits(high, 36, 8)) << 56;
                const bool adc = descriptor == 0xC || Bits(high, 47, 1);
                Register(s, k, adc ? 0x0C : 0x04, value);
                break;
            }
            case 0x5: case 0xD: {                           // XYZ2 / XYZ3
                const u64 value = Bits(low, 0, 16) | u64(Bits(low, 32, 16)) << 16 | u64(u32(high)) << 32;
                const bool adc = descriptor == 0xD || Bits(high, 47, 1);
                Register(s, k, adc ? 0x0D : 0x05, value);
                break;
            }
            case 0xA: Register(s, k, 0x0A, u64(Bits(high, 36, 8)) << 56); break;  // FOG
            case 0xE: Register(s, k, u32(high & 0xFF), low); break;               // A+D
            case 0xF: break;                                                    // NOP
            default: Register(s, k, descriptor, low); break; // TEX0, CLAMP
        }
    }

    /* A register write: the decoding's own registers kept here, a vertex
       made, everything else (PRIM, XYOFFSET and PRMODE/PRMODECONT here too)
       handed on. */
    static void Register(GifState& s, Sink& k, u32 address, u64 value) {
        switch (address) {
            case 0x00: s.prim = value; k.Apply(address, value); break;
            case 0x01: s.rgbaq = value; break;
            case 0x02: s.st = value; break;
            case 0x03: s.uv = value; break;
            case 0x0A: s.fog = u8(value >> 56); break;
            case 0x04: case 0x05: case 0x0C: case 0x0D: {
                // A vertex: position from the register, the rest latched.
                const u64 prim = (s.prmodecont & 1) ? s.prim : ((s.prim & 7) | (s.prmode & ~7ull));
                const u64 xyoffset = s.xyoffset[(prim >> 9) & 1];
                Vertex v;
                const bool f = address == 0x04 || address == 0x0C;
                v.x = (float(Bits(value, 0, 16)) - float(Bits(xyoffset, 0, 16))) / 16.0f;
                v.y = (float(Bits(value, 16, 16)) - float(Bits(xyoffset, 32, 16))) / 16.0f;
                v.z = f ? Bits(value, 32, 24) : u32(value >> 32);
                v.fog = f ? u8(value >> 56) : s.fog;
                v.r = u8(s.rgbaq); v.g = u8(s.rgbaq >> 8); v.b = u8(s.rgbaq >> 16); v.a = u8(s.rgbaq >> 24);
                v.q = AsFloat(u32(s.rgbaq >> 32));
                v.s = AsFloat(u32(s.st));
                v.t = AsFloat(u32(s.st >> 32));
                v.u = Bits(s.uv, 0, 14);
                v.v = Bits(s.uv, 16, 14);
                k.PushVertex(v, address == 0x04 || address == 0x05);
                break;
            }
            case 0x18: case 0x19:
                s.xyoffset[address - 0x18] = value;
                k.Apply(address, value);
                break;
            case 0x1A: s.prmodecont = value; k.Apply(address, value); break;
            case 0x1B: s.prmode = value; k.Apply(address, value); break;
            default: k.Apply(address, value); break;
        }
    }
};

}  // namespace gs
}  // namespace ps2host

#endif  /* PS2HOST_GS_DECODE_H */
