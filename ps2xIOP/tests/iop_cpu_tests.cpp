// Random programs through IopCpuCore::runCommon and through executeInstruction alone: same registers, same RAM.
#include "emulator/core/iop_cpu_execute.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <memory>
#include <random>

using namespace ps2x::iop::detail;

namespace
{
    constexpr uint32_t kCode = 0x1000u, kWords = 256u, kData = 0x8000u;

    uint32_t randomInstruction(std::mt19937 &random, uint32_t index)
    {
        const auto pick = [&](uint32_t count) { return static_cast<uint32_t>(random() % count); };
        // Few registers, so that instructions depend on each other; $28 holds kData, $29 a code address, $30 a hardware one.
        const uint32_t rs = pick(6u), rt = pick(6u), rd = pick(6u), sa = pick(32u);
        const auto immediate = [&](uint32_t opcode, uint32_t base, uint32_t value)
        { return (opcode << 26u) | (base << 21u) | (rt << 16u) | (value & 0xFFFFu); };
        // Branches stay inside the program and are often to the next instruction or two.
        const int32_t to = pick(2u) ? static_cast<int32_t>(pick(4u)) : static_cast<int32_t>(pick(kWords)) - static_cast<int32_t>(index) - 1;
        const uint32_t offset = static_cast<uint32_t>(std::clamp<int32_t>(to, -static_cast<int32_t>(index), static_cast<int32_t>(kWords - index) - 2));
        switch (pick(12u))
        {
        case 0u: case 1u: case 2u:
        {
            constexpr uint32_t functs[] = {0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x10, 0x11, 0x12, 0x13, 0x18, 0x19, 0x1A, 0x1B,
                                           0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x2A, 0x2B, 0x3F};
            return (rs << 21u) | (rt << 16u) | (rd << 11u) | (sa << 6u) | functs[pick(static_cast<uint32_t>(std::size(functs)) - (pick(50u) ? 1u : 0u))];
        }
        case 3u: case 4u: return immediate(0x08u + pick(8u), rs, random());
        case 5u: case 6u: case 7u:
        {
            constexpr uint32_t opcodes[] = {0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x28, 0x29, 0x2A, 0x2B, 0x2E};
            // Mostly aligned; now and then outside RAM.
            return immediate(opcodes[pick(static_cast<uint32_t>(std::size(opcodes)))], pick(40u) ? 28u : 30u, pick(8u) ? pick(64u) * 4u : pick(256u));
        }
        case 8u: return immediate(0x04u + pick(4u), rs, offset);
        case 9u:
        {
            constexpr uint32_t kinds[] = {0x00u, 0x01u, 0x10u, 0x11u};
            return (1u << 26u) | (rs << 21u) | (kinds[pick(4u)] << 16u) | (offset & 0xFFFFu);
        }
        case 10u: return ((2u + pick(2u)) << 26u) | ((kCode + 4u * pick(kWords - 1u)) >> 2u);
        default: return pick(2u) ? (29u << 21u) | 8u : pick(4u) ? (29u << 21u) | (rd << 11u) | 9u : (31u << 21u) | 8u;
        }
    }

    bool sameState(const IopCpuState &a, const IopCpuState &b)
    {
        return a.gpr == b.gpr && a.hi == b.hi && a.lo == b.lo && a.pc == b.pc && a.cop0 == b.cop0 && a.pendingLoad == b.pendingLoad &&
               a.pendingLoadReg == b.pendingLoadReg && a.pendingLoadValue == b.pendingLoadValue && a.branchPending == b.branchPending &&
               a.branchTarget == b.branchTarget && a.exception == b.exception && a.stopped == b.stopped && a.yielded == b.yielded;
    }
}

int main()
{
    std::mt19937 random(20261226u);
    const auto slowMemory = std::make_unique<IopMemory>(), fastMemory = std::make_unique<IopMemory>();
    IopCpuCore slow(*slowMemory), fast(*fastMemory);
    uint64_t common = 0u, all = 0u;
    for (uint32_t program = 0u; program < 4000u; ++program)
    {
        for (uint32_t i = 0u; i < kWords; ++i)
        {
            const uint32_t instruction = randomInstruction(random, i);
            slowMemory->write32(kCode + 4u * i, instruction);
            fastMemory->write32(kCode + 4u * i, instruction);
        }
        IopCpuState start{};
        start.pc = kCode;
        for (uint32_t i = 1u; i < 6u; ++i)
            start.gpr[i] = random() % 3u ? random() : random() % 4u;
        start.gpr[28] = kData;
        start.gpr[29] = start.gpr[31] = kCode + 4u * (random() % kWords);
        start.gpr[30] = 0x1F801000u;
        IopCpuState expected = start, state = start;
        for (uint32_t run = 0u; run < 40u; ++run)
        {
            const uint64_t limit = 1u + random() % 20u;
            uint64_t done = fast.runCommon(state, limit);
            common += done;
            if (done == 0u)
            {
                // What runCommon leaves to executeInstruction, but for what would leave RAM.
                const uint32_t instruction = fastMemory->read32(state.pc);
                if (IopMemory::physicalAddress(state.pc) >= IopMemory::RamSize || (state.pc & 3u) != 0u || !staysInRam(state, instruction))
                    break;
                (void)fast.executeInstruction(state, instruction);
                done = 1u;
            }
            all += done;
            for (uint64_t i = 0u; i < done; ++i)
                (void)slow.executeInstruction(expected, slowMemory->read32(expected.pc));
            if (!sameState(expected, state) || !std::ranges::equal(slowMemory->ram(), fastMemory->ram()) ||
                std::memcmp(slowMemory->ownedBytes(), fastMemory->ownedBytes(), IopMemory::RamSize) != 0)
            {
                std::cerr << "FAIL: program " << program << ", run " << run << ": pc 0x" << std::hex << state.pc << ", expected 0x" << expected.pc << '\n';
                return 1;
            }
            if (state.exception)
                break;
        }
    }
    if (common < all / 2u)
    {
        std::cerr << "FAIL: runCommon ran " << common << " of " << all << " instructions\n";
        return 1;
    }
    std::cout << "IOP instruction loop tests passed (" << common << " of " << all << " instructions in the short loop)\n";
    return 0;
}
