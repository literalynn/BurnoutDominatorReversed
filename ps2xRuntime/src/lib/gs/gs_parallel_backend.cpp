// GS backend on paraLLEl-GS (Arntzen Software, LGPLv3), which emulates the GS
// with Vulkan compute. Adapted from upstream PS2Recomp pull request #285; this
// version needs no window: it creates its own Vulkan device and reads the
// scanout image back to host memory, so presentation, frame dumps and headless
// runs go through the usual PresentationFrame pixels.
#include "runtime/gs/gs_parallel_backend.h"
#include "ps2x/state_archive.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/gs/ps2_gs_memory.h"
#include "runtime/adaptive_resolution.h"
#include "runtime/host_settings.h"
#include "runtime/shared_frames.h"
#include "runtime/texture_pack.h"
#include "runtime/ps2_memory.h"
#include "runtime/vblank_rate.h"
#include "ps2_log.h"
#include "gs_vulkan_common.h"
#include "gs_interface.hpp"
#include "context.hpp"
#include "device.hpp"
#include "runtime/frame_queue.h"
#include "runtime/direct_display.h" // after the Vulkan headers: the backend's side too
#include "thread_id.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace ParallelGS
{
    extern bool bdr_smooth_ui; // patched into gs_interface.cpp
    extern bool bdr_dithering;
}

// Named, not anonymous: Clang names what is in an anonymous namespace after the source's path, which a profile
// recorded on another PC then does not know (cmake/ClangRelease.cmake).
namespace parallel_backend
{
    constexpr size_t VramSize = 4 * 1024 * 1024;

    uint64_t word(const void *data)
    {
        uint64_t value;
        std::memcpy(&value, data, 8);
        return value;
    }

    unsigned bitsPerPixel(unsigned psm)
    {
        switch (psm & 63)
        {
        case GS_PSM_CT24:
        case GS_PSM_Z24:
            return 24;
        case GS_PSM_CT16:
        case GS_PSM_CT16S:
        case GS_PSM_Z16:
        case GS_PSM_Z16S:
            return 16;
        case GS_PSM_T8:
        case GS_PSM_T8H:
            return 8;
        case GS_PSM_T4:
        case GS_PSM_T4HL:
        case GS_PSM_T4HH:
            return 4;
        default:
            return 32;
        }
    }

    using Reader = uint32_t (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t);
    using Writer = void (*)(uint8_t *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    struct PixelAccess
    {
        Reader read;
        Writer write;
    };

    PixelAccess pixelAccess(unsigned psm)
    {
        using namespace GSMem;
        switch (psm & 63)
        {
#define PSM(id, name) \
    case GS_PSM_##id: \
        return {Read##name, Write##name}
            PSM(CT32, CT32);
            PSM(CT24, CT24);
            PSM(CT16, CT16);
            PSM(CT16S, CT16S);
            PSM(T8, P8);
            PSM(T8H, P8H);
            PSM(T4, P4);
            PSM(T4HL, P4HL);
            PSM(T4HH, P4HH);
            PSM(Z32, Z32);
            PSM(Z24, Z24);
            PSM(Z16, Z16);
            PSM(Z16S, Z16S);
#undef PSM
        default:
            return {ReadNull, WriteNull};
        }
    }

    // A Vulkan instance and device of our own, which can show images in a window (runtime/direct_display.h) where the
    // driver allows it.
    struct VulkanDevice
    {
        bool presents = false;
        Vulkan::Context context;
        Vulkan::Device device;

        VulkanDevice()
        {
            Util::register_thread_index(0);
            gs_vulkan::leaveOutOverlayLayers();
            if (!Vulkan::Context::init_loader(nullptr))
                throw std::runtime_error("Vulkan loader unavailable");
            // Two recording threads: GsSubmit (index 0) and paraLLEl-GS's render thread (index 1).
            context.set_num_thread_indices(2);
            Vulkan::ContextCreationFlags flags = Vulkan::CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT |
                                                 Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_BUFFER_BIT;
#ifdef _WIN32
            // shortcut: no driver gets VK_EXT_descriptor_heap elsewhere, try again with a Mesa newer than 26.2: with it the
            // game crashed within seconds on Mesa 26.2's software driver (docs/CHANGES.md).
            flags |= Vulkan::CONTEXT_CREATION_ENABLE_DESCRIPTOR_HEAP_BIT;
#endif
#ifdef _WIN32
            const char *const window[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
            const char *const swapchain[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
            presents = ps2x::hostSettings().directDisplay && context.init_instance_and_device(window, 2, swapchain, 1, flags);
#endif
            if (!presents && !context.init_instance_and_device(nullptr, 0, nullptr, 0, flags))
                throw std::runtime_error("Vulkan instance or device initialization failed");
            device.set_context(context);
            // paraLLEl-GS moves to the next frame context at every submission, and FINISH
            // submits (on_finish) several times a frame: with 4 contexts the submission thread
            // waited for the GPU in the middle of frames, 24% of its time at 16 samples a pixel
            // and 144 frames a second. Present still keeps it within a frame of the GPU; 16 were
            // no faster than 8 and kept 500 MiB more of released GPU memory alive.
            device.init_frame_contexts(8);
        }
    };

    class ParallelBackend final : public GSRasterBackend, public GSDeferredReadback, private ParallelGS::SignalInterface
    {
        // Every GSInterface and Device call is serialized, presentation included.
        mutable std::recursive_mutex mutex;
        VulkanDevice vulkan;
        ps2x::TexturePack textures{ps2x::modsFolder()}; // the mods' images; gs refers to it
        mutable ParallelGS::GSInterface gs;
        GSRegisters &priv;
        // Scan-out readbacks alternate between two buffers. Present queues this frame's copy and
        // waits for it. At a VBlank rate above the console's it returns the previous frame's
        // instead, which has had a frame to land: the caller records the next frame while the
        // GPU draws this one, and every frame is shown once, one presentation later. (Before,
        // that mode never ran: showing the current frame marked both buffers read. At 144 Hz with
        // 16 samples a pixel GsSubmit waited 31% of its time for the GPU, which then waited for
        // the next frame's commands.) Showing this frame when it landed within a bound (2 or
        // 8 ms) and the previous one otherwise repeated a frame and then skipped one: up to 3
        // judders a second in a race.
        // paraLLEl-GS's render thread fills one in, behind the frame's last commands: `recorded` says
        // when. A frame shared with the window (runtime/shared_frames.h) has no buffer; one that
        // could not be made has no fence.
        struct Readback
        {
            std::shared_ptr<Vulkan::BufferHandle> buffer; // from readbackBuffers
            Vulkan::Fence fence;
            uint32_t width = 0, height = 0;
            std::future<void> recorded;
            ps2x::HandOver handedOver;
            bool pending = false; // to be returned by the next Present
        };
        Readback readbacks[2];
        unsigned readbackIndex = 0;
        // A frame read back refers to its buffer (PresentationFrame::view) instead of a copy of it,
        // and holds it: the frontend while the frame is the one shown, the window while it uploads
        // it. A buffer is written again once nothing else holds it, so three or four take turns.
        // (The copy took the GS worker about 1 ms a frame at 16 samples a pixel and high resolution,
        // a 21 MB frame, and the window copied it once more before its upload.)
        std::vector<std::shared_ptr<Vulkan::BufferHandle>> readbackBuffers;
        // At the console's rate the caller may finish the readback itself (GSDeferredReadback):
        // GsSubmit waited about 8% of a frame for the GPU on a 2-CU iGPU.
        bool deferred = false;
        int deferredReadback = -1;
        double slack = 0.0; // gpuSlack
        // Frames shared with the window instead (runtime/shared_frames.h): an image a slot.
        std::atomic<bool> shareFrames{false};
        Vulkan::ImageHandle sharedImages[ps2x::shared_frames::kSlots];
        int superSampling = 1; // the rate paraLLEl-GS renders at

        struct Lock
        {
            std::lock_guard<std::recursive_mutex> guard;
            explicit Lock(std::recursive_mutex &m) : guard(m) { Util::register_thread_index(0); }
        };

        // Transfer progress, observed from the GIF stream for GetTransferSnapshot().
        uint64_t bitblt = 0, trxreg = 0;
        GSTransferSnapshot transfer;
        size_t transferBytes = 0, uploadedBytes = 0;
        std::array<uint8_t, 8> uploadTail{};
        size_t uploadTailSize = 0;
        std::array<uint8_t, 16> fifoTail{};
        size_t fifoOffset = 16;

        void observeRegister(uint8_t addr, uint64_t value)
        {
            if (addr == GS_REG_BITBLTBUF)
                bitblt = value;
            if (addr == GS_REG_TRXREG)
                trxreg = value;
            if (addr == GS_REG_TRXDIR)
            {
                transfer = {};
                transfer.direction = value & 3;
                transfer.totalPixels = uint32_t(trxreg & 0xfff) * uint32_t((trxreg >> 32) & 0xfff);
                unsigned psm = unsigned(bitblt >> (transfer.direction == 1 ? 24 : 56)) & 63;
                transferBytes = (size_t(transfer.totalPixels) * bitsPerPixel(psm) + 7) / 8;
                transfer.localToHostPendingBytes = transfer.direction == 1 ? transferBytes : 0;
                transfer.copiedPixels = transfer.direction == 2 ? transfer.totalPixels : 0;
                uploadedBytes = uploadTailSize = 0;
                fifoOffset = fifoTail.size();
                if (transfer.direction == 1 && std::getenv("BDR_PGS_TRACE"))
                    std::printf("[pgs-readback] vsync=%llu bitbltbuf=%016llx trxreg=%016llx bytes=%zu\n",
                                (unsigned long long)priv.vsyncTick.load(), (unsigned long long)bitblt,
                                (unsigned long long)trxreg, transferBytes);
            }
            if (addr == GS_REG_HWREG)
                observeImage(8);
        }

        void observeImage(size_t bytes)
        {
            if (transfer.direction != 0)
                return;
            uploadedBytes = std::min(transferBytes, uploadedBytes + bytes);
            transfer.copiedPixels = std::min<size_t>(transfer.totalPixels, uploadedBytes * 8 / bitsPerPixel(unsigned(bitblt >> 56)));
            auto width = uint32_t(trxreg & 0xfff);
            if (width)
            {
                transfer.x = transfer.copiedPixels % width;
                transfer.y = transfer.copiedPixels / width;
            }
        }

        static bool hasAddressData(uint64_t descriptors, unsigned nreg)
        {
            for (unsigned i = 0; i < nreg; ++i)
                if (((descriptors >> (i * 4)) & 15) == 14)
                    return true;
            return false;
        }

        // Follows transfer boundaries only; paraLLEl-GS alone executes the
        // commands. Starts from its saved state for the path, so packets split
        // across DMA calls are followed correctly.
        void observeGIF(uint32_t path, const uint8_t *data, size_t size)
        {
            auto state = gs.get_gif_path(path);
            for (size_t offset = 0; offset < size;)
            {
                if (state.loop == state.tag.NLOOP)
                {
                    std::memcpy(&state.tag, data + offset, 16);
                    state.reg = state.loop = 0;
                    offset += 16;
                    continue;
                }
                unsigned nreg = state.tag.NREG ? state.tag.NREG : 16;
                if (state.tag.FLG >= 2)
                {
                    size_t count = std::min<size_t>(state.tag.NLOOP - state.loop, (size - offset) / 16);
                    observeImage(count * 16);
                    state.loop += uint32_t(count);
                    offset += count * 16;
                }
                else if (const uint64_t descriptors = word(reinterpret_cast<const uint8_t *>(&state.tag) + 8);
                         state.tag.FLG == 1 || !hasAddressData(descriptors, nreg))
                {
                    // Nothing to follow (vertex data, mostly): to the tag's end or the packet's at once.
                    // REGLIST puts two registers in a quadword; an odd count leaves the last half unused.
                    const uint64_t perQword = state.tag.FLG == 1 ? 2 : 1;
                    const uint64_t left = uint64_t(state.tag.NLOOP - state.loop) * nreg - state.reg;
                    const uint64_t quadwords = std::min<uint64_t>((left + perQword - 1) / perQword, (size - offset) / 16);
                    const uint64_t at = uint64_t(state.loop) * nreg + state.reg + std::min(left, quadwords * perQword);
                    state.loop = uint32_t(at / nreg);
                    state.reg = uint32_t(at % nreg);
                    offset += size_t(quadwords) * 16;
                }
                else
                {
                    // Only packed A+D can address the transfer registers (>= 0x50).
                    if (((descriptors >> (state.reg * 4)) & 15) == 14)
                        observeRegister(uint8_t(word(data + offset + 8) & 127), word(data + offset));
                    if (++state.reg == nreg)
                    {
                        state.reg = 0;
                        ++state.loop;
                    }
                    offset += 16;
                }
            }
        }

        // BDR_PGS_RECORD=file: every input of the backend, in order, as records
        // {char kind; uint32 id; uint32 size; bytes}: 'I' initial VRAM, 'G' GIF
        // packet (id = path), 'R' register (id = address), 'U' image data, 'P'
        // presentation. ps2x_tests replays it (BDR_PGS_REPLAY) to compare backends.
        // BDR_PGS_RECORD_FROM=N and BDR_PGS_RECORD_VSYNCS=M limit the recording
        // to VSync ticks N to N+M; it then starts with the VRAM ('I') and registers of tick N.
        void traceCall(char kind, uint32_t id, const uint8_t *data, uint32_t size)
        {
            static FILE *record = [] {
                const char *path = std::getenv("BDR_PGS_RECORD");
                return path ? std::fopen(path, "wb") : nullptr;
            }();
            if (!record)
                return;
            static const uint64_t from = std::getenv("BDR_PGS_RECORD_FROM") ? std::strtoull(std::getenv("BDR_PGS_RECORD_FROM"), nullptr, 10) : 0;
            static const uint64_t vsyncs = std::getenv("BDR_PGS_RECORD_VSYNCS") ? std::strtoull(std::getenv("BDR_PGS_RECORD_VSYNCS"), nullptr, 10) : ~0ull;
            static bool started = from == 0;
            const uint64_t tick = priv.vsyncTick.load(std::memory_order_relaxed);
            if (tick < from || tick - from > vsyncs)
            {
                if (started)
                    std::fflush(record); // the runner can exit without closing the file
                return;
            }
            if (!started)
            {
                started = true;
                const char initial = 'I';
                const uint32_t zero = 0, bytes = uint32_t(VramSize);
                std::fwrite(&initial, 1, 1, record);
                std::fwrite(&zero, 4, 1, record);
                std::fwrite(&bytes, 4, 1, record);
                std::fwrite(gs.map_vram_read(0, VramSize), 1, VramSize, record);
                // The registers set before the recording, so that a replay draws from its first packet.
                const auto put = [](uint32_t address, uint64_t value) {
                    const char reg = 'R';
                    const uint32_t bytes = 8;
                    std::fwrite(&reg, 1, 1, record);
                    std::fwrite(&address, 4, 1, record);
                    std::fwrite(&bytes, 4, 1, record);
                    std::fwrite(&value, 8, 1, record);
                };
                const ParallelGS::RegisterState &state = gs.get_register_state();
                put(0x00, state.prim.bits), put(0x01, state.rgbaq.bits), put(0x02, state.st.bits), put(0x03, state.uv.bits);
                put(0x0A, state.fog.bits), put(0x1A, state.prmodecont.bits), put(0x1C, state.texclut.bits), put(0x22, state.scanmsk.bits);
                put(0x3B, state.texa.bits), put(0x3D, state.fogcol.bits), put(0x44, state.dimx.bits), put(0x45, state.dthe.bits);
                put(0x46, state.colclamp.bits), put(0x49, state.pabe.bits), put(0x50, state.bitbltbuf.bits);
                put(0x51, state.trxpos.bits), put(0x52, state.trxreg.bits);
                for (uint32_t i = 0; i < 2; ++i)
                {
                    const ParallelGS::ContextState &ctx = state.ctx[i];
                    put(0x06 + i, ctx.tex0.bits), put(0x08 + i, ctx.clamp.bits), put(0x14 + i, ctx.tex1.bits), put(0x18 + i, ctx.xyoffset.bits);
                    put(0x34 + i, ctx.miptbl_1_3.bits), put(0x36 + i, ctx.miptbl_4_6.bits), put(0x40 + i, ctx.scissor.bits);
                    put(0x42 + i, ctx.alpha.bits), put(0x47 + i, ctx.test.bits), put(0x4A + i, ctx.fba.bits);
                    put(0x4C + i, ctx.frame.bits), put(0x4E + i, ctx.zbuf.bits);
                }
            }
            std::fwrite(&kind, 1, 1, record);
            std::fwrite(&id, 4, 1, record);
            std::fwrite(&size, 4, 1, record);
            if (size)
                std::fwrite(data, 1, size, record);
            if (kind == 'P')
                std::fflush(record);
        }

        bool on_signal(uint64_t value) override
        {
            gs_vulkan::signal(priv, value);
            return false;
        }

        bool on_finish(uint64_t) override
        {
            // FINISH: everything before it is submitted; later readbacks wait for the GPU themselves.
            gs_vulkan::finish(priv);
            return true;
        }

        bool on_label(uint64_t value) override
        {
            gs_vulkan::label(priv, value);
            return false;
        }

        // BDR_PGS_TIMESTAMPS=1: GPU milliseconds a frame of each paraLLEl-GS pass type, every 300 frames.
        void printGpuTimes()
        {
            static constexpr const char *names[] = {"sync", "copy", "palette", "upload", "setup", "binning", "shading", "readback", "vsync"};
            static_assert(std::size(names) == size_t(ParallelGS::TimestampType::Count));
            static double last[std::size(names)] = {};
            static unsigned frames = 0;
            if (++frames < 300)
                return;
            std::string line = "[pgs-gpu] ms a frame:";
            double total = 0.0;
            for (size_t i = 0; i < std::size(names); ++i)
            {
                const double now = gs.get_accumulated_timestamps(ParallelGS::TimestampType(i));
                const double ms = (now - last[i]) * 1000.0 / frames;
                last[i] = now;
                total += ms;
                char part[48];
                std::snprintf(part, sizeof(part), " %s %.3f", names[i], ms);
                line += part;
            }
            std::printf("%s, total %.3f\n", line.c_str(), total);
            frames = 0;
        }

        // The picture's samples a pixel and scan-out resolution.
        struct Quality
        {
            int samples = 1;
            bool highResolution = false;
            bool operator==(const Quality &other) const { return samples == other.samples && highResolution == other.highResolution; }
        };
        bool timestampsOn = false;
        unsigned presents = 0;
        unsigned adaptiveFrames = 0, adaptiveTimedFrames = 0; // frames in the measuring window, and those timed
        ps2x::AdaptiveResolution adaptive;
        Quality adaptiveFrom;                                    // the player's choice the steps go down from
        std::chrono::steady_clock::time_point adaptiveSince = {}; // start of the measuring window
        double adaptiveGpuSeconds = 0.0;                          // GPU time accumulated at its start

        double gpuSeconds() const
        {
            // BDR_ADAPTIVE_GPU_SCALE=N counts the GPU time N times: a GPU N times slower, for tests.
            static const double scale = [] {
                const char *value = std::getenv("BDR_ADAPTIVE_GPU_SCALE");
                const double n = value ? std::atof(value) : 0.0;
                return n > 0.0 ? n : 1.0;
            }();
            return gs.get_gpu_busy_time() * scale;
        }

        // The player's resolution, or with adaptive_resolution a step below it while the GPU cannot
        // keep up: 4x (16 samples) or 2x with 8 to 2x with 4, then to the PS2's with one sample.
        Quality chooseQuality(const ps2x::HostSettings &settings)
        {
            const Quality chosen{settings.superSampling, settings.highResolution};
            const bool unlimited = settings.refreshRate == "unlimited";
            if ((!settings.adaptiveResolution && !unlimited) || !vulkan.device.get_gpu_properties().limits.timestampComputeAndGraphics)
            {
                adaptiveSince = {};
                ps2x::g_adaptiveResolutionStep = 0;
                ps2x::g_gpuFrameSeconds = 0.0;
                return chosen;
            }
            Quality steps[3] = {chosen};
            int count = 0;
            if (settings.adaptiveResolution && chosen.highResolution && chosen.samples > 4)
                steps[++count] = Quality{4, true};
            if (settings.adaptiveResolution && chosen.samples > 1)
                steps[++count] = Quality{1, false};
            const auto now = std::chrono::steady_clock::now();
            if (!(chosen == adaptiveFrom) || adaptiveSince == std::chrono::steady_clock::time_point{})
            {
                adaptive = {};
                adaptiveFrom = chosen;
                adaptiveSince = now;
                adaptiveGpuSeconds = gpuSeconds();
                adaptiveFrames = adaptiveTimedFrames = 0;
            }
            else if (now - adaptiveSince >= std::chrono::seconds(1) && adaptiveTimedFrames > 0)
            {
                // The timed frames stand for all of them.
                const double gpu = gpuSeconds(), wall = std::chrono::duration<double>(now - adaptiveSince).count();
                const double busy = (gpu - adaptiveGpuSeconds) * adaptiveFrames / adaptiveTimedFrames;
                ps2x::g_gpuFrameSeconds = busy / adaptiveFrames;
                const int before = adaptive.step();
                if (adaptive.update(ps2x::busyForUpdate(busy, wall, adaptiveFrames, unlimited), wall, count) != before)
                    std::printf("[gs] adaptive resolution: %d sample%s a pixel%s (GPU busy %d%% of the last second)\n",
                                steps[adaptive.step()].samples, steps[adaptive.step()].samples > 1 ? "s" : "",
                                steps[adaptive.step()].highResolution ? ", high resolution" : "",
                                int(100.0 * busy / wall + 0.5));
                adaptiveSince = now;
                adaptiveGpuSeconds = gpu;
                adaptiveFrames = adaptiveTimedFrames = 0;
            }
            const int step = std::min(adaptive.step(), count); // adaptive_resolution may have been turned off
            ps2x::g_adaptiveResolutionStep = step;
            return steps[step];
        }

    public:
        explicit ParallelBackend(GSRegisters &registers) : priv(registers)
        {
            Lock lock(mutex);
            ParallelGS::GSOptions options{};
            superSampling = ps2x::hostSettings().superSampling;
            options.super_sampling = ParallelGS::SuperSampling(superSampling);
            // The F1 menu changes the rate in flight. Sampled render targets keep their samples:
            // Burnout copies its frame through full-screen passes (the last one doubles the
            // brightness into a 16-bit buffer), and the high-resolution scan-out needs them.
            options.dynamic_super_sampling = true;
            options.super_sampled_textures = true;
            if (!gs.init(&vulkan.device, options))
                throw std::runtime_error("paraLLEl-GS initialization failed");
            gs.set_signal_interface(this);
            if (textures.size() != 0)
                gs.set_texture_pack(textures);
            const auto &features = vulkan.device.get_device_features();
            shareFrames = features.supports_external && features.vk11_props.deviceLUIDValid;
            if (shareFrames)
                ps2x::shared_frames::setDeviceLuid(features.vk11_props.deviceLUID);
            if (vulkan.presents)
            {
                const auto type = vulkan.device.get_physical_queue_type(Vulkan::CommandBuffer::Type::Generic);
                const auto &queues = vulkan.device.get_queue_info();
                ps2x::direct_display::setDevice({vulkan.context.get_instance(), vulkan.context.get_gpu(), vulkan.context.get_device(),
                                                 queues.queues[type], queues.family_indices[type],
                                                 [](void *device) { static_cast<Vulkan::Device *>(device)->external_queue_lock(); },
                                                 [](void *device) { static_cast<Vulkan::Device *>(device)->external_queue_unlock(); }, &vulkan.device});
            }
        }

        ~ParallelBackend() override
        {
            Lock lock(mutex);
            gs.flush();
            gs.finish_render_thread();
            ps2x::direct_display::clearDevice();
            vulkan.device.wait_idle();
        }

        bool UsesRawCommands() const override
        {
            return true;
        }

        void Initialize(uint8_t *vram, uint32_t size) override
        {
            Lock lock(mutex);
            if (!vram || size < VramSize)
                throw std::invalid_argument("paraLLEl-GS requires 4 MiB of initial VRAM");
            traceCall('I', 0, vram, VramSize);
            std::memcpy(gs.map_vram_write(0, VramSize), vram, VramSize);
            gs.end_vram_write(0, VramSize);
        }

        void Reset() override
        {
            Lock lock(mutex);
            gs.flush();
            gs.finish_render_thread();
            vulkan.device.wait_idle();
            gs.reset_context_state();
            bitblt = trxreg = transferBytes = uploadedBytes = uploadTailSize = 0;
            fifoOffset = 16;
            transfer = {};
        }

        void ProcessGIF(uint32_t path, const uint8_t *data, uint32_t size) override
        {
            Lock lock(mutex);
            if (path < 1 || path > 3 || size % 16)
                throw std::invalid_argument("paraLLEl-GS: invalid GIF path or size");
            if (!data || !size)
                return;
            traceCall('G', path, data, size);
            observeGIF(path, data, size);
            gs.gif_transfer(path, data, size);
        }

        void WriteRegisterRaw(uint8_t addr, uint64_t value) override
        {
            Lock lock(mutex);
            if (addr >= 128)
                return; // Reserved addresses never index paraLLEl-GS's 128-entry table.
            traceCall('R', addr, reinterpret_cast<const uint8_t *>(&value), 8);
            observeRegister(addr, value);
            // Aliases used by runtime stubs for the privileged display registers.
            switch (addr)
            {
            case 0x59:
                priv.dispfb1 = value;
                return;
            case 0x5a:
                priv.display1 = value;
                return;
            case 0x5b:
                priv.dispfb2 = value;
                return;
            case 0x5c:
                priv.display2 = value;
                return;
            case 0x5f:
                priv.bgcolor = value;
                return;
            }
            gs.write_register(static_cast<ParallelGS::RegisterAddr>(addr), value);
        }

        void Submit(const GSPrimitiveBatch &) override
        {
            throw std::logic_error("paraLLEl-GS received a decoded primitive");
        }

        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override
        {
        }

        void BeginTransfer(const GSTransferCommand &) override
        {
            throw std::logic_error("paraLLEl-GS takes transfers as raw registers");
        }

        void UploadImage(const uint8_t *data, uint32_t size) override
        {
            Lock lock(mutex);
            if (!data || transfer.direction != 0)
                return;
            size = uint32_t(std::min<size_t>(size, transferBytes - uploadedBytes));
            traceCall('U', 0, data, size);
            observeImage(size);
            while (size)
            {
                auto n = std::min<size_t>(size, 8 - uploadTailSize);
                std::memcpy(uploadTail.data() + uploadTailSize, data, n);
                uploadTailSize += n;
                data += n;
                size -= uint32_t(n);
                if (uploadTailSize == 8 || (uploadedBytes == transferBytes && size == 0))
                {
                    std::fill(uploadTail.begin() + uploadTailSize, uploadTail.end(), 0);
                    gs.write_register(ParallelGS::RegisterAddr::HWREG, word(uploadTail.data()));
                    uploadTailSize = 0;
                }
            }
        }

        void Flush() override
        {
            Lock lock(mutex);
            gs.flush();
        }

        void TextureFlush() override
        {
            WriteRegisterRaw(GS_REG_TEXFLUSH, 0);
        }

        void Sync(GSSyncReason reason) override
        {
            Lock lock(mutex);
            if (reason == GSSyncReason::Reset)
            {
                gs.flush();
                gs.finish_render_thread();
                vulkan.device.wait_idle();
            }
            // VRAM maps and the transfer FIFO wait for their own readbacks.
        }

        PresentationFrame Present(const GSPresentationRequest &request) override
        {
            Lock lock(mutex);
            traceCall('P', 0, reinterpret_cast<const uint8_t *>(&request), sizeof(request));
            const ps2x::HostSettings &settings = ps2x::hostSettings();
            auto &p = gs.get_priv_register_state();
            p.qwords_lo[0] = request.pmode;
            p.qwords_lo[2] = priv.smode1;
            p.qwords_lo[4] = request.smode2;
            p.qwords_lo[12] = priv.syncv;
            p.qwords_lo[14] = request.dispfb1;
            p.qwords_lo[16] = request.display1;
            p.qwords_lo[18] = request.dispfb2;
            p.qwords_lo[20] = request.display2;
            p.qwords_lo[28] = request.bgcolor;
            ParallelGS::VSyncInfo info{};
            // Fields take their lines from the display buffer.
            ParallelGS::bdr_dithering = settings.dithering || !settings.progressiveScan;
            gs.show_display_copy(info);
            gs.flush();
            // paraLLEl-GS times its passes only while something reads the times, and for
            // adaptive_resolution and an unlimited rate one VBlank in five (odd: the front end draws every
            // other one, both kinds must count): each timestamp is driver work on this thread
            // (timing every frame cost it 6% in a race). Granite returns no query on a GPU without
            // timestamps.
            static const bool gpuTimes = [] { const char *v = std::getenv("BDR_PGS_TIMESTAMPS"); return v && *v && *v != '0'; }();
            const bool timed = (settings.adaptiveResolution || settings.refreshRate == "unlimited" || gpuTimes) &&
                               vulkan.device.get_gpu_properties().limits.timestampComputeAndGraphics;
            const bool timestamps = timed && (gpuTimes || presents++ % 5 == 0);
            adaptiveFrames += timed;
            adaptiveTimedFrames += timestamps;
            if (timestamps != timestampsOn)
            {
                ParallelGS::DebugMode mode;
                mode.timestamps = timestamps;
                gs.set_debug_mode(mode);
                timestampsOn = timestamps;
            }
            const Quality quality = chooseQuality(settings);
            if (quality.samples != superSampling)
            {
                gs.set_super_sampling_rate(ParallelGS::SuperSampling(quality.samples), true, true);
                superSampling = quality.samples;
            }
            // See parallel-gs/gs_interface.cpp ("HUD smoothing"). Only when the samples make a higher resolution: at the
            // PS2's own, averaging them would just blur the art.
            ParallelGS::bdr_smooth_ui = settings.hudSmoothing && quality.highResolution && quality.samples >= 4;
            info.phase = uint32_t((priv.csr.load() >> 13) & 1);
            info.dst_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            info.dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT;
            info.dst_access = VK_ACCESS_2_TRANSFER_READ_BIT;
            info.crtc_offsets = true;
            // Player settings: whole frames without field blending, and twice the resolution from
            // the super samples.
            info.force_progressive = ps2x::hostSettings().progressiveScan;
            info.anti_blur = ps2x::hostSettings().progressiveScan;
            info.high_resolution_scanout = quality.highResolution;
            if (std::getenv("BDR_PGS_TRACE"))
                std::printf("[pgs-present] pmode=%llx smode1=%llx smode2=%llx dispfb1=%llx display1=%llx dispfb2=%llx display2=%llx bg=%llx\n",
                            (unsigned long long)request.pmode, (unsigned long long)priv.smode1, (unsigned long long)request.smode2,
                            (unsigned long long)request.dispfb1, (unsigned long long)request.display1,
                            (unsigned long long)request.dispfb2, (unsigned long long)request.display2, (unsigned long long)request.bgcolor);
            if (const char *dir = std::getenv("BDR_PGS_VRAM_PPM"))
            {
                // The DISPFB1 buffer as read back from paraLLEl-GS VRAM, 640x512.
                static unsigned index = 0;
                const uint32_t fbp = uint32_t(request.dispfb1 & 0x1ff), fbw = uint32_t((request.dispfb1 >> 9) & 0x3f);
                const unsigned psm = unsigned((request.dispfb1 >> 15) & 0x1f);
                auto *mapped = const_cast<uint8_t *>(static_cast<const uint8_t *>(gs.map_vram_read(0, VramSize)));
                char path[512];
                std::snprintf(path, sizeof(path), "%s/vram_%04u.ppm", dir, index++);
                if (FILE *file = std::fopen(path, "wb"))
                {
                    std::fprintf(file, "P6\n640 512\n255\n");
                    for (uint32_t y = 0; y < 512; ++y)
                        for (uint32_t x = 0; x < 640; ++x)
                        {
                            uint32_t v = pixelAccess(psm).read(mapped, fbp * 32, fbw, x, y);
                            if (bitsPerPixel(psm) == 16)
                                v = ((v & 0x1f) << 3) | (((v >> 5) & 0x1f) << 11) | (((v >> 10) & 0x1f) << 19);
                            const unsigned char rgb[3] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16)};
                            std::fwrite(rgb, 1, 3, file);
                        }
                    std::fclose(file);
                }
            }
            const bool direct = ps2x::direct_display::inUse();
            const bool share = !direct && shareFrames && ps2x::shared_frames::inUse();
            if (direct)
            {
                info.dst_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                info.dst_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
                info.dst_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            }
            const unsigned submitted = readbackIndex;
            Readback &current = readbacks[submitted], &previous = readbacks[submitted ^ 1u];
            readbackIndex ^= 1u;
            auto recorded = std::make_shared<std::promise<void>>();
            current.recorded = recorded->get_future();
            current.handedOver.reset();
            slack = 0.0;
            gs.vsync(info, [this, &current, recorded, share, direct](ParallelGS::ScanoutResult &&scanout) {
                current.buffer.reset(); // the frame before last's here, free unless a frame holds it
                current.fence = {};
                current.width = current.height = 0;
                if (scanout.image && scanout.image->get_format() == VK_FORMAT_R8G8B8A8_UNORM)
                {
                    if (direct)
                        showDirectly(std::move(scanout.image), current);
                    else if (const int slot = share ? ps2x::shared_frames::beginFrame() : -1; slot >= 0)
                        presentShared(slot, *scanout.image, current);
                    else
                        startReadback(*scanout.image, current);
                }
                current.handedOver.done();
                recorded->set_value();
            });
            if (gpuTimes && timestampsOn)
                printGpuTimes();

            current.pending = true;
            // Neither a shared frame nor one shown directly is read back: waiting for the one before keeps the game within
            // a frame of the GPU.
            if (direct || share || ps2x::vblankRate() != 0u)
            {
                // No frame the first time at this rate: the frontend keeps the one it shows.
                if (!previous.pending)
                    return {};
                previous.pending = false;
                const int64_t since = ps2x::HandOver::now();
                PresentationFrame frame = readBack(previous);
                slack = current.handedOver.slack(since);
                // Read back for want of a free slot: the window may already show the shared frame after it.
                if (direct || share)
                    frame.view.reset();
                return frame;
            }
            current.pending = previous.pending = false;
            if (deferred)
            {
                deferredReadback = int(submitted);
                return {};
            }
            return readBack(current);
        }

        // On paraLLEl-GS's render thread, as presentShared.
        void startReadback(const Vulkan::Image &scanout, Readback &readback)
        {
            auto &device = vulkan.device;
            const uint32_t width = scanout.get_width(), height = scanout.get_height();
            readback.buffer = freeReadbackBuffer(VkDeviceSize(width) * height * 4);
            auto cmd = device.request_command_buffer();
            cmd->copy_image_to_buffer(**readback.buffer, scanout, 0, {0, 0, 0}, {width, height, 1}, 0, 0,
                                      {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
            cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            device.submit(cmd, &readback.fence);
            readback.width = width;
            readback.height = height;
        }

        // A buffer of that size that nothing but readbackBuffers holds, or a new one.
        std::shared_ptr<Vulkan::BufferHandle> freeReadbackBuffer(VkDeviceSize bytes)
        {
            std::shared_ptr<Vulkan::BufferHandle> found;
            for (auto it = readbackBuffers.begin(); it != readbackBuffers.end();)
            {
                if (it->use_count() != 1)
                    ++it;
                else if (!found && (**it)->get_create_info().size == bytes)
                    found = *it++;
                else if ((**it)->get_create_info().size != bytes)
                    it = readbackBuffers.erase(it); // of an earlier frame size
                else
                    ++it;
            }
            if (found)
            {
                // Pairs with the release of the last frame that held it: its reads come before the GPU writes.
                std::atomic_thread_fence(std::memory_order_acquire);
                return found;
            }
            Vulkan::BufferCreateInfo info{};
            info.domain = Vulkan::BufferDomain::CachedHost;
            info.size = bytes;
            info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            readbackBuffers.push_back(std::make_shared<Vulkan::BufferHandle>(vulkan.device.create_buffer(info)));
            return readbackBuffers.back();
        }

        void deferReadbacks() override { deferred = true; }
        int takeReadback() override { return std::exchange(deferredReadback, -1); }
        double gpuSlack() const override { return slack; }
        // Without the lock: Present writes this readback again two presentations later only
        // (GSDeferredReadback), and fence waits and host maps are thread-safe in Granite.
        PresentationFrame finishReadback(int readback) override { return readBack(readbacks[readback]); }

        // The frame refers to the readback buffer, alpha included: the window draws frames opaque
        // and frame dumps set it. Granite keeps host memory mapped; mapping it for reading after
        // the fence makes the GPU's writes visible (non-coherent memory).
        PresentationFrame readBack(Readback &ready)
        {
            ready.recorded.wait();
            if (!ready.fence)
                return {};
            ready.fence->wait();
            PresentationFrame frame;
            frame.width = ready.width;
            frame.height = ready.height;
            if (!ready.buffer) // shared: a size and no pixels
                return frame;
            auto &device = vulkan.device;
            const auto *mapped = static_cast<const uint8_t *>(device.map_host_buffer(**ready.buffer, Vulkan::MEMORY_ACCESS_READ_BIT));
            frame.view = std::shared_ptr<const uint8_t>(ready.buffer, mapped);
            gs_vulkan::printFrameHash(frame);
            return frame;
        }

        // On paraLLEl-GS's render thread, as presentShared: Vulkan shows the scan-out in the window.
        void showDirectly(Vulkan::ImageHandle scanout, Readback &readback)
        {
            readback.width = scanout->get_width();
            readback.height = scanout->get_height();
            vulkan.device.submit_empty(Vulkan::CommandBuffer::Type::Generic, &readback.fence); // hands its commands to the queue
            readback.handedOver.done();
            auto image = std::make_shared<Vulkan::ImageHandle>(std::move(scanout));
            ps2x::direct_display::show({(*image)->get_image(), readback.width, readback.height, image});
        }

        // The frame stays on the GPU: copied into the slot's image, which the window draws once
        // the copy's semaphore is signalled.
        void presentShared(int slot, const Vulkan::Image &scanout, Readback &readback)
        {
            auto &device = vulkan.device;
            const uint32_t width = scanout.get_width();
            const uint32_t height = scanout.get_height();
            const auto giveUp = [&] {
                ps2x::shared_frames::release(slot);
                shareFrames = false; // readbacks from the next frame on
                std::printf("[gs] frames go through host memory from now on: Vulkan cannot share them\n");
            };
            Vulkan::ImageHandle &image = sharedImages[slot];
            if (!image || image->get_width() != width || image->get_height() != height)
            {
                auto info = Vulkan::ImageCreateInfo::immutable_2d_image(width, height, VK_FORMAT_R8G8B8A8_UNORM);
                info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                info.misc = Vulkan::IMAGE_MISC_EXTERNAL_MEMORY_BIT;
                image = device.create_image(info);
                const Vulkan::ExternalHandle memory = image ? image->export_handle() : Vulkan::ExternalHandle{};
                if (memory.handle == Vulkan::ExternalHandle{}.handle)
                {
                    image.reset();
                    return giveUp();
                }
                ps2x::shared_frames::setImage(slot, intptr_t(memory.handle), image->get_allocation().get_size(), width, height);
            }
            Vulkan::Semaphore ready = device.request_semaphore_external(
                VK_SEMAPHORE_TYPE_BINARY, Vulkan::ExternalHandle::get_opaque_semaphore_handle_type());
            if (!ready)
                return giveUp();

            auto cmd = device.request_command_buffer();
            // The window is done with the slot's last frame (it frees a slot once its GPU fence
            // has passed): the contents go, and OpenGL need not hand the image back. The copy of a
            // frame the window never took may still run: this one comes after it.
            cmd->image_barrier(*image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
            cmd->copy_image(*image, scanout);
            // Released to OpenGL, which acquires it in this layout (glWaitSemaphoreEXT).
            VkImageMemoryBarrier2 release = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            release.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
            release.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
            release.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            release.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            release.srcQueueFamilyIndex =
                device.get_queue_info().family_indices[device.get_physical_queue_type(Vulkan::CommandBuffer::Type::Generic)];
            release.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
            release.image = image->get_image();
            release.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            cmd->image_barriers(1, &release);
            Vulkan::Fence copied;
            device.submit(cmd, &copied);
            device.submit_empty(Vulkan::CommandBuffer::Type::Generic, nullptr, ready.get());
            const Vulkan::ExternalHandle readyHandle = ready->export_to_handle();
            if (readyHandle.handle == Vulkan::ExternalHandle{}.handle)
                return giveUp();
            ps2x::shared_frames::publish(slot, intptr_t(readyHandle.handle));

            readback.fence = copied;
            readback.width = width;
            readback.height = height;
        }

        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            Lock lock(mutex);
            auto *mapped = const_cast<uint8_t *>(static_cast<const uint8_t *>(gs.map_vram_read(0, VramSize)));
            return pixelAccess(psm).read(mapped, base, bw, x, y);
        }

        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            Lock lock(mutex);
            gs.map_vram_read(0, VramSize); // Keeps untouched pixels and packed-format lanes.
            auto *mapped = static_cast<uint8_t *>(gs.map_vram_write(0, VramSize));
            pixelAccess(psm).write(mapped, base, bw, x, y, value);
            gs.end_vram_write(0, VramSize);
        }

        void SnapshotVram(std::vector<uint8_t> &out) const override
        {
            Lock lock(mutex);
            auto *mapped = static_cast<const uint8_t *>(gs.map_vram_read(0, VramSize));
            out.assign(mapped, mapped + VramSize);
        }

        bool ClearFramebuffer(const GSContext &, uint32_t) override
        {
            return false; // The frontend does not hold the context registers of a raw backend.
        }

        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            Lock lock(mutex);
            if (!dst)
                return 0;
            auto count = uint32_t(std::min<size_t>(maxBytes, transfer.localToHostPendingBytes));
            for (uint32_t i = 0; i < count; ++i)
            {
                if (fifoOffset == 16)
                {
                    gs.read_transfer_fifo(fifoTail.data(), 1);
                    fifoOffset = 0;
                }
                dst[i] = fifoTail[fifoOffset++];
            }
            transfer.localToHostPendingBytes -= count;
            return count;
        }

        GSTransferSnapshot GetTransferSnapshot() const override
        {
            Lock lock(mutex);
            return transfer;
        }

        void SerializeState(ps2x::StateArchive &archive) override
        {
            Lock lock(mutex);
            archive.tag("PGS.");
            std::vector<uint8_t> vram;
            if (!archive.loading())
            {
                const auto *mapped = static_cast<const uint8_t *>(gs.map_vram_read(0, VramSize));
                vram.assign(mapped, mapped + VramSize);
            }
            archive.vector(vram);
            if (archive.loading() && vram.size() != VramSize)
                throw std::runtime_error("save state has a different GS VRAM size");
            archive.raw(&gs.get_register_state(), sizeof(ParallelGS::RegisterState));
            archive.raw(&gs.get_priv_register_state(), sizeof(ParallelGS::PrivRegisterState));
            for (uint32_t path = 0; path < 4; ++path)
                archive.raw(&gs.get_gif_path(path), sizeof(ParallelGS::GIFPath));
            archive.value(bitblt);
            archive.value(trxreg);
            archive.value(transfer);
            archive.value(transferBytes);
            archive.value(uploadedBytes);
            archive.value(uploadTail);
            archive.value(uploadTailSize);
            archive.value(fifoTail);
            archive.value(fifoOffset);
            if (archive.loading())
            {
                std::memcpy(gs.map_vram_write(0, VramSize), vram.data(), VramSize);
                gs.end_vram_write(0, VramSize);
                gs.write_register(ParallelGS::RegisterAddr::TEXFLUSH, uint64_t(0));
                gs.clobber_register_state();
            }
        }
    };
}
using namespace parallel_backend;

std::unique_ptr<GSRasterBackend> CreateParallelGSBackend(GSRegisters &registers)
{
    return std::make_unique<ParallelBackend>(registers);
}

