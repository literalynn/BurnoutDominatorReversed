#ifndef PS2_VU1_NATIVE_OPS_H
#define PS2_VU1_NATIVE_OPS_H

// The VU arithmetic of the native VU1 programs (ps2_vu1_native.h) on host SSE registers, which
// needs SSE4.1 and FMA3. GCC and Clang compile the translations for them and nothing else, so
// the rest of the runtime keeps its floating point; ps2_vu1_native.cpp, compiled without them,
// defines the out-of-line ops. Only always-inline functions and intrinsics here: an inline
// function a translation instantiates is compiled for FMA3, and the linker may keep that copy
// for every file (hence no std::signbit or std::fabs).

#include "runtime/ps2_vu1_native.h"

#if PS2_VU_NATIVE_AVAILABLE
#include <immintrin.h>

#if defined(_MSC_VER)
#define PS2_VU_NATIVE_INLINE __forceinline
#else
#define PS2_VU_NATIVE_INLINE inline __attribute__((always_inline))
#endif

namespace ps2_vu_native
{
// VU arithmetic as the interpreter does it (ps2_vu1_upper_engine.h). Rounding toward zero,
// denormal operands read as zero and results below FLT_MIN flushed to zero come from the MXCSR
// run() sets. The operands of the arithmetic below never have exponent 255: rounding toward
// zero does not overflow finite operands to infinity, so only a value that comes from elsewhere
// (memory, an integer, the start) can, and the translator reads those through finite().
namespace ops
{
using V = __m128;

PS2_VU_NATIVE_INLINE V bits(uint32_t value) { return _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(value))); }
// A value the compiler cannot see: with VF0 or an I immediate known, it folds x + 0 or x * 1
// into x, whatever the floating-point model, where the VU reads a denormal x as zero.
PS2_VU_NATIVE_INLINE V opaque(V value)
{
#if defined(__clang__) || defined(__GNUC__)
    __asm__("" : "+x"(value));
    return value;
#else
    alignas(16) uint32_t lanes[4];
    _mm_store_si128(reinterpret_cast<__m128i *>(lanes), _mm_castps_si128(value));
    volatile uint32_t slot[4] = {lanes[0], lanes[1], lanes[2], lanes[3]};
    return _mm_castsi128_ps(_mm_setr_epi32(static_cast<int>(slot[0]), static_cast<int>(slot[1]), static_cast<int>(slot[2]),
                                           static_cast<int>(slot[3])));
#endif
}
PS2_VU_NATIVE_INLINE V splat(float value) { return _mm_set1_ps(value); }
PS2_VU_NATIVE_INLINE V load(const float *lanes) { return _mm_loadu_ps(lanes); }
PS2_VU_NATIVE_INLINE void store(float *lanes, V value) { _mm_storeu_ps(lanes, value); }

// VU dest masks have x in bit 3; SSE blends have x in bit 0.
PS2_VU_NATIVE_INLINE constexpr int sseMask(int dest) { return ((dest >> 3) & 1) | ((dest >> 1) & 2) | ((dest << 1) & 4) | ((dest << 3) & 8); }
template <int Dest>
PS2_VU_NATIVE_INLINE V blend(V old, V value)
{
    if constexpr (Dest == 15)
        return value;
    else if constexpr (Dest == 0)
        return old;
    else
    {
        constexpr int mask = sseMask(Dest); // an immediate for GCC's -O0 macro too
        return _mm_blend_ps(old, value, mask);
    }
}
template <int Lane>
PS2_VU_NATIVE_INLINE V bc(V value) { return _mm_shuffle_ps(value, value, Lane * 0x55); }
template <int Lane>
PS2_VU_NATIVE_INLINE float lane(V value) { return _mm_cvtss_f32(bc<Lane>(value)); }
template <int Lane>
PS2_VU_NATIVE_INLINE uint32_t laneBits(V value) { return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_castps_si128(bc<Lane>(value)))); }

// What arithmetic reads: exponent 255 as FLT_MAX with the value's sign. The signed minimum brings
// down the positive ones, the unsigned one the negative ones.
PS2_VU_NATIVE_INLINE V finite(V value)
{
    const __m128i positive = _mm_min_epi32(_mm_castps_si128(value), _mm_set1_epi32(0x7F7FFFFF));
    return _mm_castsi128_ps(_mm_min_epu32(positive, _mm_set1_epi32(static_cast<int>(0xFF7FFFFFu))));
}
// normalizeOperand: finite(), and denormals as zeros.
PS2_VU_NATIVE_INLINE V normalize(V value)
{
    const __m128i raw = _mm_castps_si128(value);
    const __m128i exponent = _mm_and_si128(raw, _mm_set1_epi32(0x7F800000));
    const __m128i sign = _mm_and_si128(raw, _mm_set1_epi32(INT32_MIN));
    const __m128i zero = _mm_cmpeq_epi32(exponent, _mm_setzero_si128());
    const __m128i huge = _mm_cmpeq_epi32(exponent, _mm_set1_epi32(0x7F800000));
    __m128i result = _mm_blendv_epi8(raw, sign, zero);
    result = _mm_blendv_epi8(result, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF)), huge);
    return _mm_castsi128_ps(result);
}
PS2_VU_NATIVE_INLINE V add(V a, V b) { return _mm_add_ps(a, b); }
PS2_VU_NATIVE_INLINE V sub(V a, V b) { return _mm_sub_ps(a, b); }
PS2_VU_NATIVE_INLINE V mul(V a, V b) { return _mm_mul_ps(a, b); }

// acc + a * b (or acc - a * b) rounded once, as the interpreter's fused product sum. Where the
// interpreter takes the exact value's sign instead (an exact value of zero, below FLT_MIN or
// above FLT_MAX), rounding toward zero and flushing give the same zero or FLT_MAX.
PS2_VU_NATIVE_INLINE V madd(V acc, V a, V b) { return _mm_fmadd_ps(a, b, acc); }
PS2_VU_NATIVE_INLINE V msub(V acc, V a, V b) { return _mm_fnmadd_ps(a, b, acc); }
// OPMULA and OPMSUB pair fs.yzx with ft.zxy; w is zero.
PS2_VU_NATIVE_INLINE V outerLeft(V a) { return _mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 0, 2, 1)); }
PS2_VU_NATIVE_INLINE V outerRight(V b) { return _mm_shuffle_ps(b, b, _MM_SHUFFLE(3, 1, 0, 2)); }

// MAX and MINI order the raw bit patterns as sign and magnitude.
PS2_VU_NATIVE_INLINE __m128i ordered(V value)
{
    const __m128i raw = _mm_castps_si128(value);
    return _mm_xor_si128(raw, _mm_srli_epi32(_mm_srai_epi32(raw, 31), 1));
}
PS2_VU_NATIVE_INLINE V max(V a, V b) { return _mm_blendv_ps(a, b, _mm_castsi128_ps(_mm_cmpgt_epi32(ordered(b), ordered(a)))); }
PS2_VU_NATIVE_INLINE V min(V a, V b) { return _mm_blendv_ps(a, b, _mm_castsi128_ps(_mm_cmplt_epi32(ordered(b), ordered(a)))); }

PS2_VU_NATIVE_INLINE V abs(V a) { return _mm_and_ps(a, bits(0x7FFFFFFFu)); }

template <int Shift>
PS2_VU_NATIVE_INLINE V itof(V a)
{
    const V value = _mm_cvtepi32_ps(_mm_castps_si128(a));
    if constexpr (Shift == 0)
        return value;
    else
        return _mm_mul_ps(value, _mm_set1_ps(1.0f / static_cast<float>(1 << Shift)));
}
// Truncates, saturating at INT32_MAX and INT32_MIN; exponent 255 is a large value of its sign.
template <int Shift>
PS2_VU_NATIVE_INLINE V ftoi(V a)
{
    const V scaled = Shift == 0 ? a : _mm_mul_ps(a, _mm_set1_ps(static_cast<float>(1 << Shift)));
    const __m128i value = _mm_cvttps_epi32(scaled);
    const __m128i positiveOverflow = _mm_andnot_si128(_mm_srai_epi32(_mm_castps_si128(a), 31), _mm_cmpeq_epi32(value, _mm_set1_epi32(INT32_MIN)));
    return _mm_castsi128_ps(_mm_xor_si128(value, positiveOverflow));
}

// CLIP: +x, -x, +y, -y, +z, -z beyond |w|, as six bits. A w with exponent 0 reads as 0x007FFFFF.
PS2_VU_NATIVE_INLINE uint32_t clip(V fs, V ft)
{
    const __m128i raw = _mm_castps_si128(fs);
    const __m128i bound = _mm_max_epi32(_mm_castps_si128(abs(bc<3>(ft))), _mm_set1_epi32(0x007FFFFF));
    const __m128i positive = _mm_cmpgt_epi32(raw, bound);
    const __m128i negative = _mm_cmpgt_epi32(_mm_xor_si128(raw, _mm_set1_epi32(INT32_MIN)), bound);
    const __m128i pairs = _mm_packs_epi32(_mm_unpacklo_epi32(positive, negative), _mm_unpackhi_epi32(positive, negative));
    return static_cast<uint32_t>(_mm_movemask_epi8(_mm_packs_epi16(pairs, _mm_setzero_si128()))) & 0x3Fu;
}

// Q and P as the interpreter computes them (ps2_vu1_lower.inl): a zero divisor gives FLT_MAX with
// the quotient's sign. The operands of Q are finite, like the arithmetic's; P's are any value.
PS2_VU_NATIVE_INLINE float operand(float value) { return _mm_cvtss_f32(normalize(_mm_set_ss(value))); }
PS2_VU_NATIVE_INLINE float root(float value) { return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value))); }
PS2_VU_NATIVE_INLINE bool negative(float value) { return (_mm_movemask_ps(_mm_set_ss(value)) & 1) != 0; }
PS2_VU_NATIVE_INLINE float magnitude(float value) { return _mm_cvtss_f32(abs(_mm_set_ss(value))); }

PS2_VU_NATIVE_INLINE float div(float numerator, float denominator)
{
    if (denominator == 0.0f)
        return (negative(numerator) != negative(denominator)) ? -3.40282347e+38f : 3.40282347e+38f;
    return numerator / denominator;
}

PS2_VU_NATIVE_INLINE float sqrtQ(float value) { return root(magnitude(value)); }

PS2_VU_NATIVE_INLINE float rsqrtQ(float numerator, float radicand)
{
    const float denominator = root(magnitude(radicand));
    if (denominator == 0.0f)
        return negative(numerator) ? -3.40282347e+38f : 3.40282347e+38f;
    return numerator / denominator;
}

PS2_VU_NATIVE_INLINE float esqrt(float value)
{
    value = operand(value);
    return value >= 0.0f ? root(value) : value;
}

PS2_VU_NATIVE_INLINE float ersqrt(float value)
{
    value = operand(value);
    if (value < 0.0f)
        return value;
    const float r = root(value);
    return r != 0.0f ? 1.0f / r : r;
}

PS2_VU_NATIVE_INLINE float ercpr(float value)
{
    value = operand(value);
    return value != 0.0f ? 1.0f / value : value;
}

// MAC flags, for the lanes in Dest: zero in bits 0-3, sign in 4-7, underflow in 8-11, overflow
// in 12-15, lane x highest in each group. A result in the normal range has only its sign, as
// in the interpreter's fast path; other lanes take their flags from the exact value (acc is
// unused by ADD, SUB and MUL).
enum class Arith
{
    Add,
    Sub,
    Mul,
    MAdd,
    MSub
};
template <Arith Op>
uint32_t exactFlags(V acc, V a, V b, int dest);
template <Arith Op, int Dest>
PS2_VU_NATIVE_INLINE uint32_t flags(V acc, V a, V b, V result)
{
    const __m128i raw = _mm_castps_si128(result);
    __m128i normal;
    if constexpr (Op == Arith::MAdd || Op == Arith::MSub)
    {
        // The product sum's test: an exponent from 2 to 253 is where the exact value is too.
        const __m128i exponent = _mm_and_si128(_mm_srli_epi32(raw, 23), _mm_set1_epi32(0xFF));
        normal = _mm_and_si128(_mm_cmpgt_epi32(exponent, _mm_set1_epi32(1)), _mm_cmplt_epi32(exponent, _mm_set1_epi32(254)));
    }
    else
    {
        const __m128i magnitude = _mm_and_si128(raw, _mm_set1_epi32(0x7FFFFFFF));
        normal = _mm_and_si128(_mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x007FFFFF)), _mm_cmplt_epi32(magnitude, _mm_set1_epi32(0x7F7FFFFF)));
    }
    if ((~_mm_movemask_ps(_mm_castsi128_ps(normal)) & sseMask(Dest)) != 0)
        return exactFlags<Op>(acc, a, b, Dest);
    const int signs = _mm_movemask_ps(result) & sseMask(Dest); // SSE bit 0 is x
    return static_cast<uint32_t>(((signs & 1) << 3 | (signs & 2) << 1 | (signs & 4) >> 1 | (signs & 8) >> 3) << 4);
}

// VU data memory: qword addresses wrap at Words + 1 qwords, 16 KiB on VU1, 4 KiB (0xFF) on VU0.
template <int Words = 0x3FF>
PS2_VU_NATIVE_INLINE V lq(const uint8_t *data, int32_t address) { return _mm_loadu_ps(reinterpret_cast<const float *>(data + (address & Words) * 16)); }
template <int Dest, int Words = 0x3FF>
PS2_VU_NATIVE_INLINE void sq(uint8_t *data, int32_t address, V value)
{
    float *target = reinterpret_cast<float *>(data + (address & Words) * 16);
    _mm_storeu_ps(target, blend<Dest>(_mm_loadu_ps(target), value));
}
template <int Words = 0x3FF>
PS2_VU_NATIVE_INLINE int32_t ilw(const uint8_t *data, int32_t address, int component)
{
    uint32_t word;
    std::memcpy(&word, data + (address & Words) * 16 + component * 4, sizeof(word));
    return static_cast<int16_t>(word & 0xFFFFu);
}
template <int Dest, int Words = 0x3FF>
PS2_VU_NATIVE_INLINE void isw(uint8_t *data, int32_t address, int32_t value)
{
    sq<Dest, Words>(data, address, bits(static_cast<uint16_t>(value)));
}
PS2_VU_NATIVE_INLINE int32_t vi16(int32_t value) { return static_cast<int16_t>(value); }

// Sends the packet at once and returns the cycle PATH1 is free again, for an XGKICK issued at
// cycle: the microcode copies it progressively, which reads the same bytes unless the program
// stores into a packet while it is sent (a double-buffered program does not).
uint64_t xgkick(Context &context, int32_t qwordAddress, uint64_t cycle);
// A JR to an address no BAL linked, which the translator rules out.
void unexpectedJump(Context &context, uint32_t address);
} // namespace ops
} // namespace ps2_vu_native
#endif

#endif
