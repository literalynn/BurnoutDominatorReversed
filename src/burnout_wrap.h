#pragma once

#include "ps2_runtime.h"

namespace burnout {
// Puts wrapper in the place of the game function at address and keeps the original for it to call.
inline void wrap(PS2Runtime& runtime, uint32_t address, PS2Runtime::RecompiledFunction& original,
                 PS2Runtime::RecompiledFunction wrapper) {
    if (runtime.hasFunction(address)) {
        original = runtime.lookupFunction(address);
        runtime.replaceFunction(address, wrapper);
    }
}

inline void setArg(R5900Context* ctx, int reg, uint32_t value) {
    ctx->r[reg] = _mm_set_epi64x(0, static_cast<int64_t>(static_cast<int32_t>(value)));
}

// Calls a guest function returning to a continuation, a guest address registered for it; false if the scheduler
// stopped it: the continuation then runs when it returns.
inline bool callGuest(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime, uint32_t function, uint32_t continuation,
                      uint32_t a0 = 0, uint32_t a1 = 0, uint32_t a2 = 0, uint32_t a3 = 0) {
    setArg(ctx, 4, a0);
    setArg(ctx, 5, a1);
    setArg(ctx, 6, a2);
    setArg(ctx, 7, a3);
    setArg(ctx, 31, continuation);
    ctx->pc = function;
    runtime->lookupFunction(function)(rdram, ctx, runtime);
    return ctx->pc == continuation && !runtime->eeClock.returning;
}
} // namespace burnout
