#ifndef PS2RECOMP_GUEST_PC_USE_H
#define PS2RECOMP_GUEST_PC_USE_H

#include <string_view>

namespace ps2recomp
{
    // Whether translated code needs to know where it is, for the exception it may raise.
    enum class GuestPcUse
    {
        None,       // registers only
        SlowAccess, // READn/WRITEn: they store guest_pc when the access is not plain RAM
        Always      // it calls the runtime, or sets ctx->pc itself
    };

    inline GuestPcUse guestPcUse(std::string_view code)
    {
        if (code.find("runtime") != std::string_view::npos || code.find("ctx->pc") != std::string_view::npos)
        {
            return GuestPcUse::Always;
        }

        constexpr std::string_view fast = "FAST_";
        for (const std::string_view access : {std::string_view("READ"), std::string_view("WRITE")})
        {
            for (size_t at = code.find(access); at != std::string_view::npos; at = code.find(access, at + 1u))
            {
                if (at < fast.size() || code.substr(at - fast.size(), fast.size()) != fast)
                {
                    return GuestPcUse::SlowAccess;
                }
            }
        }
        return GuestPcUse::None;
    }
}

#endif // PS2RECOMP_GUEST_PC_USE_H
