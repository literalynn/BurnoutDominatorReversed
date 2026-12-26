#ifndef PS2_RUNTIME_MACROS_H
#define PS2_RUNTIME_MACROS_H
#include <cstdint>
#include <cmath>
#include <cstring>
#include <bit>
#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(USE_SSE2NEON)
#include "sse2neon.h"
#else
#include <immintrin.h> // For SSE/AVX intrinsics
#endif

#include "ps2_runtime.h"
#include "ps2_float.h"

static inline int32_t Ps2ExtractEpi32(__m128i v, int index)
{
    switch (index & 3)
    {
    case 0:
        return _mm_extract_epi32(v, 0);
    case 1:
        return _mm_extract_epi32(v, 1);
    case 2:
        return _mm_extract_epi32(v, 2);
    default:
        return _mm_extract_epi32(v, 3);
    }
}

static inline int64_t Ps2ExtractEpi64(__m128i v, int index)
{
    if ((index & 1) == 0)
    {
        return _mm_cvtsi128_si64(v);
    }
    else
    {
        return _mm_extract_epi64(v, 1);
    }
}

static inline uint32_t ps2_clz32(uint32_t x)
{
    return static_cast<uint32_t>(std::countl_zero(x));
}

static inline uint64_t Ps2HiLoToU64(uint64_t hi, uint64_t lo)
{
    return ((hi & 0xFFFFFFFFull) << 32) | (lo & 0xFFFFFFFFull);
}

static inline uint64_t Ps2SignExt32ToU64(uint32_t v)
{
    return (uint64_t)(int64_t)(int32_t)v;
}

// PLZCW: Count leading bits that match the sign bit, minus 1.
// For positive values: count leading zeros minus 1 (excludes sign bit).
// For negative values: count leading ones minus 1 (excludes sign bit).
// Special cases: 0x00000000 -> 31, 0xFFFFFFFF -> 31.
static inline uint32_t ps2_plzcw32(uint32_t x)
{
    if (x == 0 || x == 0xFFFFFFFF)
        return 31;
    if (x & 0x80000000u)
        x = ~x; // If sign bit set, invert to count leading ones as zeros
    return static_cast<uint32_t>(std::countl_zero(x)) - 1;
}

#define PS2_BLENDV_PS(a, b, mask) _mm_blendv_ps((a), (b), (mask))
#define PS2_MIN_EPI32(a, b) _mm_min_epi32((a), (b))
#define PS2_MAX_EPI32(a, b) _mm_max_epi32((a), (b))
#define PS2_SHUFFLE_EPI8(v, mask) _mm_shuffle_epi8((v), (mask))

#define PS2_EXTRACT_EPI32(v, i) Ps2ExtractEpi32((v), (i))
#define PS2_EXTRACT_EPI64(v, i) Ps2ExtractEpi64((v), (i))

#define PS2_EXTRACT_EPI32_0(v) Ps2ExtractEpi32((v), 0)
#define PS2_EXTRACT_EPI32_1(v) Ps2ExtractEpi32((v), 1)
#define PS2_EXTRACT_EPI32_2(v) Ps2ExtractEpi32((v), 2)
#define PS2_EXTRACT_EPI32_3(v) Ps2ExtractEpi32((v), 3)

#define PS2_EXTRACT_EPI64_0(v) Ps2ExtractEpi64((v), 0)
#define PS2_EXTRACT_EPI64_1(v) Ps2ExtractEpi64((v), 1)

// Basic MIPS arithmetic operations
#define ADD32(a, b) ((uint32_t)((a) + (b)))
#define ADD32_OV(rs, rt, result32, overflow)              \
    do                                                    \
    {                                                     \
        int32_t _a = (int32_t)(rs);                       \
        int32_t _b = (int32_t)(rt);                       \
        int32_t _r = _a + _b;                             \
        overflow = (((_a ^ _b) >= 0) && ((_a ^ _r) < 0)); \
        result32 = (uint32_t)_r;                          \
    } while (0);
#define SUB32(a, b) ((uint32_t)((a) - (b)))
#define SUB32_OV(rs, rt, result32, overflow)             \
    do                                                   \
    {                                                    \
        int32_t _a = (int32_t)(rs);                      \
        int32_t _b = (int32_t)(rt);                      \
        int32_t _r = _a - _b;                            \
        overflow = (((_a ^ _b) < 0) && ((_a ^ _r) < 0)); \
        result32 = (uint32_t)_r;                         \
    } while (0);
#define MUL32(a, b) ((uint32_t)((a) * (b)))
#define DIV32(a, b) ((uint32_t)((a) / (b)))
#define AND32(a, b) ((uint32_t)((a) & (b)))
#define OR32(a, b) ((uint32_t)((a) | (b)))
#define XOR32(a, b) ((uint32_t)((a) ^ (b)))
#define NOR32(a, b) ((uint32_t)(~((a) | (b))))
#define SLL32(a, b) ((uint32_t)((a) << (b)))
#define SRL32(a, b) ((uint32_t)((a) >> (b)))
#define SRA32(a, b) ((uint32_t)((int32_t)(a) >> (b)))
#define SLT32(a, b) ((uint32_t)((int32_t)(a) < (int32_t)(b) ? 1 : 0))
#define SLTU32(a, b) ((uint32_t)((a) < (b) ? 1 : 0))

// PS2-specific 128-bit MMI operations
#define PS2_PEXTLW(a, b) _mm_unpacklo_epi32((__m128i)(b), (__m128i)(a))
#define PS2_PEXTUW(a, b) _mm_unpackhi_epi32((__m128i)(b), (__m128i)(a))
#define PS2_PEXTLH(a, b) _mm_unpacklo_epi16((__m128i)(b), (__m128i)(a))
#define PS2_PEXTUH(a, b) _mm_unpackhi_epi16((__m128i)(b), (__m128i)(a))
#define PS2_PEXTLB(a, b) _mm_unpacklo_epi8((__m128i)(b), (__m128i)(a))
#define PS2_PEXTUB(a, b) _mm_unpackhi_epi8((__m128i)(b), (__m128i)(a))
#define PS2_PADDW(a, b) _mm_add_epi32((__m128i)(a), (__m128i)(b))
#define PS2_PSUBW(a, b) _mm_sub_epi32((__m128i)(a), (__m128i)(b))
#define PS2_PMAXW(a, b) PS2_MAX_EPI32((__m128i)(a), (__m128i)(b))
#define PS2_PMINW(a, b) PS2_MIN_EPI32((__m128i)(a), (__m128i)(b))
#define PS2_PADDH(a, b) _mm_add_epi16((__m128i)(a), (__m128i)(b))
#define PS2_PSUBH(a, b) _mm_sub_epi16((__m128i)(a), (__m128i)(b))
#define PS2_PMAXH(a, b) _mm_max_epi16((__m128i)(a), (__m128i)(b))
#define PS2_PMINH(a, b) _mm_min_epi16((__m128i)(a), (__m128i)(b))
#define PS2_PADDB(a, b) _mm_add_epi8((__m128i)(a), (__m128i)(b))
#define PS2_PSUBB(a, b) _mm_sub_epi8((__m128i)(a), (__m128i)(b))
#define PS2_PAND(a, b) _mm_and_si128((__m128i)(a), (__m128i)(b))
#define PS2_POR(a, b) _mm_or_si128((__m128i)(a), (__m128i)(b))
#define PS2_PXOR(a, b) _mm_xor_si128((__m128i)(a), (__m128i)(b))
#define PS2_PNOR(a, b) _mm_xor_si128(_mm_or_si128((__m128i)(a), (__m128i)(b)), _mm_set1_epi32(0xFFFFFFFF))

// PS2 VU (Vector Unit) operations
#define PS2_VADD(a, b) ps2_vadd((__m128)(a), (__m128)(b))
#define PS2_VSUB(a, b) ps2_vsub((__m128)(a), (__m128)(b))
#define PS2_VMUL(a, b) ps2_vmul((__m128)(a), (__m128)(b))
#define PS2_VDIV(a, b) _mm_div_ps((__m128)(a), (__m128)(b))
#define PS2_VMULQ(a, q) ps2_vmul((__m128)(a), _mm_set1_ps(q))
#define PS2_VBLEND(a, b, mask) PS2_BLENDV_PS((__m128)(a), (__m128)(b), (__m128)(mask))

// Memory access helpers - Hybrid Fast/Slow Path
// Fast path: Direct RDRAM access (masked).
// Slow path: Full runtime->Load/Store

static inline bool Ps2FastRangeIsContiguous(uint32_t offset, uint32_t bytes)
{
    return offset <= (PS2_RAM_SIZE - bytes);
}

static inline uint8_t Ps2FastRead8(const uint8_t *rdram, uint32_t addr)
{
    return rdram[addr & PS2_RAM_MASK];
}

static inline uint16_t Ps2FastRead16(const uint8_t *rdram, uint32_t addr)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(uint16_t)))
    {
        uint8_t wrapped[sizeof(uint16_t)];
        for (uint32_t i = 0; i < sizeof(uint16_t); ++i)
        {
            wrapped[i] = rdram[(offset + i) & PS2_RAM_MASK];
        }
        uint16_t value;
        std::memcpy(&value, wrapped, sizeof(value));
        return value;
    }

    uint16_t value;
    std::memcpy(&value, rdram + offset, sizeof(value));
    return value;
}

static inline uint32_t Ps2FastRead32(const uint8_t *rdram, uint32_t addr)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(uint32_t)))
    {
        uint8_t wrapped[sizeof(uint32_t)];
        for (uint32_t i = 0; i < sizeof(uint32_t); ++i)
        {
            wrapped[i] = rdram[(offset + i) & PS2_RAM_MASK];
        }
        uint32_t value;
        std::memcpy(&value, wrapped, sizeof(value));
        return value;
    }

    uint32_t value;
    std::memcpy(&value, rdram + offset, sizeof(value));
    return value;
}

static inline uint64_t Ps2FastRead64(const uint8_t *rdram, uint32_t addr)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(uint64_t)))
    {
        uint8_t wrapped[sizeof(uint64_t)];
        for (uint32_t i = 0; i < sizeof(uint64_t); ++i)
        {
            wrapped[i] = rdram[(offset + i) & PS2_RAM_MASK];
        }
        uint64_t value;
        std::memcpy(&value, wrapped, sizeof(value));
        return value;
    }

    uint64_t value;
    std::memcpy(&value, rdram + offset, sizeof(value));
    return value;
}

static inline __m128i Ps2FastRead128(const uint8_t *rdram, uint32_t addr)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(__m128i)))
    {
        alignas(16) uint8_t wrapped[sizeof(__m128i)];
        for (uint32_t i = 0; i < sizeof(__m128i); ++i)
        {
            wrapped[i] = rdram[(offset + i) & PS2_RAM_MASK];
        }
        __m128i value;
        std::memcpy(&value, wrapped, sizeof(value));
        return value;
    }

    __m128i value;
    std::memcpy(&value, rdram + offset, sizeof(value));
    return value;
}

static inline void Ps2FastWrite8(uint8_t *rdram, uint32_t addr, uint8_t value)
{
    rdram[addr & PS2_RAM_MASK] = value;
}

static inline void Ps2FastWrite16(uint8_t *rdram, uint32_t addr, uint16_t value)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(uint16_t)))
    {
        uint8_t wrapped[sizeof(uint16_t)];
        std::memcpy(wrapped, &value, sizeof(value));
        for (uint32_t i = 0; i < sizeof(uint16_t); ++i)
        {
            rdram[(offset + i) & PS2_RAM_MASK] = wrapped[i];
        }
        return;
    }
    std::memcpy(rdram + offset, &value, sizeof(value));
}

static inline void Ps2FastWrite32(uint8_t *rdram, uint32_t addr, uint32_t value)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(uint32_t)))
    {
        uint8_t wrapped[sizeof(uint32_t)];
        std::memcpy(wrapped, &value, sizeof(value));
        for (uint32_t i = 0; i < sizeof(uint32_t); ++i)
        {
            rdram[(offset + i) & PS2_RAM_MASK] = wrapped[i];
        }
        return;
    }
    std::memcpy(rdram + offset, &value, sizeof(value));
}

static inline void Ps2FastWrite64(uint8_t *rdram, uint32_t addr, uint64_t value)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(uint64_t)))
    {
        uint8_t wrapped[sizeof(uint64_t)];
        std::memcpy(wrapped, &value, sizeof(value));
        for (uint32_t i = 0; i < sizeof(uint64_t); ++i)
        {
            rdram[(offset + i) & PS2_RAM_MASK] = wrapped[i];
        }
        return;
    }
    std::memcpy(rdram + offset, &value, sizeof(value));
}

static inline void Ps2FastWrite128(uint8_t *rdram, uint32_t addr, __m128i value)
{
    const uint32_t offset = addr & PS2_RAM_MASK;
    if (!Ps2FastRangeIsContiguous(offset, sizeof(__m128i)))
    {
        alignas(16) uint8_t wrapped[sizeof(__m128i)];
        std::memcpy(wrapped, &value, sizeof(value));
        for (uint32_t i = 0; i < sizeof(__m128i); ++i)
        {
            rdram[(offset + i) & PS2_RAM_MASK] = wrapped[i];
        }
        return;
    }
    std::memcpy(rdram + offset, &value, sizeof(value));
}

#define FAST_READ8(addr) Ps2FastRead8(rdram, (uint32_t)(addr))
#define FAST_READ16(addr) Ps2FastRead16(rdram, (uint32_t)(addr))
#define FAST_READ32(addr) Ps2FastRead32(rdram, (uint32_t)(addr))
#define FAST_READ64(addr) Ps2FastRead64(rdram, (uint32_t)(addr))
#define FAST_READ128(addr) Ps2FastRead128(rdram, (uint32_t)(addr))

#define FAST_WRITE8(addr, val) Ps2FastWrite8(rdram, (uint32_t)(addr), (uint8_t)(val))
#define FAST_WRITE16(addr, val) Ps2FastWrite16(rdram, (uint32_t)(addr), (uint16_t)(val))
#define FAST_WRITE32(addr, val) Ps2FastWrite32(rdram, (uint32_t)(addr), (uint32_t)(val))
#define FAST_WRITE64(addr, val) Ps2FastWrite64(rdram, (uint32_t)(addr), (uint64_t)(val))
#define FAST_WRITE128(addr, val) Ps2FastWrite128(rdram, (uint32_t)(addr), (val))

// Guest loads and stores. An address in plain RAM (below 32 MiB, the access not
// running past its end) is read or written in place, inline. Every other address
// takes the path these macros always had, out of line: the runtime for special
// addresses, the RAM mirror (masked, wrapping) otherwise. MSVC inlined neither the
// special-address test nor the mirror access into the large generated functions,
// so every guest load and store used to be two calls.
#if defined(_MSC_VER)
#define PS2_MEMORY_INLINE __forceinline
#define PS2_MEMORY_SLOW __declspec(noinline)
#else
#define PS2_MEMORY_INLINE inline __attribute__((always_inline))
#define PS2_MEMORY_SLOW __attribute__((noinline))
#endif

// An aligned value in the scratchpad, where Burnout moves most of its per-object data, done here:
// the runtime's loads and stores do the same, a second call later.
template <class T>
static inline uint8_t *Ps2ScratchpadValue(PS2Runtime *runtime, uint32_t addr)
{
    const uint32_t offset = addr - PS2_SCRATCHPAD_BASE;
    return offset < PS2_SCRATCHPAD_SIZE && (offset & (sizeof(T) - 1u)) == 0u ? runtime->memory().getScratchpad() + offset : nullptr;
}

#define PS2_SLOW_LOAD(Name, Type, Load, Fast)                                                     \
    PS2_MEMORY_SLOW inline Type Name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr) \
    {                                                                                             \
        if (const uint8_t *from = Ps2ScratchpadValue<Type>(runtime, addr))                        \
        {                                                                                         \
            Type value;                                                                           \
            std::memcpy(&value, from, sizeof(Type));                                              \
            return value;                                                                         \
        }                                                                                         \
        return PS2Runtime::isSpecialAddress(addr) ? runtime->Load(rdram, ctx, addr) : Fast(rdram, addr); \
    }
PS2_SLOW_LOAD(Ps2SlowRead8, uint8_t, Load8, Ps2FastRead8)
PS2_SLOW_LOAD(Ps2SlowRead16, uint16_t, Load16, Ps2FastRead16)
PS2_SLOW_LOAD(Ps2SlowRead32, uint32_t, Load32, Ps2FastRead32)
PS2_SLOW_LOAD(Ps2SlowRead64, uint64_t, Load64, Ps2FastRead64)
#undef PS2_SLOW_LOAD

// The value in a register: MSVC passes it by address otherwise.
#if defined(_MSC_VER) && !defined(__clang__)
#define PS2_VECTORCALL __vectorcall
#else
#define PS2_VECTORCALL
#endif

PS2_MEMORY_SLOW inline __m128i PS2_VECTORCALL Ps2OtherRead128(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr)
{
    return PS2Runtime::isSpecialAddress(addr) ? runtime->Load128(rdram, ctx, addr) : Ps2FastRead128(rdram, addr);
}

// The rest apart, in a tail call: these two need no stack frame.
PS2_MEMORY_SLOW inline __m128i PS2_VECTORCALL Ps2SlowRead128(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr)
{
    if (const uint8_t *from = Ps2ScratchpadValue<__m128i>(runtime, addr))
        return _mm_loadu_si128(reinterpret_cast<const __m128i *>(from));
    return Ps2OtherRead128(rdram, ctx, runtime, addr);
}

// Store32 also runs the handlers of the DMA channels that have finished.
#define PS2_SLOW_STORE(Name, Type, Store, Fast, Op, Lo, Hi)                                       \
    PS2_MEMORY_SLOW inline void Name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, Type value) \
    {                                                                                             \
        uint8_t *to = Ps2ScratchpadValue<Type>(runtime, addr);                                    \
        if (to && (sizeof(Type) != 4u || !runtime->memory().hasCompletedDmacCauses()))            \
            std::memcpy(to, &value, sizeof(Type));                                                \
        else if (PS2Runtime::isSpecialAddress(addr))                                              \
            runtime->Store(rdram, ctx, addr, value);                                              \
        else                                                                                      \
        {                                                                                         \
            ps2TraceGuestWrite(rdram, addr, sizeof(Type), Lo, Hi, Op, ctx);                       \
            Fast(rdram, addr, value);                                                             \
        }                                                                                         \
    }
PS2_SLOW_STORE(Ps2SlowWrite8, uint8_t, Store8, Ps2FastWrite8, "WRITE8", value, 0u)
PS2_SLOW_STORE(Ps2SlowWrite16, uint16_t, Store16, Ps2FastWrite16, "WRITE16", value, 0u)
PS2_SLOW_STORE(Ps2SlowWrite32, uint32_t, Store32, Ps2FastWrite32, "WRITE32", value, 0u)
PS2_SLOW_STORE(Ps2SlowWrite64, uint64_t, Store64, Ps2FastWrite64, "WRITE64", value, 0u)
#undef PS2_SLOW_STORE

PS2_MEMORY_SLOW inline void PS2_VECTORCALL Ps2OtherWrite128(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, __m128i value)
{
    if (PS2Runtime::isSpecialAddress(addr))
        runtime->Store128(rdram, ctx, addr, value);
    else
    {
        ps2TraceGuestWrite(rdram, addr, sizeof(__m128i), static_cast<uint64_t>(PS2_EXTRACT_EPI64_0(value)),
                           static_cast<uint64_t>(PS2_EXTRACT_EPI64_1(value)), "WRITE128", ctx);
        Ps2FastWrite128(rdram, addr, value);
    }
}

PS2_MEMORY_SLOW inline void PS2_VECTORCALL Ps2SlowWrite128(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, __m128i value)
{
    if (uint8_t *to = Ps2ScratchpadValue<__m128i>(runtime, addr))
        _mm_storeu_si128(reinterpret_cast<__m128i *>(to), value);
    else
        Ps2OtherWrite128(rdram, ctx, runtime, addr, value);
}

// Where an instruction is, for the exception its memory access may raise: generated code declares
// these around it (the second in a branch delay slot only), and the context gets them only on
// the slow path. 0 leaves the context as it is.
inline constexpr uint32_t guest_pc = 0u;
inline constexpr uint32_t guest_branch_pc = 0u;

PS2_MEMORY_INLINE void Ps2EnterSlowAccess(R5900Context *ctx, uint32_t pc, uint32_t branchPc)
{
    if (pc != 0u)
        ctx->pc = pc;
    if (branchPc != 0u)
    {
        ctx->in_delay_slot = true;
        ctx->branch_pc = branchPc;
    }
}

PS2_MEMORY_INLINE void Ps2LeaveSlowAccess(R5900Context *ctx, uint32_t branchPc)
{
    if (branchPc != 0u)
        ctx->in_delay_slot = false;
}

#define PS2_LOAD(Name, Type, Slow)                                                                \
    PS2_MEMORY_INLINE Type Name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, \
                                uint32_t pc = 0u, uint32_t branchPc = 0u)                         \
    {                                                                                             \
        Type value;                                                                               \
        if (addr <= PS2_RAM_SIZE - sizeof(Type)) [[likely]]                                       \
        {                                                                                         \
            std::memcpy(&value, rdram + addr, sizeof(Type));                                      \
            return value;                                                                         \
        }                                                                                         \
        Ps2EnterSlowAccess(ctx, pc, branchPc);                                                    \
        value = Slow(rdram, ctx, runtime, addr);                                                  \
        Ps2LeaveSlowAccess(ctx, branchPc);                                                        \
        return value;                                                                             \
    }
PS2_LOAD(Ps2Read8, uint8_t, Ps2SlowRead8)
PS2_LOAD(Ps2Read16, uint16_t, Ps2SlowRead16)
PS2_LOAD(Ps2Read32, uint32_t, Ps2SlowRead32)
PS2_LOAD(Ps2Read64, uint64_t, Ps2SlowRead64)
PS2_LOAD(Ps2Read128, __m128i, Ps2SlowRead128)
#undef PS2_LOAD

#define PS2_STORE(Name, Type, Slow)                                                               \
    PS2_MEMORY_INLINE void Name(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t addr, Type value, \
                                uint32_t pc = 0u, uint32_t branchPc = 0u)                         \
    {                                                                                             \
        if (addr <= PS2_RAM_SIZE - sizeof(Type)) [[likely]]                                       \
        {                                                                                         \
            std::memcpy(rdram + addr, &value, sizeof(Type));                                      \
            return;                                                                               \
        }                                                                                         \
        Ps2EnterSlowAccess(ctx, pc, branchPc);                                                    \
        Slow(rdram, ctx, runtime, addr, value);                                                   \
        Ps2LeaveSlowAccess(ctx, branchPc);                                                        \
    }
PS2_STORE(Ps2Write8, uint8_t, Ps2SlowWrite8)
PS2_STORE(Ps2Write16, uint16_t, Ps2SlowWrite16)
PS2_STORE(Ps2Write32, uint32_t, Ps2SlowWrite32)
PS2_STORE(Ps2Write64, uint64_t, Ps2SlowWrite64)
PS2_STORE(Ps2Write128, __m128i, Ps2SlowWrite128)
#undef PS2_STORE

#define READ8(addr) Ps2Read8(rdram, ctx, runtime, (uint32_t)(addr), guest_pc, guest_branch_pc)
#define READ16(addr) Ps2Read16(rdram, ctx, runtime, (uint32_t)(addr), guest_pc, guest_branch_pc)
#define READ32(addr) Ps2Read32(rdram, ctx, runtime, (uint32_t)(addr), guest_pc, guest_branch_pc)
#define READ64(addr) Ps2Read64(rdram, ctx, runtime, (uint32_t)(addr), guest_pc, guest_branch_pc)
#define READ128(addr) Ps2Read128(rdram, ctx, runtime, (uint32_t)(addr), guest_pc, guest_branch_pc)

#define WRITE8(addr, val) Ps2Write8(rdram, ctx, runtime, (uint32_t)(addr), (uint8_t)(val), guest_pc, guest_branch_pc)
#define WRITE16(addr, val) Ps2Write16(rdram, ctx, runtime, (uint32_t)(addr), (uint16_t)(val), guest_pc, guest_branch_pc)
#define WRITE32(addr, val) Ps2Write32(rdram, ctx, runtime, (uint32_t)(addr), (uint32_t)(val), guest_pc, guest_branch_pc)
#define WRITE64(addr, val) Ps2Write64(rdram, ctx, runtime, (uint32_t)(addr), (uint64_t)(val), guest_pc, guest_branch_pc)
#define WRITE128(addr, val) Ps2Write128(rdram, ctx, runtime, (uint32_t)(addr), (__m128i)(val), guest_pc, guest_branch_pc)

// A backward branch to target, already in ctx->pc: true when the scheduler wants the thread back.
PS2_MEMORY_INLINE bool Ps2BackEdge(PS2Runtime *runtime, uint32_t target)
{
    EeClock &clock = runtime->eeClock;
    if (target - clock.firstIdleLoop >= clock.idleLoopSpan && clock.charge(clock.loopCycles)) [[likely]]
        return false;
    return runtime->eeCheckpointDue(EeClock::kLoopCycles);
}

// The same before a JAL to a known function. A declared polling loop is not looked for here: it
// is entered by its own branch (ee_idle_loops.h).
PS2_MEMORY_INLINE bool Ps2CallDue(PS2Runtime *runtime)
{
    EeClock &clock = runtime->eeClock;
    if (clock.charge(clock.callCycles)) [[likely]]
        return false;
    return runtime->eeCheckpointDue(EeClock::kCallCycles);
}

// A runtime handler bound over the function leaves pc on it: the call is finished all the same.
PS2_MEMORY_SLOW inline bool Ps2CallLeftPc(R5900Context *ctx, const PS2Runtime *runtime, uint32_t target, uint32_t returnPc)
{
    if (runtime->eeClock.returning || ctx->pc != target)
        return false;
    ctx->pc = returnPc;
    return true;
}

// After that call: false when it did not come back to returnPc, and its caller must return too.
PS2_MEMORY_INLINE bool Ps2CallReturned(R5900Context *ctx, const PS2Runtime *runtime, uint32_t target, uint32_t returnPc)
{
    if (!runtime->eeClock.returning && ctx->pc == returnPc) [[likely]]
        return true;
    return Ps2CallLeftPc(ctx, runtime, target, returnPc);
}

static inline uint32_t Ps2ReadCount(R5900Context *ctx, const PS2Runtime *runtime)
{
    if (runtime->eeClock.countRuns)
        ctx->cop0_count = runtime->eeClock.count();
    return ctx->cop0_count;
}

// Packed Compare Greater Than (PCGT)
#define PS2_PCGTW(a, b) _mm_cmpgt_epi32((__m128i)(a), (__m128i)(b))
#define PS2_PCGTH(a, b) _mm_cmpgt_epi16((__m128i)(a), (__m128i)(b))
#define PS2_PCGTB(a, b) _mm_cmpgt_epi8((__m128i)(a), (__m128i)(b))

// Packed Add with Signed Saturation Word (PADDSW)
inline __m128i ps2_paddsw(__m128i a, __m128i b)
{

    __m128i sum = _mm_add_epi32(a, b);
    // Check for over/underflow. Clamp to either INT32_MIN/INT32_MAX.
    __m128i overflow = _mm_and_si128(_mm_xor_si128(a, sum),
                                     _mm_xor_si128(b, sum));
    // Extract input sign.
    overflow = _mm_srai_epi32(overflow, 31);
    __m128i input_sign = _mm_srai_epi32(a, 31);
    // Select saturation value based on overflow sign.
    #if defined(__SSE4_1__)
    __m128i sat = _mm_blendv_epi8(
        _mm_set1_epi32(INT32_MAX),
        _mm_set1_epi32(INT32_MIN),
        input_sign);
    return _mm_blendv_epi8(sum, sat, overflow);
    #else
    __m128i sat = _mm_or_si128(_mm_and_si128(input_sign, _mm_set1_epi32(INT32_MIN)),
                               _mm_andnot_si128(input_sign, _mm_set1_epi32(INT32_MAX)));
    return _mm_or_si128(_mm_and_si128(overflow, sat),
                        _mm_andnot_si128(overflow, sum));
    #endif
}
#define PS2_PADDSW(a, b) ps2_paddsw((__m128i)(a), (__m128i)(b))

// Packed Subtract with Signed Saturation Word (PSUBSW)
inline __m128i ps2_psubsw(__m128i a, __m128i b)
{
    __m128i diff = _mm_sub_epi32(a, b);
    // Check for over/underflow. Clamp to either INT32_MIN/INT32_MAX.
    __m128i overflow = _mm_and_si128(_mm_xor_si128(a, b),
                                     _mm_xor_si128(a, diff));
    // Extract input sign.
    overflow = _mm_srai_epi32(overflow, 31);
    __m128i input_sign = _mm_srai_epi32(a, 31);
    // Select saturation value based on overflow sign.
    #if defined(__SSE4_1__)
    __m128i sat = _mm_blendv_epi8(
        _mm_set1_epi32(INT32_MAX),
        _mm_set1_epi32(INT32_MIN),
        input_sign);
    return _mm_blendv_epi8(diff, sat, overflow);
    #else
    __m128i sat = _mm_or_si128(_mm_and_si128(input_sign, _mm_set1_epi32(INT32_MIN)),
                               _mm_andnot_si128(input_sign, _mm_set1_epi32(INT32_MAX)));
    return _mm_or_si128(_mm_and_si128(overflow, sat),
                        _mm_andnot_si128(overflow, diff));
    #endif

}
#define PS2_PSUBSW(a, b) ps2_psubsw((__m128i)(a), (__m128i)(b))

// Packed Compare Equal (PCEQ)
#define PS2_PCEQW(a, b) _mm_cmpeq_epi32((__m128i)(a), (__m128i)(b))
#define PS2_PCEQH(a, b) _mm_cmpeq_epi16((__m128i)(a), (__m128i)(b))
#define PS2_PCEQB(a, b) _mm_cmpeq_epi8((__m128i)(a), (__m128i)(b))

// Packed Absolute (PABS)
// The EE saturates: |0x80000000| is 0x7FFFFFFF and |0x8000| is 0x7FFF.
inline __m128i ps2_pabsw(__m128i a)
{
    const __m128i v = _mm_abs_epi32(a);
    return _mm_sub_epi32(v, _mm_srli_epi32(v, 31));
}
inline __m128i ps2_pabsh(__m128i a)
{
    const __m128i v = _mm_abs_epi16(a);
    return _mm_sub_epi16(v, _mm_srli_epi16(v, 15));
}
#define PS2_PABSW(a) ps2_pabsw((__m128i)(a))
#define PS2_PABSH(a) ps2_pabsh((__m128i)(a))
#define PS2_PABSB(a) _mm_abs_epi8((__m128i)(a))

// Packed unsigned saturating word add/subtract (PADDUW, PSUBUW)
inline __m128i ps2_paddu32(__m128i a, __m128i b)
{
    __m128i sum = _mm_add_epi32(a, b);
    __m128i overflow = _mm_cmpgt_epi32(_mm_xor_si128(a, _mm_set1_epi32(INT32_MIN)),
                                       _mm_xor_si128(sum, _mm_set1_epi32(INT32_MIN)));
    return _mm_or_si128(sum, overflow); // overflow lanes become all-1s
}
inline __m128i ps2_psubu32(__m128i a, __m128i b)
{
    __m128i diff = _mm_sub_epi32(a, b);
    // Underflow if a < b (unsigned). Clamp to 0.
    __m128i underflow = _mm_cmpgt_epi32(_mm_xor_si128(b, _mm_set1_epi32(INT32_MIN)),
                                        _mm_xor_si128(a, _mm_set1_epi32(INT32_MIN)));
    return _mm_andnot_si128(underflow, diff); // underflow lanes become 0
}

inline __m128i ps2_ppacw(__m128i rs, __m128i rt)
{
    // rs = [rs3 rs2 rs1 rs0], rt = [rt3 rt2 rt1 rt0]
    return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(rt), _mm_castsi128_ps(rs), _MM_SHUFFLE(2, 0, 2, 0)));
}
#define PS2_PPACW(a, b) ps2_ppacw((__m128i)(a), (__m128i)(b))

inline __m128i ps2_ppach(__m128i rs, __m128i rt)
{
    const __m128i mask = _mm_setr_epi8(
        0, 1, 4, 5, 8, 9, 12, 13,  // from rt: halfwords 0,2,4,6
        0, 1, 4, 5, 8, 9, 12, 13); // from rs: halfwords 0,2,4,6
    __m128i lo = _mm_shuffle_epi8(rt, mask);
    __m128i hi = _mm_shuffle_epi8(rs, mask);
    return _mm_unpacklo_epi64(lo, hi);
}
#define PS2_PPACH(a, b) ps2_ppach((__m128i)(a), (__m128i)(b))

inline __m128i ps2_ppacb(__m128i rs, __m128i rt)
{
    const __m128i mask = _mm_setr_epi8(
        0, 2, 4, 6, 8, 10, 12, 14,  // from rt: bytes 0,2,4,6,8,10,12,14
        0, 2, 4, 6, 8, 10, 12, 14); // from rs
    __m128i lo = _mm_shuffle_epi8(rt, mask);
    __m128i hi = _mm_shuffle_epi8(rs, mask);
    return _mm_unpacklo_epi64(lo, hi);
}
#define PS2_PPACB(a, b) ps2_ppacb((__m128i)(a), (__m128i)(b))

// FPU (COP1) operations
#define FPU_SET_ACC(ctx, res) (ctx->f_acc = res)
#define FPU_ADD_S(a, b) ps2_fadd((float)(a), (float)(b))
#define FPU_SUB_S(a, b) ps2_fsub((float)(a), (float)(b))
#define FPU_MUL_S(a, b) ps2_fmul((float)(a), (float)(b))
#define FPU_DIV_S(a, b) ps2_ee_fdiv((float)(a), (float)(b))
#define FPU_SQRT_S(a) ps2_ee_fsqrt((float)(a))
#define FPU_RSQRT_S(a, b) ps2_ee_frsqrt((float)(a), (float)(b))
#define FPU_MAX_S(a, b) ps2_ee_fmax((float)(a), (float)(b))
#define FPU_MIN_S(a, b) ps2_ee_fmin((float)(a), (float)(b))
#define FPU_ABS_S(a) fabsf((float)(a))
#define FPU_MOV_S(a) ((float)(a))
#define FPU_NEG_S(a) (-(float)(a))
#define FPU_ROUND_L_S(a) ((int64_t)roundf((float)(a)))
#define FPU_TRUNC_L_S(a) ((int64_t)(float)(a))
#define FPU_CEIL_L_S(a) ((int64_t)ceilf((float)(a)))
#define FPU_FLOOR_L_S(a) ((int64_t)floorf((float)(a)))
#define FPU_ROUND_W_S(a) ((int32_t)nearbyintf((float)(a)))
#define FPU_TRUNC_W_S(a) ((int32_t)(float)(a))
#define FPU_CEIL_W_S(a) ((int32_t)ceilf((float)(a)))
#define FPU_FLOOR_W_S(a) ((int32_t)floorf((float)(a)))
#define FPU_CVT_S_W(a) ((float)(int32_t)(a))
#define FPU_CVT_S_L(a) ((float)(int64_t)(a))
// CVT.W.S truncates toward zero and saturates out-of-range values (EE manual, PCSX2 FPU.cpp).
static inline int32_t ps2_cvt_w_s(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    if ((bits & 0x7F800000u) <= 0x4E800000u)
        return static_cast<int32_t>(value);
    return (bits & 0x80000000u) ? INT32_MIN : INT32_MAX;
}
#define FPU_CVT_W_S(a) ps2_cvt_w_s((float)(a))
#define FPU_CVT_L_S(a) ((int64_t)(float)(a))
#define FPU_C_F_S(a, b) (0)
#define FPU_C_UN_S(a, b) (isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_EQ_S(a, b) ps2_ee_feq((float)(a), (float)(b))
#define FPU_C_UEQ_S(a, b) ((float)(a) == (float)(b) || isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_OLT_S(a, b) ps2_ee_flt((float)(a), (float)(b))
#define FPU_C_ULT_S(a, b) ((float)(a) < (float)(b) || isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_OLE_S(a, b) ps2_ee_fle((float)(a), (float)(b))
#define FPU_C_ULE_S(a, b) ((float)(a) <= (float)(b) || isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_SF_S(a, b) (0)
#define FPU_C_NGLE_S(a, b) (isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_SEQ_S(a, b) ((float)(a) == (float)(b))
#define FPU_C_NGL_S(a, b) ((float)(a) == (float)(b) || isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_LT_S(a, b) ((float)(a) < (float)(b))
#define FPU_C_NGE_S(a, b) ((float)(a) < (float)(b) || isnan((float)(a)) || isnan((float)(b)))
#define FPU_C_LE_S(a, b) ((float)(a) <= (float)(b))
#define FPU_C_NGT_S(a, b) ((float)(a) <= (float)(b) || isnan((float)(a)) || isnan((float)(b)))

// QFSRV: Quadword Funnel Shift Right Variable
// Concatenates rs || rt (256 bits) and right-shifts by SA bits, taking lower 128 bits.
inline __m128i ps2_qfsrv(__m128i rs, __m128i rt, uint32_t sa)
{
    if (sa == 0)
        return rt;
    if (sa >= 128)
    {
        if (sa >= 256)
            return _mm_setzero_si128();
        uint32_t shift = sa - 128;
        if (shift == 0)
            return rs;
        // Shift rs right by (sa-128) bits
        uint32_t byteShift = shift / 8;
        uint32_t bitShift = shift % 8;
        // Byte shift rs right
        alignas(16) uint8_t buf[16] = {};
        alignas(16) uint8_t src[16];
        _mm_store_si128((__m128i *)src, rs);
        for (uint32_t i = 0; i + byteShift < 16; i++)
            buf[i] = src[i + byteShift];
        __m128i result = _mm_load_si128((__m128i *)buf);
        if (bitShift > 0)
            result = _mm_or_si128(_mm_srli_epi64(result, bitShift),
                                  _mm_slli_epi64(_mm_bsrli_si128(result, 8), 64 - bitShift));
        return result;
    }
    // sa is 1..127: result = (rs || rt) >> sa, lower 128 bits
    uint32_t byteShift = sa / 8;
    uint32_t bitShift = sa % 8;
    alignas(16) uint8_t combined[32];
    _mm_store_si128((__m128i *)(combined), rt);      // low 128 bits
    _mm_store_si128((__m128i *)(combined + 16), rs); // high 128 bits
    // Shift right by byteShift bytes
    alignas(16) uint8_t shifted[16];
    for (uint32_t i = 0; i < 16; i++)
        shifted[i] = (i + byteShift < 32) ? combined[i + byteShift] : 0;
    __m128i result = _mm_load_si128((__m128i *)shifted);
    if (bitShift > 0)
    {
        uint8_t extra = (byteShift + 16 < 32) ? combined[byteShift + 16] : 0;
        __m128i hi_byte = _mm_insert_epi8(_mm_setzero_si128(), extra, 15);
        alignas(16) uint8_t src32[32];
        for (uint32_t i = 0; i < 32; i++)
            src32[i] = combined[i];
        uint64_t lo0, lo1, hi0, hi1;
        std::memcpy(&lo0, src32, 8);
        std::memcpy(&lo1, src32 + 8, 8);
        std::memcpy(&hi0, src32 + 16, 8);
        std::memcpy(&hi1, src32 + 24, 8);
        // 256-bit right shift by sa bits
        uint64_t r0, r1;
        if (sa < 64)
        {
            r0 = (lo0 >> sa) | (lo1 << (64 - sa));
            r1 = (lo1 >> sa) | (hi0 << (64 - sa));
        }
        else if (sa < 128)
        {
            uint32_t s = sa - 64;
            if (s == 0)
            {
                r0 = lo1;
                r1 = hi0;
            }
            else
            {
                r0 = (lo1 >> s) | (hi0 << (64 - s));
                r1 = (hi0 >> s) | (hi1 << (64 - s));
            }
        }
        else
        {
            r0 = 0;
            r1 = 0; // handled above
        }
        result = _mm_set_epi64x((long long)r1, (long long)r0);
    }
    return result;
}
#define PS2_QFSRV(rs, rt, sa) ps2_qfsrv((__m128i)(rs), (__m128i)(rt), (uint32_t)(sa))
#define PS2_PCPYLD(rs, rt) _mm_unpacklo_epi64(rt, rs)

// Additional VU0 operations
#define PS2_VSQRT(x) ps2_fsqrt(x)
#define PS2_VRSQRT(x) ps2_frsqrt(1.0f, x)

// A GPR's low 32 or 64 bits with a load of that size. Ps2SetGprLow64 writes them with a 64-bit
// store, and a 128-bit load of a register just written waited for that store to reach the cache
// (store forwarding cannot serve a load wider than the store).
#define GPR_U32(ctx_ptr, reg_idx) ((reg_idx == 0) ? 0U : Ps2GprLow32(ctx_ptr, reg_idx))
#define GPR_S32(ctx_ptr, reg_idx) ((reg_idx == 0) ? 0 : static_cast<int32_t>(Ps2GprLow32(ctx_ptr, reg_idx)))
#define GPR_U64(ctx_ptr, reg_idx) ((reg_idx == 0) ? 0ULL : Ps2GprLow64(ctx_ptr, reg_idx))
#define GPR_S64(ctx_ptr, reg_idx) ((reg_idx == 0) ? 0LL : static_cast<int64_t>(Ps2GprLow64(ctx_ptr, reg_idx)))
#define GPR_VEC(ctx_ptr, reg_idx) ((reg_idx == 0) ? _mm_setzero_si128() : ctx_ptr->r[reg_idx])

static inline uint32_t Ps2GprLow32(const R5900Context *ctx, int reg)
{
    uint32_t value;
    std::memcpy(&value, &ctx->r[reg], sizeof(value));
    return value;
}

static inline uint64_t Ps2GprLow64(const R5900Context *ctx, int reg)
{
    uint64_t value;
    std::memcpy(&value, &ctx->r[reg], sizeof(value));
    return value;
}

// Writes a GPR's low 64 bits and keeps its upper half with a 64-bit store. Merging into the
// whole register (load, blend, store) made each write wait for the register's previous one.
static inline void Ps2SetGprLow64(R5900Context *ctx, int reg, int64_t value)
{
    if (reg != 0)
        std::memcpy(&ctx->r[reg], &value, sizeof(value));
}

#define SET_GPR_U32(ctx_ptr, reg_idx, val)                                \
    do                                                                    \
    {                                                                     \
        if ((reg_idx) != 0)                                               \
        {                                                                 \
            const int64_t _newVal = (int64_t)(int32_t)(val);              \
                                                                          \
            Ps2SetGprLow64(ctx_ptr, reg_idx, _newVal);                    \
        }                                                                 \
    } while (0)


#define SET_GPR_ZE32(ctx_ptr, reg_idx, val)                               \
    do                                                                    \
    {                                                                     \
        if ((reg_idx) != 0)                                               \
        {                                                                 \
            const int64_t _newVal = (int64_t)(uint32_t)(val);             \
            Ps2SetGprLow64(ctx_ptr, reg_idx, _newVal);                    \
        }                                                                 \
    } while (0)

#define SET_GPR_S32(ctx_ptr, reg_idx, val)                                \
    do                                                                    \
    {                                                                     \
        if ((reg_idx) != 0)                                               \
        {                                                                 \
            const int64_t _newVal = (int64_t)(int32_t)(val);              \
            Ps2SetGprLow64(ctx_ptr, reg_idx, _newVal);                    \
        }                                                                 \
    } while (0)

#define SET_GPR_U64(ctx_ptr, reg_idx, val)                       \
    do                                                           \
    {                                                            \
        if ((reg_idx) != 0)                                      \
        {                                                        \
            const int64_t _newVal = (int64_t)(val);              \
            Ps2SetGprLow64(ctx_ptr, reg_idx, _newVal);           \
        }                                                        \
    } while (0)

#define SET_GPR_S64(ctx_ptr, reg_idx, val) SET_GPR_U64(ctx_ptr, reg_idx, val)

#define SET_GPR_VEC(ctx_ptr, reg_idx, val) \
    do                                     \
    {                                      \
        if (reg_idx != 0)                  \
            ctx_ptr->r[reg_idx] = (val);   \
    } while (0)

#include "ps2_mmi.h"

#endif // PS2_RUNTIME_MACROS_H
