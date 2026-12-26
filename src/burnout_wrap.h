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
} // namespace burnout
