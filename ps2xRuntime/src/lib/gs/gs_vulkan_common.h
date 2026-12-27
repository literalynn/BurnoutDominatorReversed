// What the two Vulkan GS backends share: gs_parallel_backend.cpp and gs_hardware_backend.cpp.
#pragma once

#include "runtime/gs/gs_types.h"
#include "runtime/ps2_memory.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gs_vulkan
{
    // Before the Vulkan instance is made. One of the overlay and capture layers installed for every program (OBS, Medal,
    // Steam, ReShade...) crashed in the first render pass (issue #19), and these programs know the window by its OpenGL,
    // which shows the frames when they are there (direct_display.cpp). The loader leaves them out of this process, but for the GPU
    // drivers' own (NVIDIA's and AMD's choose the GPU on laptops), unless the player set these.
    inline void leaveOutOverlayLayers()
    {
        if (std::getenv("VK_LOADER_LAYERS_DISABLE") || std::getenv("VK_LOADER_LAYERS_ALLOW"))
            return;
        static const char *const kAllowed = "VK_LAYER_NV_*,VK_LAYER_AMD_*,VK_LAYER_MESA_device_select";
#ifdef _WIN32
        _putenv_s("VK_LOADER_LAYERS_DISABLE", "~implicit~");
        _putenv_s("VK_LOADER_LAYERS_ALLOW", kAllowed);
#else
        setenv("VK_LOADER_LAYERS_DISABLE", "~implicit~", 0);
        setenv("VK_LOADER_LAYERS_ALLOW", kAllowed, 0);
#endif
    }

    // SIGNAL, FINISH and LABEL, as the GS writes them to the privileged registers.
    inline void signal(GSRegisters &priv, uint64_t value)
    {
        const auto mask = uint32_t(value >> 32);
        const auto id = (uint32_t(priv.siglblid) & ~mask) | (uint32_t(value) & mask);
        priv.siglblid = (priv.siglblid & 0xffffffff00000000ull) | id;
        priv.csr.fetch_or(1);
    }
    inline void finish(GSRegisters &priv)
    {
        priv.csr.fetch_or(2);
    }
    inline void label(GSRegisters &priv, uint64_t value)
    {
        const auto mask = uint32_t(value >> 32);
        const auto id = (uint32_t(priv.siglblid >> 32) & ~mask) | (uint32_t(value) & mask);
        priv.siglblid = (uint64_t(id) << 32) | uint32_t(priv.siglblid);
    }

    // BDR_FRAME_HASH=1 prints a hash of every frame read back: two builds' lists check a renderer change pixel for
    // pixel (which frames a run presents varies, their pictures not).
    inline void printFrameHash(const PresentationFrame &frame)
    {
        static const bool hashFrames = std::getenv("BDR_FRAME_HASH") != nullptr;
        if (!hashFrames || !frame)
            return;
        const uint8_t *pixels = frame.view ? frame.view.get() : frame.pixels.data();
        const size_t bytes = size_t(frame.width) * frame.height * 4;
        uint64_t hash = 1469598103934665603ull, word = 0;
        for (size_t i = 0; i + 8 <= bytes; i += 8)
        {
            std::memcpy(&word, pixels + i, 8);
            hash = (hash ^ word) * 1099511628211ull;
        }
        std::printf("[frame-hash] %ux%u %016llx\n", frame.width, frame.height, static_cast<unsigned long long>(hash));
    }
}
