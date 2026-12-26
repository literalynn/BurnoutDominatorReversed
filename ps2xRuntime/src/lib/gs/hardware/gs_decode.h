/*
 * The GIF's decoding (gs.h's GifState): tags, PACKED, REGLIST and IMAGE
 * data, and the vertices the XYZ registers make - what turns a GIF packet
 * into register writes, vertices and image data. It hands them to a Sink (Gs):
 *
 *   Apply(address, value)      a register write the GS model keeps (every
 *                              register but RGBAQ, ST, UV, FOG and the XYZs,
 *                              which only the decoding reads)
 *   NextVertex()               where the next vertex goes
 *   PushVertex(draw)           the vertex written there, and whether it draws
 *                              (XYZ2) or only joins the queue (XYZ3)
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
#include <emmintrin.h>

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
        // [Burnout] ST, RGBAQ and XYZF2 or XYZ2: more than four fifths of the loops of a race.
        if (nregs == 3 && !reg && descriptors[0] == 2 && descriptors[1] == 1 && (descriptors[2] == 4 || descriptors[2] == 5)) {
            const u32 whole = std::min(loops, u32((end - data) / 48));
            if (whole) data = descriptors[2] == 4 ? Vertices<true>(s, k, data, whole) : Vertices<false>(s, k, data, whole);
            loops -= whole;
        }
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

    /* Those loops, whole: what Packed does for each of their registers, a vertex put
       together in registers (kept in GifState in between, each 16-byte load
       of what 8-byte stores had just left there waited for them). */
    template <bool kFog>
    static const u8* Vertices(GifState& s, Sink& k, const u8* data, u32 loops) {
        const u64 xyoffset = Offset(s), kept_uv = Uv(s);
        const __m128i offset = _mm_set_epi32(0, 0, int(Bits(xyoffset, 32, 16)), int(Bits(xyoffset, 0, 16)));
        const __m128i low16 = _mm_set_epi32(0, 0, 0xFFFF, 0xFFFF), low8 = _mm_set1_epi32(0xFF);
        const __m128i stq = _mm_set_epi32(0, -1, -1, -1), fog = _mm_set_epi32(int(s.fog), 0, 0, 0);
        const __m128i z_fog = _mm_set_epi32(0xFF, 0xFFFFFF, 0, 0), third = _mm_set_epi32(0, -1, 0, 0), fourth = _mm_set_epi32(-1, 0, 0, 0);
        const __m128 pixel = _mm_set1_ps(1.0f / 16.0f);
        __m128i st, rgba;
        do {
            st = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
            rgba = _mm_and_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 16)), low8);
            const __m128i at = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + 32));
            data += 48;
            rgba = _mm_packs_epi32(rgba, rgba);
            rgba = _mm_packus_epi16(rgba, rgba);                                    // the colour, four times
            const __m128i xy = _mm_castps_si128(_mm_mul_ps(_mm_cvtepi32_ps(_mm_sub_epi32(_mm_and_si128(at, low16), offset)), pixel));
            const __m128i depth = kFog ? _mm_and_si128(_mm_srli_epi32(at, 4), z_fog) : at;     // Z third (and F fourth)
            Vertex& v = k.NextVertex();
            _mm_store_si128(reinterpret_cast<__m128i*>(&v.x),
                            _mm_or_si128(xy, _mm_or_si128(_mm_and_si128(depth, third), _mm_and_si128(rgba, fourth))));
            _mm_store_si128(reinterpret_cast<__m128i*>(&v.s),
                            _mm_or_si128(_mm_and_si128(st, stq), kFog ? _mm_and_si128(depth, fourth) : fog));
            std::memcpy(&v.u, &kept_uv, 8);
            k.PushVertex(!(_mm_extract_epi16(at, 6) & 0x8000));                     // ADC
        } while (--loops);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(&s.st), st);
        const u32 q = u32(_mm_cvtsi128_si32(_mm_srli_si128(st, 8)));
        std::memcpy(&s.q, &q, 4);
        s.rgbaq = u32(_mm_cvtsi128_si32(rgba)) | u64(q) << 32;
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
                const bool adc = descriptor == 0xC || Bits(high, 47, 1);
                Position(s, k, Bits(low, 0, 16), Bits(low, 32, 16), Bits(high, 4, 24), Bits(high, 36, 8), !adc);
                break;
            }
            case 0x5: case 0xD: {                           // XYZ2 / XYZ3
                const bool adc = descriptor == 0xD || Bits(high, 47, 1);
                Position(s, k, Bits(low, 0, 16), Bits(low, 32, 16), u32(high), s.fog, !adc);
                break;
            }
            case 0xA: Register(s, k, 0x0A, u64(Bits(high, 36, 8)) << 56); break;  // FOG
            case 0xE: Register(s, k, u32(high & 0xFF), low); break;               // A+D
            case 0xF: break;                                                    // NOP
            default: Register(s, k, descriptor, low); break; // TEX0, CLAMP
        }
    }

    /* XYOFFSET of the context PRIM (or PRMODE) names; UV as a vertex has it. */
    static u64 Offset(const GifState& s) {
        return s.xyoffset[(((s.prmodecont & 1) ? s.prim : s.prmode) >> 9) & 1];
    }
    static u64 Uv(const GifState& s) { return Bits(s.uv, 0, 14) | u64(Bits(s.uv, 16, 14)) << 32; }

    /* A vertex: its position (1/16 pixels, before XYOFFSET), Z and fog, the rest
       latched. */
    static void Position(GifState& s, Sink& k, u32 x, u32 y, u32 z, u32 fog, bool draw) {
        const u64 xyoffset = Offset(s);
        const __m128i at = _mm_set_epi32(0, 0, int(y) - int(Bits(xyoffset, 32, 16)), int(x) - int(Bits(xyoffset, 0, 16)));
        const __m128i xy = _mm_castps_si128(_mm_mul_ps(_mm_cvtepi32_ps(at), _mm_set1_ps(1.0f / 16.0f)));
        const u64 z_rgba = z | (s.rgbaq & 0xFFFFFFFFull) << 32, q_fog = s.rgbaq >> 32 | u64(fog) << 32;
        Vertex& v = k.NextVertex();
        _mm_store_si128(reinterpret_cast<__m128i*>(&v.x), _mm_unpacklo_epi64(xy, _mm_set_epi64x(0, (long long)(z_rgba))));
        _mm_store_si128(reinterpret_cast<__m128i*>(&v.s),
                        _mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&s.st)), _mm_set_epi64x(0, (long long)(q_fog))));
        const u64 uv = Uv(s);
        std::memcpy(&v.u, &uv, 8);
        k.PushVertex(draw);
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
                const bool f = address == 0x04 || address == 0x0C;
                Position(s, k, Bits(value, 0, 16), Bits(value, 16, 16), f ? Bits(value, 32, 24) : u32(value >> 32),
                         f ? u32(value >> 56) : s.fog, address == 0x04 || address == 0x05);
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
