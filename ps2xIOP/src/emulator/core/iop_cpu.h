#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace ps2x::iop::detail
{
    class IopMemory;

    struct IopCpuState
    {
        std::array<uint32_t, 32> gpr{};
        uint32_t hi = 0;
        uint32_t lo = 0;
        uint32_t pc = 0;
        std::array<uint32_t, 32> cop0{};
        uint32_t pendingLoadReg = 0;
        uint32_t pendingLoadValue = 0;
        bool pendingLoad = false;
        bool branchPending = false;
        uint32_t branchTarget = 0;
        bool stopped = false;
        bool yielded = false;
        bool exception = false;
    };

    class IopCpuCore
    {
    public:
        explicit IopCpuCore(IopMemory &memory) noexcept;

        // `instruction` is the word at cpu.pc, which the caller has already read. Defined in iop_cpu_execute.h.
        [[nodiscard]] inline bool executeInstruction(IopCpuState &cpu, uint32_t instruction);
        // Runs up to `limit` common instructions that touch only registers and RAM, with executeInstruction's results,
        // and stops before any other one. Returns how many it ran.
        [[nodiscard]] inline uint64_t runCommon(IopCpuState &cpu, uint64_t limit);
        void raiseException(IopCpuState &cpu, uint32_t code, uint32_t faultPc, bool delaySlot, std::optional<uint32_t> badAddress = std::nullopt) const;

    private:
        static inline void writeRegister(IopCpuState &cpu, uint32_t reg, uint32_t value, uint32_t &writtenReg);
        static inline void scheduleLoad(uint32_t reg, uint32_t value, bool &scheduled, uint32_t &scheduledReg, uint32_t &scheduledValue);

        IopMemory &m_memory;
    };
}
