#pragma once

#include "iop_cpu.h"
#include "iop_memory.h"

#include <algorithm>
#include <cstring>
#include <limits>

// Inline in IopEmulator's instruction loop, its one caller: the call, and the
// registers it saved and restored, cost more than most IOP instructions.
#if defined(_MSC_VER)
#define PS2X_IOP_FORCEINLINE __forceinline
#else
#define PS2X_IOP_FORCEINLINE inline __attribute__((always_inline))
#endif
// The same for a lambda, after its parameters.
#if defined(__clang__) || !defined(_MSC_VER)
#define PS2X_IOP_INLINE_LAMBDA __attribute__((always_inline))
#else
#define PS2X_IOP_INLINE_LAMBDA [[msvc::forceinline]]
#endif

namespace ps2x::iop::detail
{
    inline void IopCpuCore::writeRegister(IopCpuState &cpu, uint32_t reg, uint32_t value, uint32_t &writtenReg)
    {
        if (reg == 0u)
            return;
        cpu.gpr[reg] = value;
        writtenReg = reg;
    }

    inline void IopCpuCore::scheduleLoad(uint32_t reg, uint32_t value, bool &scheduled, uint32_t &scheduledReg, uint32_t &scheduledValue)
    {
        if (reg == 0u)
            return;
        scheduled = true;
        scheduledReg = reg;
        scheduledValue = value;
    }

    // ADD, ADDI and SUB trap instead of writing a result outside 32 bits.
    constexpr bool overflows(int64_t result)
    {
        return result > std::numeric_limits<int32_t>::max() || result < std::numeric_limits<int32_t>::min();
    }

    // True for an instruction that only touches the registers and RAM: it cannot reach a device,
    // an import, or anything else that looks at the clock or changes what is due.
    PS2X_IOP_FORCEINLINE bool staysInRam(const IopCpuState &cpu, uint32_t instruction)
    {
        // One bit per opcode: branches, jumps and arithmetic; then loads and stores.
        constexpr uint64_t kRegisters = 0xFFFEull;
        constexpr uint64_t kMemory = (0x7Full << 0x20u) | (0xFull << 0x28u) | (1ull << 0x2Eu);
        const uint64_t bit = 1ull << (instruction >> 26u);
        if ((bit & kRegisters) != 0u)
            return true;
        if ((bit & kMemory) != 0u)
        {
            const uint32_t address = cpu.gpr[(instruction >> 21u) & 31u] + static_cast<uint32_t>(static_cast<int16_t>(instruction));
            return IopMemory::physicalAddress(address) < IopMemory::RamSize - 3u;
        }
        // SPECIAL, but for SYSCALL and BREAK.
        const uint32_t funct = instruction & 63u;
        return bit == 1u && funct != 0x0Cu && funct != 0x0Du;
    }

    PS2X_IOP_FORCEINLINE bool IopCpuCore::executeInstruction(IopCpuState &cpu, uint32_t instruction)
    {
        const uint32_t pc = cpu.pc;
        const bool wasDelaySlot = cpu.branchPending;
        const uint32_t priorBranchTarget = cpu.branchTarget;

        cpu.branchPending = false;
        cpu.exception = false;
        cpu.yielded = false;

        const uint32_t opcode = instruction >> 26u;
        const uint32_t rs = (instruction >> 21u) & 31u;
        const uint32_t rt = (instruction >> 16u) & 31u;
        const uint32_t rd = (instruction >> 11u) & 31u;
        const uint32_t sa = (instruction >> 6u) & 31u;
        const uint32_t funct = instruction & 63u;
        const uint32_t imm = instruction & 0xFFFFu;
        const int32_t simm = static_cast<int16_t>(imm);
        const uint32_t nextPc = pc + 4u;

        uint32_t writtenReg = 0u;
        bool scheduledLoad = false;
        uint32_t scheduledReg = 0u;
        uint32_t scheduledValue = 0u;
        bool newBranch = false;
        uint32_t newBranchTarget = 0u;

        auto branch = [&](bool condition)
        {
            if (condition)
            {
                newBranch = true;
                newBranchTarget = nextPc + (static_cast<uint32_t>(simm) << 2u);
            }
        };
        auto write = [&](uint32_t reg, uint32_t value)
        {
            writeRegister(cpu, reg, value, writtenReg);
        };
        auto load = [&](uint32_t reg, uint32_t value)
        {
            scheduleLoad(reg, value, scheduledLoad, scheduledReg, scheduledValue);
        };

        // TODO kill this magic number and make it a constant somewhere
        switch (opcode)
        {
        case 0x00:
            switch (funct)
            {
            case 0x00:
                write(rd, cpu.gpr[rt] << sa);
                break;
            case 0x02:
                write(rd, cpu.gpr[rt] >> sa);
                break;
            case 0x03:
                write(rd, static_cast<uint32_t>(static_cast<int32_t>(cpu.gpr[rt]) >> sa));
                break;
            case 0x04:
                write(rd, cpu.gpr[rt] << (cpu.gpr[rs] & 31u));
                break;
            case 0x06:
                write(rd, cpu.gpr[rt] >> (cpu.gpr[rs] & 31u));
                break;
            case 0x07:
                write(rd, static_cast<uint32_t>(static_cast<int32_t>(cpu.gpr[rt]) >> (cpu.gpr[rs] & 31u)));
                break;
            case 0x08:
                newBranch = true;
                newBranchTarget = cpu.gpr[rs];
                break;
            case 0x09:
                newBranch = true;
                newBranchTarget = cpu.gpr[rs]; // before the write: both may be the same register
                write(rd ? rd : 31u, pc + 8u);
                break;
            case 0x0C:
                raiseException(cpu, 8u, pc, wasDelaySlot);
                break;
            case 0x0D:
                raiseException(cpu, 9u, pc, wasDelaySlot);
                break;
            case 0x10:
                write(rd, cpu.hi);
                break;
            case 0x11:
                cpu.hi = cpu.gpr[rs];
                break;
            case 0x12:
                write(rd, cpu.lo);
                break;
            case 0x13:
                cpu.lo = cpu.gpr[rs];
                break;
            case 0x18:
            {
                const int64_t result = static_cast<int64_t>(static_cast<int32_t>(cpu.gpr[rs])) * static_cast<int64_t>(static_cast<int32_t>(cpu.gpr[rt]));
                cpu.lo = static_cast<uint32_t>(result);
                cpu.hi = static_cast<uint32_t>(static_cast<uint64_t>(result) >> 32u);
                break;
            }
            case 0x19:
            {
                const uint64_t result = static_cast<uint64_t>(cpu.gpr[rs]) * cpu.gpr[rt];
                cpu.lo = static_cast<uint32_t>(result);
                cpu.hi = static_cast<uint32_t>(result >> 32u);
                break;
            }
            case 0x1A:
            {
                const int32_t lhs = static_cast<int32_t>(cpu.gpr[rs]);
                const int32_t rhs = static_cast<int32_t>(cpu.gpr[rt]);
                if (rhs == 0)
                {
                    cpu.lo = lhs >= 0 ? 0xFFFFFFFFu : 1u;
                    cpu.hi = static_cast<uint32_t>(lhs);
                }
                else if (lhs == std::numeric_limits<int32_t>::min() && rhs == -1)
                {
                    cpu.lo = static_cast<uint32_t>(lhs);
                    cpu.hi = 0u;
                }
                else
                {
                    cpu.lo = static_cast<uint32_t>(lhs / rhs);
                    cpu.hi = static_cast<uint32_t>(lhs % rhs);
                }
                break;
            }
            case 0x1B:
                if (cpu.gpr[rt] == 0u)
                {
                    cpu.lo = 0xFFFFFFFFu;
                    cpu.hi = cpu.gpr[rs];
                }
                else
                {
                    cpu.lo = cpu.gpr[rs] / cpu.gpr[rt];
                    cpu.hi = cpu.gpr[rs] % cpu.gpr[rt];
                }
                break;
            case 0x20:
            {
                const int64_t result = static_cast<int64_t>(static_cast<int32_t>(cpu.gpr[rs])) + static_cast<int32_t>(cpu.gpr[rt]);
                if (overflows(result))
                    raiseException(cpu, 12u, pc, wasDelaySlot);
                else
                    write(rd, static_cast<uint32_t>(result));
                break;
            }
            case 0x21:
                write(rd, cpu.gpr[rs] + cpu.gpr[rt]);
                break;
            case 0x22:
            {
                const int64_t result = static_cast<int64_t>(static_cast<int32_t>(cpu.gpr[rs])) - static_cast<int32_t>(cpu.gpr[rt]);
                if (overflows(result))
                    raiseException(cpu, 12u, pc, wasDelaySlot);
                else
                    write(rd, static_cast<uint32_t>(result));
                break;
            }
            case 0x23:
                write(rd, cpu.gpr[rs] - cpu.gpr[rt]);
                break;
            case 0x24:
                write(rd, cpu.gpr[rs] & cpu.gpr[rt]);
                break;
            case 0x25:
                write(rd, cpu.gpr[rs] | cpu.gpr[rt]);
                break;
            case 0x26:
                write(rd, cpu.gpr[rs] ^ cpu.gpr[rt]);
                break;
            case 0x27:
                write(rd, ~(cpu.gpr[rs] | cpu.gpr[rt]));
                break;
            case 0x2A:
                write(rd, static_cast<int32_t>(cpu.gpr[rs]) < static_cast<int32_t>(cpu.gpr[rt]) ? 1u : 0u);
                break;
            case 0x2B:
                write(rd, cpu.gpr[rs] < cpu.gpr[rt] ? 1u : 0u);
                break;
            default:
                raiseException(cpu, 10u, pc, wasDelaySlot);
                break;
            }
            break;
        case 0x01:
            switch (rt)
            {
            case 0x00:
                branch(static_cast<int32_t>(cpu.gpr[rs]) < 0);
                break;
            case 0x01:
                branch(static_cast<int32_t>(cpu.gpr[rs]) >= 0);
                break;
            case 0x10:
                write(31u, pc + 8u);
                branch(static_cast<int32_t>(cpu.gpr[rs]) < 0);
                break;
            case 0x11:
                write(31u, pc + 8u);
                branch(static_cast<int32_t>(cpu.gpr[rs]) >= 0);
                break;
            default:
                raiseException(cpu, 10u, pc, wasDelaySlot);
                break;
            }
            break;
        case 0x02:
            newBranch = true;
            newBranchTarget = (nextPc & 0xF0000000u) | ((instruction & 0x03FFFFFFu) << 2u);
            break;
        case 0x03:
            write(31u, pc + 8u);
            newBranch = true;
            newBranchTarget = (nextPc & 0xF0000000u) | ((instruction & 0x03FFFFFFu) << 2u);
            break;
        case 0x04:
            branch(cpu.gpr[rs] == cpu.gpr[rt]);
            break;
        case 0x05:
            branch(cpu.gpr[rs] != cpu.gpr[rt]);
            break;
        case 0x06:
            branch(static_cast<int32_t>(cpu.gpr[rs]) <= 0);
            break;
        case 0x07:
            branch(static_cast<int32_t>(cpu.gpr[rs]) > 0);
            break;
        case 0x08:
        {
            const int64_t result = static_cast<int64_t>(static_cast<int32_t>(cpu.gpr[rs])) + simm;
            if (overflows(result))
                raiseException(cpu, 12u, pc, wasDelaySlot);
            else
                write(rt, static_cast<uint32_t>(result));
            break;
        }
        case 0x09:
            write(rt, cpu.gpr[rs] + static_cast<uint32_t>(simm));
            break;
        case 0x0A:
            write(rt, static_cast<int32_t>(cpu.gpr[rs]) < simm ? 1u : 0u);
            break;
        case 0x0B:
            write(rt, cpu.gpr[rs] < static_cast<uint32_t>(simm) ? 1u : 0u);
            break;
        case 0x0C:
            write(rt, cpu.gpr[rs] & imm);
            break;
        case 0x0D:
            write(rt, cpu.gpr[rs] | imm);
            break;
        case 0x0E:
            write(rt, cpu.gpr[rs] ^ imm);
            break;
        case 0x0F:
            write(rt, imm << 16u);
            break;
        case 0x10:
        {
            const uint32_t copRs = rs;
            if (copRs == 0x00)
                load(rt, cpu.cop0[rd]);
            else if (copRs == 0x04)
                cpu.cop0[rd] = cpu.gpr[rt];
            else if (copRs == 0x10 && funct == 0x10)
            {
                const uint32_t status = cpu.cop0[12];
                cpu.cop0[12] = (status & ~0x0Fu) | ((status >> 2u) & 0x0Fu);
            }
            else
                raiseException(cpu, 10u, pc, wasDelaySlot);
            break;
        }
        case 0x20:
        case 0x24:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            const uint8_t value = m_memory.read8(address);
            load(rt, opcode == 0x20
                         ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(value)))
                         : value);
            break;
        }
        case 0x21:
        case 0x25:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            if (address & 1u)
            {
                raiseException(cpu, 4u, pc, wasDelaySlot, address);
                break;
            }
            const uint16_t value = m_memory.read16(address);
            load(rt, opcode == 0x21 ? static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(value))) : value);
            break;
        }
        case 0x22:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            const uint32_t memory = m_memory.read32(address & ~3u);
            const uint32_t old = cpu.gpr[rt];
            static constexpr uint32_t masks[4] = {0x00FFFFFFu, 0x0000FFFFu, 0x000000FFu, 0x00000000u};
            static constexpr uint32_t shifts[4] = {24u, 16u, 8u, 0u};
            load(rt, (old & masks[address & 3u]) | (memory << shifts[address & 3u]));
            break;
        }
        case 0x23:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            if (address & 3u)
            {
                raiseException(cpu, 4u, pc, wasDelaySlot, address);
                break;
            }
            load(rt, m_memory.read32(address));
            break;
        }
        case 0x26:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            const uint32_t memory = m_memory.read32(address & ~3u);
            const uint32_t old = cpu.gpr[rt];
            static constexpr uint32_t masks[4] = {0x00000000u, 0xFF000000u, 0xFFFF0000u, 0xFFFFFF00u};
            static constexpr uint32_t shifts[4] = {0u, 8u, 16u, 24u};
            load(rt, (old & masks[address & 3u]) | (memory >> shifts[address & 3u]));
            break;
        }
        case 0x28:
            m_memory.write8(cpu.gpr[rs] + static_cast<uint32_t>(simm), static_cast<uint8_t>(cpu.gpr[rt]));
            break;
        case 0x29:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            if (address & 1u)
            {
                raiseException(cpu, 5u, pc, wasDelaySlot, address);
                break;
            }
            m_memory.write16(address, static_cast<uint16_t>(cpu.gpr[rt]));
            break;
        }
        case 0x2A:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            const uint32_t aligned = address & ~3u;
            const uint32_t old = m_memory.read32(aligned);
            const uint32_t value = cpu.gpr[rt];
            uint32_t result = old;
            switch (address & 3u)
            {
            case 0u:
                result = (old & 0xFFFFFF00u) | (value >> 24u);
                break;
            case 1u:
                result = (old & 0xFFFF0000u) | (value >> 16u);
                break;
            case 2u:
                result = (old & 0xFF000000u) | (value >> 8u);
                break;
            case 3u:
                result = value;
                break;
            }
            m_memory.write32(aligned, result);
            break;
        }
        case 0x2B:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            if (address & 3u)
            {
                raiseException(cpu, 5u, pc, wasDelaySlot, address);
                break;
            }
            m_memory.write32(address, cpu.gpr[rt]);
            break;
        }
        case 0x2E:
        {
            const uint32_t address = cpu.gpr[rs] + static_cast<uint32_t>(simm);
            const uint32_t aligned = address & ~3u;
            const uint32_t old = m_memory.read32(aligned);
            const uint32_t value = cpu.gpr[rt];
            uint32_t result = old;
            switch (address & 3u)
            {
            case 0u:
                result = value;
                break;
            case 1u:
                result = (old & 0x000000FFu) | (value << 8u);
                break;
            case 2u:
                result = (old & 0x0000FFFFu) | (value << 16u);
                break;
            case 3u:
                result = (old & 0x00FFFFFFu) | (value << 24u);
                break;
            }
            m_memory.write32(aligned, result);
            break;
        }
        default:
            raiseException(cpu, 10u, pc, wasDelaySlot);
            break;
        }

        cpu.gpr[0] = 0u;
        if (cpu.exception)
            return !cpu.stopped;

        if (cpu.pendingLoad)
        {
            if (cpu.pendingLoadReg != 0u && cpu.pendingLoadReg != writtenReg)
                cpu.gpr[cpu.pendingLoadReg] = cpu.pendingLoadValue;
            cpu.pendingLoad = false;
        }
        if (scheduledLoad)
        {
            cpu.pendingLoad = true;
            cpu.pendingLoadReg = scheduledReg;
            cpu.pendingLoadValue = scheduledValue;
        }
        cpu.gpr[0] = 0u;

        if (wasDelaySlot)
        {
            cpu.pc = priorBranchTarget;
            cpu.branchPending = false;
        }
        else
        {
            cpu.pc = nextPc;
            cpu.branchPending = newBranch;
            cpu.branchTarget = newBranchTarget;
        }
        return !cpu.stopped;
    }
    // executeInstruction leaves the program counter, the branch and the load in progress in `cpu` after
    // every instruction; here they stay in host registers, and each case finishes its own work. A result
    // is written after the load in progress lands, so the instruction that follows a load reads the old
    // value and its own result wins.
    inline uint64_t IopCpuCore::runCommon(IopCpuState &cpu, uint64_t limit)
    {
        // Code addresses are checked where they are chosen: a run from one is at most kLongest instructions.
        constexpr uint64_t kLongest = 4096u;
        const auto runnable = [](uint32_t address)
        { return IopMemory::physicalAddress(address) < IopMemory::RamSize - 4u * (kLongest + 2u) && (address & 3u) == 0u; };

        uint32_t pc = cpu.pc;
        uint32_t next = cpu.branchPending ? cpu.branchTarget : pc + 4u;
        // `next != pc + 4` says "in a delay slot": a branch to the instruction after its delay slot is not for here.
        if (!runnable(pc) || !runnable(next) || (cpu.branchPending && next == pc + 4u))
            return 0u;
        limit = std::min(limit, kLongest);
        uint64_t left = limit;
        uint64_t branchLeft = cpu.branchPending ? limit + 1u : limit + 2u; // `left` at the last taken branch
        uint32_t branchTarget = cpu.branchTarget;

        uint8_t *const ram = m_memory.ramBytes();
        uint32_t *const gpr = cpu.gpr.data();
        uint32_t loadReg = cpu.pendingLoad ? cpu.pendingLoadReg : 0u;
        uint32_t loadValue = cpu.pendingLoadValue;
        uint32_t lastLoadReg = cpu.pendingLoadReg;

        for (; left != 0u; --left)
        {
            uint32_t instruction;
            std::memcpy(&instruction, ram + IopMemory::physicalAddress(pc), sizeof(instruction));
            const uint32_t opcode = instruction >> 26u;
            const auto rt = [&]() PS2X_IOP_INLINE_LAMBDA { return (instruction >> 16u) & 31u; };
            const auto rd = [&]() PS2X_IOP_INLINE_LAMBDA { return (instruction >> 11u) & 31u; };
            const auto sa = [&]() PS2X_IOP_INLINE_LAMBDA { return (instruction >> 6u) & 31u; };
            const auto a = [&]() PS2X_IOP_INLINE_LAMBDA { return gpr[(instruction >> 21u) & 31u]; };
            const auto b = [&]() PS2X_IOP_INLINE_LAMBDA { return gpr[(instruction >> 16u) & 31u]; };
            const auto imm = [&]() PS2X_IOP_INLINE_LAMBDA { return instruction & 0xFFFFu; };
            const auto simm = [&]() PS2X_IOP_INLINE_LAMBDA { return static_cast<uint32_t>(static_cast<int16_t>(instruction)); };

            const auto finish = [&](uint32_t reg, uint32_t value) PS2X_IOP_INLINE_LAMBDA
            {
                gpr[loadReg] = loadValue;
                gpr[reg] = value;
                gpr[0] = 0u;
                loadReg = 0u;
                pc = next;
                next += 4u;
            };
            const auto finishLoad = [&](uint32_t value) PS2X_IOP_INLINE_LAMBDA
            {
                const uint32_t reg = rt();
                finish(0u, 0u);
                if (reg != 0u)
                {
                    loadReg = lastLoadReg = reg;
                    loadValue = value;
                }
            };
            // False: in a delay slot, or to the instruction after its own, or out of RAM.
            const auto finishJump = [&](uint32_t target, uint32_t reg, uint32_t value) PS2X_IOP_INLINE_LAMBDA
            {
                if (next != pc + 4u || target == next + 4u || !runnable(target))
                    return false;
                finish(reg, value);
                next = target;
                branchLeft = left;
                branchTarget = target;
                return true;
            };
            const auto branch = [&](bool taken) PS2X_IOP_INLINE_LAMBDA
            {
                if (taken)
                    return finishJump(pc + 4u + (simm() << 2u), 0u, 0u);
                finish(0u, 0u);
                return true;
            };
            const auto address = [&]() PS2X_IOP_INLINE_LAMBDA { return IopMemory::physicalAddress(a() + simm()); };
            const auto inRam = [&](uint32_t at, uint32_t size) PS2X_IOP_INLINE_LAMBDA { return at < IopMemory::RamSize - 3u && (at & (size - 1u)) == 0u; };
            const auto load = [&](auto &value) PS2X_IOP_INLINE_LAMBDA
            {
                const uint32_t at = address();
                if (!inRam(at, sizeof(value)))
                    return false;
                std::memcpy(&value, ram + at, sizeof(value));
                return true;
            };
            const auto store = [&](auto value) PS2X_IOP_INLINE_LAMBDA
            {
                const uint32_t at = address();
                if (!inRam(at, sizeof(value)))
                    return false;
                std::memcpy(ram + at, &value, sizeof(value));
                std::memset(m_memory.ownedBytes() + at, 1, sizeof(value));
                finish(0u, 0u);
                return true;
            };

            switch (opcode != 0u ? opcode : 64u + (instruction & 63u))
            {
            case 64u + 0x00u: finish(rd(), b() << sa()); continue;
            case 64u + 0x02u: finish(rd(), b() >> sa()); continue;
            case 64u + 0x03u: finish(rd(), static_cast<uint32_t>(static_cast<int32_t>(b()) >> sa())); continue;
            case 64u + 0x04u: finish(rd(), b() << (a() & 31u)); continue;
            case 64u + 0x06u: finish(rd(), b() >> (a() & 31u)); continue;
            case 64u + 0x07u: finish(rd(), static_cast<uint32_t>(static_cast<int32_t>(b()) >> (a() & 31u))); continue;
            case 64u + 0x08u:
                // jr $ra then li $zero is an import stub, for the caller.
                if (instruction == 0x03E00008u)
                {
                    uint32_t after;
                    std::memcpy(&after, ram + IopMemory::physicalAddress(pc) + 4u, sizeof(after));
                    if ((after & 0xFFFF0000u) == 0x24000000u)
                        break;
                }
                if (!finishJump(a(), 0u, 0u))
                    break;
                continue;
            case 64u + 0x09u:
                if (!finishJump(a(), rd() != 0u ? rd() : 31u, pc + 8u))
                    break;
                continue;
            case 64u + 0x10u: finish(rd(), cpu.hi); continue;
            case 64u + 0x11u: cpu.hi = a(); finish(0u, 0u); continue;
            case 64u + 0x12u: finish(rd(), cpu.lo); continue;
            case 64u + 0x13u: cpu.lo = a(); finish(0u, 0u); continue;
            case 64u + 0x18u:
            {
                const int64_t product = static_cast<int64_t>(static_cast<int32_t>(a())) * static_cast<int32_t>(b());
                cpu.lo = static_cast<uint32_t>(product);
                cpu.hi = static_cast<uint32_t>(static_cast<uint64_t>(product) >> 32u);
                finish(0u, 0u);
                continue;
            }
            case 64u + 0x19u:
            {
                const uint64_t product = static_cast<uint64_t>(a()) * b();
                cpu.lo = static_cast<uint32_t>(product);
                cpu.hi = static_cast<uint32_t>(product >> 32u);
                finish(0u, 0u);
                continue;
            }
            case 64u + 0x21u: finish(rd(), a() + b()); continue;
            case 64u + 0x23u: finish(rd(), a() - b()); continue;
            case 64u + 0x24u: finish(rd(), a() & b()); continue;
            case 64u + 0x25u: finish(rd(), a() | b()); continue;
            case 64u + 0x26u: finish(rd(), a() ^ b()); continue;
            case 64u + 0x27u: finish(rd(), ~(a() | b())); continue;
            case 64u + 0x2Au: finish(rd(), static_cast<int32_t>(a()) < static_cast<int32_t>(b()) ? 1u : 0u); continue;
            case 64u + 0x2Bu: finish(rd(), a() < b() ? 1u : 0u); continue;
            case 0x01u:
                if (rt() > 1u || !branch((static_cast<int32_t>(a()) < 0) == (rt() == 0u)))
                    break;
                continue;
            case 0x02u:
            case 0x03u:
                if (!finishJump(((pc + 4u) & 0xF0000000u) | ((instruction & 0x03FFFFFFu) << 2u), opcode == 0x03u ? 31u : 0u, pc + 8u))
                    break;
                continue;
            case 0x04u:
                if (!branch(a() == b()))
                    break;
                continue;
            case 0x05u:
                if (!branch(a() != b()))
                    break;
                continue;
            case 0x06u:
                if (!branch(static_cast<int32_t>(a()) <= 0))
                    break;
                continue;
            case 0x07u:
                if (!branch(static_cast<int32_t>(a()) > 0))
                    break;
                continue;
            case 0x09u: finish(rt(), a() + simm()); continue;
            case 0x0Au: finish(rt(), static_cast<int32_t>(a()) < static_cast<int32_t>(simm()) ? 1u : 0u); continue;
            case 0x0Bu: finish(rt(), a() < simm() ? 1u : 0u); continue;
            case 0x0Cu: finish(rt(), a() & imm()); continue;
            case 0x0Du: finish(rt(), a() | imm()); continue;
            case 0x0Eu: finish(rt(), a() ^ imm()); continue;
            case 0x0Fu: finish(rt(), imm() << 16u); continue;
            case 0x20u:
                if (int8_t value; load(value))
                {
                    finishLoad(static_cast<uint32_t>(value));
                    continue;
                }
                break;
            case 0x24u:
                if (uint8_t value; load(value))
                {
                    finishLoad(value);
                    continue;
                }
                break;
            case 0x21u:
                if (int16_t value; load(value))
                {
                    finishLoad(static_cast<uint32_t>(value));
                    continue;
                }
                break;
            case 0x25u:
                if (uint16_t value; load(value))
                {
                    finishLoad(value);
                    continue;
                }
                break;
            case 0x23u:
                if (uint32_t value; load(value))
                {
                    finishLoad(value);
                    continue;
                }
                break;
            case 0x28u:
                if (!store(static_cast<uint8_t>(b())))
                    break;
                continue;
            case 0x29u:
                if (!store(static_cast<uint16_t>(b())))
                    break;
                continue;
            case 0x2Bu:
                if (!store(b()))
                    break;
                continue;
            default:
                break;
            }
            break; // for executeInstruction
        }
        const uint64_t done = limit - left;
        if (done == 0u)
            return 0u;
        cpu.pc = pc;
        cpu.branchPending = next != pc + 4u;
        cpu.branchTarget = branchLeft - left <= 2u ? branchTarget : 0u; // the branch, or its delay slot, came last
        cpu.pendingLoad = loadReg != 0u;
        cpu.pendingLoadReg = lastLoadReg;
        cpu.pendingLoadValue = loadValue;
        cpu.exception = false;
        cpu.yielded = false;
        return done;
    }
}
