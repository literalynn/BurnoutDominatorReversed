#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_control_flow_attributes : require
// The GS's per-pixel work, in its own terms (0-255, with 0x80 as 1.0 where it
// multiplies): the texture function, then the alpha test. Blending is the
// fixed-function blender's; the GS's factor - source alpha or FIX over 128 -
// goes out as the second output (dual-source blending), since the alpha
// written is the source alpha as it is. Compiled a second time with
// SINGLE_OUTPUT for devices without dual-source blending, and a third with
// SHADER_BLEND: the GS's blend done here, from a copy of the target - for a
// factor the blender cannot have (FIX over 0x80: more than 1.0, which a
// fixed-point target clamps to 1). [Burnout] A fourth with REFLECTION: a car's
// body and its reflection, the same triangles again blended over it by the
// alpha it wrote, drawn at once (gs_renderer.cpp's Reflects) - the second
// pass had to wait for the first, a hundred times a picture.
#ifdef SHADER_BLEND
#define SINGLE_OUTPUT
layout(set = 2, binding = 0) uniform sampler2D destination;
#endif
#ifdef REFLECTION
#define SINGLE_OUTPUT
layout(set = 2, binding = 0) uniform sampler2D reflection_image;
layout(set = 2, binding = 1) uniform usampler2D reflection_words;
layout(location = 4) in vec4 reflection_shade;
layout(location = 5) noperspective in vec3 reflection_coordinate;
#endif

#include "gs_depth.glsl"

layout(location = 0) in vec4 shade;
layout(location = 1) noperspective in vec3 coordinate;
layout(location = 2) noperspective in float fog;
layout(location = 3) flat in vec4 range;   // a sprite's S, T at its first and last pixels (gs.vert)

layout(set = 0, binding = 0) uniform sampler2D texture_image;
// The same image's texels as 32-bit words (R in bits 0-7, A in 24-31): the
// four texels a bilinear sample mixes in one gather - one read of the
// texture rather than four (Sample).
layout(set = 0, binding = 1) uniform usampler2D texture_words;
// The GPU's CLUT (decode.comp's), 256 entries as the GS expands them: a target
// read as PSMT8H (tex_format 4) indexes it by its alpha byte.
layout(std430, set = 1, binding = 0) readonly buffer Clut { uint clut[256]; };

layout(push_constant) uniform Params {
    layout(offset = 16) uint textured;
    uint tfx;           // 0 MODULATE, 1 DECAL, 2 HIGHLIGHT, 3 HIGHLIGHT2
    uint tcc;           // the texel's alpha counts
    uint atst;          // 0 NEVER, 1 ALWAYS, 2 LESS, 3 LEQUAL, 4 EQUAL, 5 GEQUAL, 6 GREATER, 7 NOTEQUAL
    uint aref;          // (REFLECTION: the reflection's TEX0 size, width in bits 0-15, height 16-31)
    uint fix_factor;    // blend with FIX rather than the source alpha
    uint fix;
    uint afail;         // which pixels this pass draws: 0 passing, 1 failing, 2 all
    uint fogcol;        // FOGCOL, R G B in bytes 0-2; bit 24: fog
    uint pabe;          // which pixels this pass draws: 0 all, 1 As >= 0x80, 2 As < 0x80
    uint bilinear;      // bit 0: the four texels around, else the nearest; bits 1 and on: Mip
    uint wms, wmt;      // CLAMP: 0 REPEAT, 1 CLAMP, 2 REGION_CLAMP, 3 REGION_REPEAT
    uint minu, maxu, minv, maxv;
    uint tw, th;        // TEX0's size (0: the image's own)
    uint tex_format;    // a target read as 0 32-bit, 1 24-bit, 2 16-bit texels, 4 PSMT8H through the CLUT;
                        // bit 8: Replaced, its levels - 1 in bits 9-11
    uint texa;          // TEXA: TA0 in bits 0-7, TA1 8-15, AEM 16
    uint image_size;    // the bound image's size in its pixels, width in bits 0-15, height 16-31 - not
                        // asked of the image (textureSize: a sampler's message per pixel on some GPUs)
    uint logic;         // FBMSK masking part of a channel: 1 the AND pass, 2 the OR pass, 0 neither
    uint keep;          // ...the bits FBMSK keeps, RGBA bytes as the target holds them (REFLECTION: its image's size)
    uint scale;         // a target drawn larger (the internal resolution): its pixels to a GS texel
    uint blend_ops;     // bits 0-7, SHADER_BLEND: ALPHA's A, B, C, D, two bits each; 8-15: Snap's scale;
                        // 16: a 16-bit target (five bits a channel stored); 17-18: its blend made
                        // by the blender (gs_renderer.cpp's Blender16): 1 S written, 2 added, 3 taken away;
                        // 19: Reduces; 20-21: CutLikeGs
    uvec2 dimx;         // [Burnout] the dithering matrix (Dither), the target's scale in bits 7, 11 and 15 of x
} p;

// What a draw may use, from its parameters (gs_renderer.cpp's Features): a
// pipeline made for a kind of draw leaves out the rest - the same results,
// the work and registers of what it never does gone (an integrated GPU's
// time at 2x was this shader's: the whole of it, everything a draw might
// do, for every pixel). Everything by default: the shader as it is.
layout(constant_id = 0) const uint kFeatures = 0xFFFFFFFFu;
const uint kTextured = 1u, kDither = 2u, kMip = 4u, kLinear = 8u, kExpand = 16u, kFine = 32u, kSnap = 64u,
           kFog = 128u, kAlphaTest = 256u, kPabe = 512u, kLogic = 1024u, kSixteen = 2048u, kReplaced = 4096u;
bool Has(uint feature) { return (kFeatures & feature) != 0u; }
const float kEdge = 1.0 / 16384.0;       // Sample's nudge past a texel's edge

float Ta0() { return float(p.texa & 255u); }
float Ta1() { return float((p.texa >> 8) & 255u); }
bool Aem() { return ((p.texa >> 16) & 1u) != 0u; }
ivec2 ImageSize() { return ivec2(int(p.image_size & 0xFFFFu), int(p.image_size >> 16)); }

// A target drawn larger: its pixels to a GS texel (1 where none can be).
uint Scale() { return Has(kFine) ? p.scale : 1u; }

// A texel coordinate wrapped as CLAMP says, as the software GS's Wrap. A
// target drawn larger (Fine) is addressed in its own pixels: its size and a
// region's bounds scaled; REGION_REPEAT's masks do not scale (Texel takes
// those in GS texels).
int Wrap(int i, int size, uint mode, uint lo, uint hi, int k) {
    // (A power of two - TEX0's sizes are, and a target drawn at 2x or 4x -
    // wraps by its mask, the same for negative i: two integer divisions a
    // call otherwise, four calls a bilinear pixel.)
    if (mode == 0u) return k == 1 || (size & (size - 1)) == 0 ? (i & (size - 1)) : ((i % size) + size) % size;
    if (mode == 1u) return clamp(i, 0, size - 1);
    if (mode == 2u) return clamp(i, int(lo) * k, int(hi) * k + k - 1);
    return (i & int(lo)) | int(hi);
}

// [Burnout] GsDrawState::reduces: this pixel, and the texels, as the PS2's own resolution has them.
bool Reduces() { return Has(kFine) && ((p.blend_ops >> 19) & 1u) != 0u; }

// Whether the texture is a target drawn larger, addressed in its own pixels.
bool Fine() { return Scale() > 1u && p.wms != 3u && p.wmt != 3u && !Reduces(); }

ivec2 TextureSize() {
    return p.tw != 0u ? ivec2(int(p.tw), int(p.th)) : ImageSize();
}

// A texel as the GS expands it: TEXA's alpha for 24- and 16-bit texels, a
// target read as PSMT8H through the CLUT.
vec4 Expand(vec4 t) {
    if (!Has(kExpand)) return t;
    if (p.tex_format == 4u) {                       // PSMT8H: the alpha byte indexes the CLUT
        const uint c = clut[uint(t.a) & 255u];
        return vec4(float(c & 255u), float((c >> 8) & 255u), float((c >> 16) & 255u), float(c >> 24));
    }
    bool black = t.r + t.g + t.b == 0.0;
    if (p.tex_format == 1u) {                       // 24-bit: TEXA's alpha
        t.a = (Aem() && black) ? 0.0 : Ta0();
    } else if (p.tex_format == 2u) {                // 16-bit: 5 bits a channel, alpha by its bit
        bool bit = t.a >= 128.0;
        t.rgb = floor(t.rgb / 8.0) * 8.0;
        black = t.r + t.g + t.b == 0.0;
        t.a = bit ? Ta1() : ((Aem() && black) ? 0.0 : Ta0());
    }
    return t;
}

vec4 Fetch(ivec2 at) { return Expand(floor(texelFetch(texture_image, at, 0) * 255.0 + 0.5)); }
vec4 Unpack(uint w) { return Expand(vec4(float(w & 255u), float((w >> 8) & 255u), float((w >> 16) & 255u), float(w >> 24))); }

vec4 Texel(int u, int v) {
    const int k = Fine() ? int(Scale()) : 1;
    ivec2 size = TextureSize() * k;
    ivec2 at = ivec2(Wrap(u, size.x, p.wms, p.minu, p.maxu, k), Wrap(v, size.y, p.wmt, p.minv, p.maxv, k));
    if (k == 1) at &= 2047;
    // A target drawn larger with REGION_REPEAT (or Reduces): the GS texel, and
    // the middle of its square.
    if (k == 1 && Scale() > 1u) at = at * int(Scale()) + int(Scale() / 2u);
    // A target may be smaller than TEX0 says: what lies beyond is not drawn here.
    at = min(at, ImageSize() - 1);
    return Fetch(at);
}

// A texel of mipmap level n (n > 0: a texture from memory, never a target):
// TW-n by TH-n, below the levels before it at the image's left edge
// (gs_renderer.cpp's TextureFromMemory), a region's bounds shifted as its
// coordinates are.
vec4 Texel(int u, int v, int n) {
    if (n == 0) return Texel(u, v);
    const ivec2 size = max(TextureSize() >> n, ivec2(1));
    ivec2 at = ivec2(Wrap(u, size.x, p.wms, p.minu >> n, p.maxu >> n, 1),
                     Wrap(v, size.y, p.wmt, p.minv >> n, p.maxv >> n, 1));
    at = clamp(at, ivec2(0), size - 1);
    for (int i = 0; i < n; ++i) at.y += max(TextureSize().y >> i, 1);
    return Fetch(at);
}

// Texel's addresses for the four texels around (u0, v0) in level n, worked
// out together (x0, x1, y0, y1): a bilinear sample otherwise repeats the
// size, wrap and mip work four times. The same texels as Texel's.
ivec4 Neighbours(ivec2 i0, int n) {
    const int k = n == 0 && Fine() ? int(Scale()) : 1;
    const ivec2 size = n == 0 ? TextureSize() * k : max(TextureSize() >> n, ivec2(1));
    ivec2 a = ivec2(Wrap(i0.x, size.x, p.wms, p.minu >> n, p.maxu >> n, k),
                    Wrap(i0.y, size.y, p.wmt, p.minv >> n, p.maxv >> n, k));
    ivec2 b = ivec2(Wrap(i0.x + 1, size.x, p.wms, p.minu >> n, p.maxu >> n, k),
                    Wrap(i0.y + 1, size.y, p.wmt, p.minv >> n, p.maxv >> n, k));
    if (n == 0) {
        if (k == 1) { a &= 2047; b &= 2047; }
        if (k == 1 && Scale() > 1u) { a = a * int(Scale()) + int(Scale() / 2u); b = b * int(Scale()) + int(Scale() / 2u); }
        a = min(a, ImageSize() - 1);
        b = min(b, ImageSize() - 1);
    } else {
        a = clamp(a, ivec2(0), size - 1);
        b = clamp(b, ivec2(0), size - 1);
        int offset = 0;
        for (int i = 0; i < n; ++i) offset += max(TextureSize().y >> i, 1);
        a.y += offset;
        b.y += offset;
    }
    return ivec4(a.x, b.x, a.y, b.y);
}

// The texel at (u, v) in level 0's texels, in level n: the nearest, or the
// four around (u - 0.5, v - 0.5) mixed per channel as the GS mixes them: in
// sixteenths (its coordinates' 4 fractional bits), each step truncated - a
// game that filters its last frame back in relies on the loss (the software
// GS's Texel).
vec4 Sample(vec2 uv, int n, bool linear) {
    if (Fine()) uv *= float(Scale());               // in the target's own pixels
    uv /= float(1 << n);
    // A coordinate the GS has on a texel's edge (its fixed point: sprites'
    // texels one to a pixel) comes out of the GPU's interpolation a hair to
    // either side, as the GPU rounds: nudged on (kEdge: about a float's
    // last bit at a coordinate of 1024 - larger nudges took coordinates
    // genuinely just short of an edge over it too), every GPU takes the same
    // texel.
    if (!linear) return Texel(int(floor(uv.x + kEdge)), int(floor(uv.y + kEdge)), n);
    const ivec2 xy = ivec2(floor((uv - 0.5) * 16.0 + kEdge * 16.0));
    const ivec2 i0 = xy >> 4;
    const vec4 f = vec4(xy & 15, 0, 0);
    const ivec4 at = Neighbours(i0, n);
    vec4 c00, c10, c01, c11;
    if (at.y == at.x + 1 && at.w == at.z + 1) {
        // Side by side in the image (almost always - not where a wrap or a
        // clamp parts them): gathered at the corner they share.
        const uvec4 w = textureGather(texture_words, vec2(at.yw) / vec2(ImageSize()), 0);
        c01 = Unpack(w.x);
        c11 = Unpack(w.y);
        c10 = Unpack(w.z);
        c00 = Unpack(w.w);
    } else {
        c00 = Fetch(at.xz);
        c10 = Fetch(at.yz);
        c01 = Fetch(at.xw);
        c11 = Fetch(at.yw);
    }
    const vec4 top = c00 + floor((c10 - c00) * f.x / 16.0), bottom = c01 + floor((c11 - c01) * f.x / 16.0);
    return top + floor((bottom - top) * f.y / 16.0);
}

// TEX1's mipmapping (GsDrawState::mip, in p.bilinear): the GS's LOD from the
// pixel's Q - (log2(1/|Q|) << L) + K, or K alone (LCM) - magnifies (MMAG,
// level 0) up to 0, else minifies by MMIN: 2 and 4 the nearest level, 3 and 5
// the two around mixed; 4 and 5 bilinear within a level. The GS's own
// selection, not the GPU's: the levels it picks at any internal resolution
// (the software GS's ChooseLevel).
// (Each level's Sample called from one place, a loop of one level or two: a
// driver's compiler inlines every call whole, and five calls here - twenty-
// five in the whole shader, with the paint's four taps - took a cold NVIDIA
// driver half a minute for that pipeline.)
vec4 Sample(vec2 uv) {
    const uint m = p.bilinear;
    int n = 0, levels = 1;
    float f = 0.0;
    bool linear;
    if (!Has(kMip) || (m & 2u) == 0u) {
        linear = Has(kLinear) && (m & 1u) != 0u;
    } else {
        const int mxl = int((m >> 2) & 7u);
        const uint mmin = (m >> 5) & 7u;
        float lod = float(int(m << 4) >> 20) / 16.0;    // K, 4 fractional bits
        const float q = coordinate.z != 0.0 ? abs(coordinate.z) : 1.0;     // as the software GS's
        if (((m >> 9) & 1u) == 0u) lod += -log2(q) * float(1u << ((m >> 10) & 3u));
        if (lod <= 0.0) {
            linear = ((m >> 8) & 1u) != 0u;
        } else {
            linear = mmin == 4u || mmin == 5u;
            if (mmin == 2u || mmin == 4u) {
                n = int(min(floor(lod + 0.5), float(mxl)));
            } else {
                lod = min(lod, float(mxl));
                n = int(floor(lod));
                f = lod - float(n);
                if (n < mxl && f != 0.0) levels = 2;
            }
        }
    }
    vec4 c0 = vec4(0.0), c1 = vec4(0.0);
    [[dont_unroll]] for (int i = 0; i < levels; ++i) {
        const vec4 c = Sample(uv, n + i, linear);
        if (i == 0) c0 = c;
        else c1 = c;
    }
    return levels == 1 ? c0 : floor(c0 + (c1 - c0) * f + 0.5);
}

// [Burnout] A texture pack's image, of any size, where the texture is: (u, v), its wrapping and its regions in the
// texture's own texels, `across` and `down` the way to the next pixels there. Filtered by the GPU: the level by the
// pixel's own size (not the GS's, made for another picture), at an angle along both ways where it repeats, within
// half a pixel of its bounds where it does not; the nearest pixel where the GS takes the nearest texel.
bool IsReplaced() { return Has(kReplaced) && (p.tex_format >> 8) != 0u; }
vec4 Replaced(vec2 uv, vec2 across, vec2 down) {
    const vec2 size = vec2(TextureSize()), fine = vec2(ImageSize()) / size;     // (the image's pixels to a texel)
    const bool linear = (p.bilinear & 1u) != 0u;
    if (linear && p.wms == 0u && p.wmt == 0u)
        return floor(textureGrad(texture_image, uv / size, across / size, down / size) * 255.0 + 0.5);
    across *= fine;
    down *= fine;
    float level = clamp(0.5 * log2(max(dot(across, across), dot(down, down))), 0.0, float((p.tex_format >> 9) & 7u));
    if (!linear) level = floor(level + 0.5);
    const vec2 pixel = exp2(ceil(level)) / fine;        // the coarser level's, in texels
    if (!linear) uv = (floor(uv / pixel + kEdge) + 0.5) * pixel;
    const vec2 lo = vec2(p.wms == 2u ? float(p.minu) : 0.0, p.wmt == 2u ? float(p.minv) : 0.0);
    const vec2 hi = vec2(p.wms == 2u ? float(p.maxu + 1u) : size.x, p.wmt == 2u ? float(p.maxv + 1u) : size.y);
    const vec2 inside = clamp(uv, lo + 0.5 * pixel, max(hi - 0.5 * pixel, lo + 0.5 * pixel));
    if (p.wms != 0u) uv.x = inside.x;
    if (p.wmt != 0u) uv.y = inside.y;
    return floor(textureLod(texture_image, uv / size, level) * 255.0 + 0.5);
}

#ifdef SINGLE_OUTPUT
layout(location = 0) out vec4 colour;
#else
layout(location = 0, index = 0) out vec4 colour;
layout(location = 0, index = 1) out vec4 factor;
#endif

// [Burnout] The offset DTHE adds to a colour on its way into a 16-bit target (DIMX: -4 to 3, by the pixel's place
// in a 4 by 4 square of the GS's own pixels), before the cut to five bits.
float Dither() {
    if (!Has(kDither)) return 0.0;
    const int scale = int((p.dimx.x >> 7) & 1u | (p.dimx.x >> 10) & 2u | (p.dimx.x >> 13) & 4u);
    if (scale == 0) return 0.0;
    const ivec2 at = (ivec2(gl_FragCoord.xy) / scale) & 3;
    return float(bitfieldExtract(int(at.y < 2 ? p.dimx.x : p.dimx.y), ((at.y & 1) * 4 + at.x) * 4, 3));
}

#ifdef REFLECTION
// The reflection's colour: MODULATE by a target at the PS2's own resolution, bilinear, clamped - Sample, Neighbours
// and main for that one case.
vec4 Reflection() {
    const ivec2 size = ivec2(int(p.aref & 0xFFFFu), int(p.aref >> 16));
    const ivec2 image = ivec2(int(p.keep & 0xFFFFu), int(p.keep >> 16));
    const vec2 uv = reflection_coordinate.xy / reflection_coordinate.z * vec2(size);
    const ivec2 xy = ivec2(floor((uv - 0.5) * 16.0 + kEdge * 16.0));
    const vec4 f = vec4(xy & 15, 0, 0);
    const ivec2 a = min(clamp(xy >> 4, ivec2(0), size - 1), image - 1);
    const ivec2 b = min(clamp((xy >> 4) + 1, ivec2(0), size - 1), image - 1);
    vec4 c00, c10, c01, c11;
    if (b == a + 1) {
        const uvec4 w = textureGather(reflection_words, vec2(b) / vec2(image), 0);
        c01 = unpackUnorm4x8(w.x) * 255.0;
        c11 = unpackUnorm4x8(w.y) * 255.0;
        c10 = unpackUnorm4x8(w.z) * 255.0;
        c00 = unpackUnorm4x8(w.w) * 255.0;
    } else {
        c00 = texelFetch(reflection_image, a, 0) * 255.0;
        c10 = texelFetch(reflection_image, ivec2(b.x, a.y), 0) * 255.0;
        c01 = texelFetch(reflection_image, ivec2(a.x, b.y), 0) * 255.0;
        c11 = texelFetch(reflection_image, b, 0) * 255.0;
    }
    c00 = round(c00);
    c10 = round(c10);
    c01 = round(c01);
    c11 = round(c11);
    const vec4 top = c00 + floor((c10 - c00) * f.x / 16.0), bottom = c01 + floor((c11 - c01) * f.x / 16.0);
    const vec4 t = top + floor((bottom - top) * f.y / 16.0);
    return min(floor(t * round(reflection_shade * 255.0) / 128.0), vec4(255.0));
}
#endif

void main() {
    vec4 v = round(shade * 255.0);
    vec4 c = v;
    if (Has(kTextured) && p.textured != 0u) {
        vec2 uv = coordinate.xy / coordinate.z * vec2(TextureSize());
        if (Reduces()) {
            // Where the GS samples its pixel that this one is part of (the vertices are half a pixel off for it:
            // DrawTriangles).
            const vec2 to = floor(gl_FragCoord.xy / float(p.scale)) * float(p.scale) - gl_FragCoord.xy;
            uv += dFdx(uv) * to.x + dFdy(uv) * to.y;
        }
        // A sprite on a target drawn larger: sampled as finely as the target
        // is drawn, within the coordinates the GS reads at its first and last
        // pixels (gs_renderer.cpp's DrawTriangles: further, where it meets
        // another), and - REPEAT, the sprite within one copy of the texture -
        // not wrapping round to its far side (a tile's edge: seams).
        const vec2 across = dFdx(uv), down = dFdy(uv);
        const uint snap = (p.blend_ops >> 8) & 255u;
        if (Has(kSnap) && snap > 1u) {
            const vec2 size = vec2(TextureSize());
            const vec2 lo = min(range.xy, range.zw), hi = max(range.xy, range.zw);
            // [Burnout] The nearest texel: anywhere in the first and last ones the GS reads (a target drawn larger has
            // several pixels there: the first column of each strip took its neighbour's).
            // (A pack's image: as far as its outer pixels' middles, where the texel's own was.)
            const vec2 half_pixel = IsReplaced() ? min(0.5 * size / vec2(ImageSize()), vec2(0.5)) : vec2(0.5);
            uv = p.bilinear != 0u ? clamp(uv, lo * size - (0.5 - half_pixel), hi * size + (0.5 - half_pixel))
                                  : clamp(uv, floor(lo * size + kEdge), floor(hi * size + kEdge) + 0.99);
            const vec2 inset = p.bilinear != 0u ? half_pixel : vec2(0.001);
            if (p.wms == 0u && lo.x >= 0.0 && hi.x <= 1.0) uv.x = clamp(uv.x, inset.x, size.x - inset.x);
            if (p.wmt == 0u && lo.y >= 0.0 && hi.y <= 1.0) uv.y = clamp(uv.y, inset.y, size.y - inset.y);
        }
        const vec4 t = IsReplaced() ? Replaced(uv, across, down) : Sample(uv);
        vec3 product = floor(t.rgb * v.rgb / 128.0);
        if (p.tfx == 0u) {
            c.rgb = product;
            c.a = p.tcc != 0u ? floor(t.a * v.a / 128.0) : v.a;
        } else if (p.tfx == 1u) {
            c.rgb = t.rgb;
            c.a = p.tcc != 0u ? t.a : v.a;
        } else if (p.tfx == 2u) {
            c.rgb = product + v.a;
            c.a = p.tcc != 0u ? t.a + v.a : v.a;
        } else {
            c.rgb = product + v.a;
            c.a = p.tcc != 0u ? t.a : v.a;
        }
        c = min(c, vec4(255.0));
    }

    if (Has(kFog) && (p.fogcol >> 24) != 0u) {
        // Towards FOGCOL as F falls, colour only.
        float f = round(fog * 255.0);
        vec3 fc = vec3(float(p.fogcol & 0xFFu), float((p.fogcol >> 8) & 0xFFu), float((p.fogcol >> 16) & 0xFFu));
        c.rgb = floor((f * c.rgb + (255.0 - f) * fc) / 256.0);
    }

    // (Without kAlphaTest: the test ALWAYS, and no pass of failing pixels -
    // nothing discarded, as the GPU likes it: depth tested before shading.)
    if (Has(kAlphaTest)) {
        uint a = uint(c.a);
        bool pass = true;
        switch (p.atst) {
            case 0u: pass = false; break;
            case 2u: pass = a < p.aref; break;
            case 3u: pass = a <= p.aref; break;
            case 4u: pass = a == p.aref; break;
            case 5u: pass = a >= p.aref; break;
            case 6u: pass = a > p.aref; break;
            case 7u: pass = a != p.aref; break;
            default: break;
        }
        // The renderer draws AFAIL as passes: 0 keeps the passing pixels, 1 the
        // failing ones (with only what AFAIL writes), 2 all of them.
        if (p.afail == 0u && !pass) discard;
        if (p.afail == 1u && pass) discard;
    }
    if (Has(kPabe)) {
        if (p.pabe == 1u && c.a < 128.0) discard;
        if (p.pabe == 2u && c.a >= 128.0) discard;
    }

#ifdef REFLECTION
    // (Cs - Cd) * Ad + Cd over what the body writes, and the reflection's alpha.
    const vec4 over = Reflection();
    c = vec4(clamp(floor((over.rgb - c.rgb) * c.a / 128.0) + c.rgb, 0.0, 255.0), over.a);
#elif defined(SHADER_BLEND)
    // Cv = ((A - B) * C >> 7) + D, clamped (COLCLAMP), as the software GS.
    vec4 dst = round(texelFetch(destination, ivec2(gl_FragCoord.xy), 0) * 255.0);
    // (A 16-bit target's five bits: a sum the blender clamped at 255 is 248.)
    if (Has(kSixteen) && ((p.blend_ops >> 16) & 1u) != 0u) dst.rgb = floor(dst.rgb / 8.0) * 8.0;
    uint ops = p.blend_ops & 255u;
    vec3 op_a = (ops & 3u) == 0u ? c.rgb : (ops & 3u) == 1u ? dst.rgb : vec3(0.0);
    vec3 op_b = ((ops >> 2) & 3u) == 0u ? c.rgb : ((ops >> 2) & 3u) == 1u ? dst.rgb : vec3(0.0);
    float op_c = ((ops >> 4) & 3u) == 0u ? c.a : ((ops >> 4) & 3u) == 1u ? dst.a : float(p.fix);
    vec3 op_d = ((ops >> 6) & 3u) == 0u ? c.rgb : ((ops >> 6) & 3u) == 1u ? dst.rgb : vec3(0.0);
    c.rgb = clamp(floor((op_a - op_b) * op_c / 128.0) + op_d + Dither(), 0.0, 255.0);
#else
    // A 16-bit target's blend the blender makes (the renderer's Blender16):
    // here S, the blend with the target as 0 wherever it is an operand, cut
    // to five bits a channel - up when it is taken away - for the blender to
    // add to the target, or take away, by a factor of 1 (or written, 1).
    // Not PABE's pass of the pixels left unblended.
    const uint way = Has(kSixteen) && p.pabe != 2u ? (p.blend_ops >> 17) & 3u : 0u;
    if (way != 0u) {
        uint ops = p.blend_ops & 255u;
        vec3 op_a = (ops & 3u) == 0u ? c.rgb : vec3(0.0);
        vec3 op_b = ((ops >> 2) & 3u) == 0u ? c.rgb : vec3(0.0);
        float op_c = ((ops >> 4) & 3u) == 0u ? c.a : float(p.fix);
        vec3 op_d = ((ops >> 6) & 3u) == 0u ? c.rgb : vec3(0.0);
        vec3 s = floor((op_a - op_b) * op_c / 128.0) + op_d;
        c.rgb = way == 1u ? clamp(s + Dither(), 0.0, 255.0)
              : min(way == 3u ? ceil(-s / 8.0) * 8.0 : floor(s / 8.0) * 8.0, vec3(255.0));
    } else if (Has(kDither)) {
        c.rgb = clamp(c.rgb + Dither(), 0.0, 255.0);        // (not blended)
    }
    // [Burnout] The blender's rounding made the GS's cut: just under half a step off its sum (gs_renderer.cpp's
    // CutLikeGs; less than half by what a half-precision blender loses, so that a whole result stays).
    const uint cut = (p.blend_ops >> 20) & 3u;
    if (cut != 0u) {
        const float by = cut == 2u ? 128.0 : p.fix_factor != 0u ? float(p.fix) : c.a;
        if (by > 0.0) c.rgb = max(c.rgb - 0.44 * 128.0 / by, 0.0);
    }
#endif
    // A 16-bit target keeps the top five bits of each colour byte.
    if (Has(kSixteen) && ((p.blend_ops >> 16) & 1u) != 0u) c.rgb = floor(c.rgb / 8.0) * 8.0;
    colour = c / 255.0;
#ifdef SHADER_BLEND
    // What FBMSK keeps, from the target (a channel masked in part, on a GPU
    // without logic ops: gs_renderer.cpp's MaskedInShader). Nothing where no
    // channel is: a channel kept whole isn't written, one written whole keeps
    // no bit.
    if (p.logic == 0u && p.keep != 0u)
        colour = unpackUnorm4x8((packUnorm4x8(dst / 255.0) & p.keep) | (packUnorm4x8(colour) & ~p.keep));
#endif
    // A partly masked channel: the target ANDed with what FBMSK keeps, then
    // ORed with the rest of the source's bits (the pipelines' logic ops).
    if (Has(kLogic)) {
        if (p.logic == 1u) colour = unpackUnorm4x8(p.keep);
        if (p.logic == 2u) colour = unpackUnorm4x8(packUnorm4x8(c / 255.0) & ~p.keep);
    }
#ifndef SINGLE_OUTPUT
    float k = p.fix_factor != 0u ? float(p.fix) : c.a;
    factor = vec4(way != 0u ? 1.0 : k / 128.0);
#endif
}
