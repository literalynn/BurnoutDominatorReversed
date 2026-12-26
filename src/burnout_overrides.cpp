// Burnout Dominator runtime bindings, for every version of the game in project.json.
//
// The ELF is stripped. Sony SDK library functions statically linked into it are
// identified by address (see docs/SDK_FUNCTIONS.md for the evidence of each one)
// and routed to the runtime's implementations of the same SDK calls, which talk
// to the emulated IOP, the original disc image and the host devices.
//
// Only functions whose identity is established are listed. Game code is never
// replaced here, and no binding returns a fabricated success.
#include "game_overrides.h"
#include "ps2_runtime.h"
#include "runtime/ps2_rom_device.h"

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr uint32_t kEntry = 0x00100008;

struct Binding {
    uint32_t address; // in the European version
    const char* handler;
};

// clang-format off
constexpr Binding kBindings[] = {
    // libsif (EE side of the SIF RPC/command protocol)
    {0x003AF8D8, "sceSifInitCmd"},
    {0x003B0020, "sceSifInitRpc"},
    {0x003B0668, "sceSifBindRpc"},
    {0x003B0848, "sceSifCallRpc"},
    {0x003B2320, "sceSifSyncIop"},
    {0x003B2370, "sceSifRebootIop"},
    // libsif commands. sceSifInitCmd is bound, so the guest command tables,
    // its receive buffer and the IOP buffer address are never set up: every
    // entry point that uses them goes to the runtime, which delivers commands
    // to the IOP handlers and IOP replies to the handlers registered here.
    {0x003AFB58, "sceSifExitCmd"},
    {0x003AFB90, "sceSifSetCmdBuffer"},
    {0x003AFBA8, "sceSifAddCmdHandler"},
    {0x003AFC20, "sceSifRemoveCmdHandler"},
    {0x003AFDA8, "sceSifSendCmd"},
    // isceSifSendCmd: same arguments; the runtime's SIF transfers complete
    // synchronously, so the interrupt-context variant is the same call.
    {0x003AFDE8, "sceSifSendCmd"},
    {0x003AF8B0, "sceSifGetSreg"},

    // loadfile (SID 0x80000006): wrapper of _SifLoadModule(path, argc, argv, &res, 0)
    {0x003B2180, "sceSifLoadModule"},
    {0x003B1EA8, "sceSifSearchModuleByName"}, // rpc 9, send {name[252]}, reply {module id}

    // iopheap (SID 0x80000003)
    {0x003B1B48, "sceSifInitIopHeap"},
    {0x003B1BD0, "sceSifAllocSysMemory"}, // rpc 4, send {size, mode, addr}
    {0x003B1C50, "sceSifFreeIopHeap"},    // rpc 2, send {addr}

    // fileio (SID 0x80000001, served by FILEIO from IOPRP300.IMG, which the
    // emulated IOP does not run). Its only callers, 0x379908 and 0x38AFE0,
    // read rom0:ROMVER; the second is reached at boot through
    // main 0x21B3F8 -> 0x207820 -> 0x1B48F8 -> 0x1E6EB8 -> 0x38B0F8 -> 0x38AFE0.
    {0x003B1468, "sceOpen"},  // uses SceStdioOpenSema, called as (path, 1)
    {0x003B16F8, "sceClose"}, // uses SceStdioCloseSema
    {0x003B1878, "sceRead"},  // uses SceStdioReadSema, called as (fd, buf, n)

    // libcdvd (cdvdfsv SIDs 0x80000592 init, 0x80000593 S-cmd, 0x8000059A/C disk ready)
    {0x00377CA0, "sceCdInit"},
    {0x00378458, "sceCdGetDiskType"}, // S-cmd 3, -1 mapped to 0
    {0x00378480, "sceCdMmode"},       // S-cmd 0x22
    {0x003781A0, "sceCdDiskReady"},   // falls back to the 0x8000059A variant at 0x377F88
    {0x00378558, "sceCdReadClock"},   // S-cmd 1, 16-byte reply, callers decode BCD
    // Internal entry points, only called from the functions above. Bound too
    // so that no path can reach the guest S-cmd and DiskReady bind loops.
    {0x00377F88, "sceCdDiskReady"},   // old-protocol DiskReady (SID 0x8000059A)
    {0x003783C0, "sceCdGetDiskType"}, // S-cmd 3 core, without the -1 -> 0 mapping
    {0x00377AD8, "sceCdSyncS"},       // polls sceSifCheckStatRpc on the S-cmd client

    // libmc 3020 (marker 0x3E36C0), client of MCSERV (SID 0x80000400) at 0x1F76100.
    // Every entry point goes to the runtime's memory card, stored in host files
    // under --save: MCSERV and MCMAN would need a SIO2 memory card device that
    // the emulated IOP does not have, and sceMcGetInfo never completed (run 18).
    // Requests are NOWAIT RPCs with the same packet layout as the SDK; results
    // come back through sceMcSync, like on the console.
    {0x003B4E28, "sceMcInit"},        // creates the two libmc semaphores, binds SID 0x80000400, rpc 0xFE
    {0x003B5050, "sceMcEnd"},         // sceMcSync, then deletes both semaphores
    {0x003B5700, "sceMcSync"},        // (mode, *cmd, *result), current command at 0x3E36D0
    {0x003B5820, "sceMcGetInfo"},     // rpc 1 (port, slot, *type, *free, *format)
    {0x003B50C0, "sceMcOpen"},        // rpc 2 (port, slot, name, mode)
    {0x003B51E8, "sceMcMkdir"},       // sceMcOpen(port, slot, name, 0x40), command 0xB
    {0x003B5220, "sceMcClose"},       // rpc 3 (fd)
    {0x003B52E0, "sceMcSeek"},        // rpc 4 (fd, offset, origin)
    {0x003B5470, "sceMcRead"},        // rpc 5 (fd, buffer, size)
    {0x003B5588, "sceMcWrite"},       // rpc 6 (fd, buffer, size)
    {0x003B5EB0, "sceMcFlush"},       // rpc 0xA (fd)
    {0x003B5B80, "sceMcChdir"},       // rpc 0xC (port, slot, path, current dir)
    {0x003B59A0, "sceMcGetDir"},      // rpc 0xD (port, slot, name, mode, max entries, table)
    {0x003B5F70, "sceMcSetFileInfo"}, // rpc 0xE (port, slot, name, info, flags)
    {0x003B5D90, "sceMcDelete"},      // rpc 0xF (port, slot, name)
    {0x003B5CC0, "sceMcFormat"},      // rpc 0x10 (port, slot)
};
// clang-format on

// The Asian and Korean versions have the same SDK, linked in another order: these functions are `by` bytes further.
// The same ranges as project.json's "moved", which tests/python/test_versions.py checks.
struct Moved {
    uint32_t start, end;
    int32_t by;
};
constexpr Moved kMovedInAsia[] = {
    {0x003A1B58, 0x003ACBC0, 7800},
    {0x003ACBC0, 0x003B47E8, 7808},
    {0x003B47E8, 0x003B6660, -76944},
    {0x003B6660, 0x003BEB28, 8},
};

uint32_t movedInAsia(uint32_t address) {
    for (const Moved& moved : kMovedInAsia)
        if (address >= moved.start && address < moved.end) return address + moved.by;
    return address;
}

uint32_t asInEurope(uint32_t address) { return address; }

// rom0:ROMVER as a console stores it: "VVVVRTYYYYMMDD" (R: the region), '\n' and a
// NUL, 16 bytes in the ROMDIR. The runtime's default file holds only the 14
// visible characters. 0x379908 reads the file one byte at a time up to the NUL
// and parses the 9 bytes before it as a date (> 20010608), so a missing
// terminator makes it read past the end of the file.
bool addRomProfile(const char* elfName, uint32_t crc32, char region) {
    std::string romVersion = "0200EC20040614\n";
    romVersion[4] = region;
    PS2RomProfile profile;
    profile.id = std::string("burnout-dominator-") + elfName;
    profile.provider = "burnout";
    profile.matcher = {elfName, kEntry, crc32};
    profile.files["ROMVER"] = std::vector<uint8_t>(romVersion.c_str(), romVersion.c_str() + romVersion.size() + 1);
    PS2RomDevice::registerProfile(std::move(profile));
    return true;
}

template <uint32_t (*Address)(uint32_t)>
void apply(PS2Runtime& runtime) {
    unsigned bound = 0;
    for (const Binding& binding : kBindings) {
        const uint32_t address = Address(binding.address);
        if (ps2_game_overrides::bindAddressHandler(runtime, address, binding.handler))
            ++bound;
        else
            std::cerr << "[BDR] could not bind " << binding.handler << " at 0x" << std::hex
                      << address << std::dec << '\n';
    }
    std::cout << "[BDR] bound " << bound << '/' << std::size(kBindings) << " SDK functions\n";
}
} // namespace

// One line for each version: its executable, that file's CRC32, its console's region and where its SDK is.
#define BURNOUT_VERSION(NAME, ELF_NAME, CRC32, ROM_REGION, ADDRESS)                                     \
    [[maybe_unused]] static const bool PS2_GAME_OVERRIDE_JOIN(kRomProfile_, __LINE__) =                  \
        addRomProfile(ELF_NAME, CRC32, ROM_REGION);                                                      \
    PS2_REGISTER_GAME_OVERRIDE("Burnout Dominator " NAME, ELF_NAME, kEntry, CRC32, apply<ADDRESS>)

BURNOUT_VERSION("Europe", "SLES_546.27", 0xC804E2C1, 'E', asInEurope)
BURNOUT_VERSION("USA", "SLUS_215.96", 0xE352F1D5, 'A', asInEurope)
BURNOUT_VERSION("Japan", "SLPM_667.39", 0x1BECCD76, 'J', asInEurope)
BURNOUT_VERSION("Asia", "SLAJ_250.94", 0x3FD6512B, 'H', movedInAsia)
BURNOUT_VERSION("Korea", "SLKA_252.60", 0xD540DC1E, 'H', movedInAsia)
