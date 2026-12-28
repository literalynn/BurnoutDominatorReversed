#pragma once

#include <cstdint>

namespace ps2x::iop
{
    class IopHost;
}

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopKernel;

    class IopVblank
    {
    public:
        IopVblank(const IopHost &host, IopKernel &kernel) noexcept;

        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle);

    private:
        const IopHost &m_host;
        IopKernel &m_kernel;
    };
}
