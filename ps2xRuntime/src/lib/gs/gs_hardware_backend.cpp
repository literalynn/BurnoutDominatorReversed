// GS backend on the hardware renderer in hardware/ (ps2-port-engine's): the GS model there decodes the GIF
// packets and the GPU's rasterizer draws the primitives into images that stand for the frame buffers in local
// memory. This file is the runtime's side: the picture the CRTC shows, the privileged registers and save states.
#include "runtime/gs/gs_parallel_backend.h"
#include "ps2x/state_archive.h"
#include "runtime/adaptive_resolution.h"
#include "runtime/host_settings.h"
#include "runtime/vblank_rate.h"
#include "gs_vulkan_common.h"
#include "gs_interface.hpp" // paraLLEl-GS's register state, which save states hold
#include "hardware/gpu_bridge.h"
#include "runtime/frame_queue.h"
#include "runtime/direct_display.h" // after the Vulkan headers: the backend's side too

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <utility>

// Named, not anonymous: a profile recorded in another folder knows its functions (gs_parallel_backend.cpp).
namespace hardware_backend
{
    constexpr size_t VramSize = 4 * 1024 * 1024;
    constexpr uint32_t kVramBlocks = VramSize / 256;

    uint32_t bits(uint64_t value, unsigned low, unsigned count)
    {
        return uint32_t(value >> low) & ((1u << count) - 1u);
    }

    // One of the CRTC's two read circuits: a rectangle of a frame buffer, and where it lies in the picture.
    struct Circuit
    {
        bool on = false;
        uint32_t fbp = 0, fbw = 0, psm = 0, x = 0, y = 0, width = 0, height = 0; // in the buffer
        int left = 0, top = 0, shownWidth = 0, shownHeight = 0;                  // in the picture
        std::shared_ptr<ps2gpu::GsPicture> pixels;
    };

    struct Picture
    {
        uint32_t width = 0, height = 0, scale = 1; // in GS pixels, and the internal resolution's scale
        uint32_t background = 0;                   // BGCOLOR
        bool blendCircuit1 = false, constantAlpha = false;
        uint32_t alpha = 0; // PMODE's ALP
        Circuit circuits[2];
        bool pending = false;
        int direct = -1; // the circuit that Vulkan shows itself (runtime/direct_display.h); none: the picture comes back

        // Circuit 1 hides what is behind it.
        bool opaque() const { return !blendCircuit1 || (constantAlpha && alpha == 255u); }

        // The circuit that alone makes the picture, on its background: circuit 1 over nothing or whole, or circuit 2.
        int alone() const
        {
            const int i = circuits[0].on ? 0 : 1;
            const Circuit &c = circuits[i];
            const bool whole = c.left <= 0 && c.top <= 0 && c.left + c.shownWidth >= int(width) && c.top + c.shownHeight >= int(height);
            return c.on && (i == 1 || (opaque() && (whole || !circuits[1].on))) && c.shownWidth == int(c.width) && c.shownHeight == int(c.height) ? i : -1;
        }
    };

    class HardwareBackend final : public GSRasterBackend, public GSDeferredReadback
    {
        mutable std::mutex mutex;
        ps2x::TexturePack textures{ps2x::modsFolder()}; // the mods' images; gpu refers to it
        mutable ps2host::GpuGs gpu{textures.size() ? &textures : nullptr};
        GSRegisters &priv;
        // As the paraLLEl-GS backend's readbacks: Present returns this frame's picture, or the previous
        // one's at a VBlank rate above the console's.
        Picture pictures[2];
        unsigned pictureIndex = 0;
        bool deferred = false;
        int deferredReadback = -1;
        double slack = 0.0; // gpuSlack
        std::array<uint8_t, 8> uploadTail{};
        size_t uploadTailSize = 0;
        uint32_t scale = 1; // the internal resolution

        ps2x::AdaptiveResolution adaptive;
        uint32_t adaptiveFrom = 0;
        std::chrono::steady_clock::time_point adaptiveSince;
        uint64_t adaptiveGpuTime = 0;
        unsigned adaptiveFrames = 0;

        // The internal resolution: the player's, or with adaptive_resolution a step below it (4x, 2x, 1x) while
        // the GPU cannot keep up. This renderer has no samples: super_sampling only chooses the resolution.
        uint32_t chooseScale(const ps2x::HostSettings &settings)
        {
            const uint32_t chosen = !settings.highResolution || settings.superSampling < 4 ? 1u : settings.superSampling == 16 ? 4u : 2u;
            const auto now = std::chrono::steady_clock::now();
            const uint64_t gpuTime = ps2gpu::GpuBusyNanoseconds();
            ++adaptiveFrames;
            if (chosen != adaptiveFrom)
            {
                adaptive = {};
                adaptiveFrom = chosen;
                adaptiveSince = now;
                adaptiveGpuTime = gpuTime;
                adaptiveFrames = 0;
            }
            else if (const double wall = std::chrono::duration<double>(now - adaptiveSince).count(); wall >= 1.0)
            {
                const double busy = double(gpuTime - adaptiveGpuTime) / 1e9;
                ps2x::g_gpuFrameSeconds = busy / adaptiveFrames;
                const int before = adaptive.step(), steps = !settings.adaptiveResolution ? 0 : chosen == 4u ? 2 : chosen == 2u ? 1 : 0;
                if (adaptive.update(ps2x::busyForUpdate(busy, wall, adaptiveFrames, settings.refreshRate == "unlimited"), wall, steps) != before)
                    std::printf("[gs] adaptive resolution: %ux (GPU busy %d%% of the last second)\n", chosen >> adaptive.step(),
                                int(100.0 * busy / wall + 0.5));
                adaptiveSince = now;
                adaptiveGpuTime = gpuTime;
                adaptiveFrames = 0;
            }
            ps2x::g_adaptiveResolutionStep = adaptive.step();
            return chosen >> adaptive.step();
        }

        // What the CRTC shows, as paraLLEl-GS's scan-out works it out (parallel-gs/gs_renderer.cpp, rt_vsync).
        // shortcut: whole frames whatever progressive_scan says, and the TV modes only (NTSC, PAL, 480p), not VGA
        // or HDTV; add the fields when a game needs them.
        bool layOut(const GSPresentationRequest &request, Picture &picture) const
        {
            const uint32_t lc = bits(priv.smode1, 3, 7), cmod = bits(priv.smode1, 13, 2);
            const bool interlaced = request.smode2 & 1, frameMode = request.smode2 & 2;
            if (lc != 32u || cmod == 1u)
                return false; // no video mode set yet
            const bool pal = cmod == 3u, progressive = cmod == 0u;
            const bool fields = interlaced && frameMode; // each field has a buffer of its own
            const int lines = fields || (!interlaced && !progressive) ? 1 : 2;
            const int offsetX = pal ? 169 : 159, offsetY = (pal ? 36 : 25) * lines;
            const int divider = progressive ? 2 : 4;
            picture.width = 640;
            picture.height = (pal ? 256u : 224u) * uint32_t(lines);
            picture.background = uint32_t(request.bgcolor) & 0xffffffu;
            picture.constantAlpha = bits(request.pmode, 5, 1);
            picture.alpha = bits(request.pmode, 8, 8);
            picture.blendCircuit1 = true;
            bool on[2] = {bool(request.pmode & 1), bool(request.pmode & 2)};
            const uint64_t buffers[2] = {request.dispfb1, request.dispfb2}, displays[2] = {request.display1, request.display2};
            bool circuit2Shown = bits(request.pmode, 7, 1) == 0; // SLBG: else the background colour is behind circuit 1
            if (on[0] && on[1] && interlaced && !frameMode && ((buffers[0] ^ buffers[1]) & 0x7ffffffffffull) == 0 &&
                ((displays[0] ^ displays[1]) >> 23 & 0x3full) == 0)
            {
                // The same frame twice a line apart, blended: a flicker filter for interlaced screens. One of them.
                const int apart = int(bits(buffers[0], 43, 11)) - int(bits(buffers[1], 43, 11));
                const int shifted = int(bits(displays[0], 12, 11)) - int(bits(displays[1], 12, 11));
                if ((shifted == 0 && apart == -1) || (apart == 0 && shifted == -1))
                {
                    on[1] = false;
                    picture.blendCircuit1 = false;
                }
                else if ((shifted == 0 && apart == 1) || (apart == 0 && shifted == 1))
                {
                    on[0] = false;
                    circuit2Shown = true;
                }
            }
            for (int i = 0; i < 2; ++i)
            {
                Circuit &c = picture.circuits[i];
                c = {};
                c.on = on[i] && (i == 0 || circuit2Shown);
                const uint64_t display = displays[i];
                c.fbp = bits(buffers[i], 0, 9);
                c.fbw = bits(buffers[i], 9, 6);
                c.psm = bits(buffers[i], 15, 5);
                c.x = bits(buffers[i], 32, 11);
                c.y = bits(buffers[i], 43, 11);
                const uint32_t dw = bits(display, 32, 12) + 1, dh = bits(display, 44, 11) + 1;
                c.width = dw / (bits(display, 23, 4) + 1);
                c.height = dh / (bits(display, 27, 2) + 1) >> int(fields);
                c.left = int(bits(display, 0, 12) + uint32_t(divider) / 2) / divider - offsetX;
                c.top = int(bits(display, 12, 11) >> int(fields)) - offsetY;
                c.shownWidth = int(dw) / divider;
                c.shownHeight = fields ? int(dh / 2) : int(dh + 1) & ~1;
                const bool shown = c.psm == GS_PSM_CT32 || c.psm == GS_PSM_CT24 || c.psm == GS_PSM_CT16 || c.psm == GS_PSM_CT16S;
                c.on = c.on && c.fbw && c.width && c.height && shown;
            }
            return true;
        }

        PresentationFrame finishPicture(Picture &picture)
        {
            picture.pending = false;
            PresentationFrame frame;
            const uint8_t *pixels[2] = {};
            for (int i = 0; i < 2; ++i)
                if (picture.circuits[i].pixels && !(pixels[i] = picture.circuits[i].pixels->Wait()))
                    return {}; // the GPU was lost: the frontend keeps the last frame
            frame.width = picture.width * picture.scale;
            frame.height = picture.height * picture.scale;
            if (picture.direct >= 0)
                return frame; // its size alone: the pixels stay on the GPU
            for (int i = 0; i < 2; ++i)
            {
                // The usual: one circuit is the whole picture, which then refers to the readback buffer.
                const Circuit &c = picture.circuits[i];
                const bool alone = i == 0 ? picture.opaque() : !picture.circuits[0].on;
                if (pixels[i] && alone && c.left == 0 && c.top == 0 && c.shownWidth == int(picture.width) &&
                    c.shownHeight == int(picture.height) && c.pixels->width == frame.width && c.pixels->height == frame.height)
                {
                    frame.view = std::shared_ptr<const uint8_t>(c.pixels, pixels[i]);
                    gs_vulkan::printFrameHash(frame);
                    return frame;
                }
            }
            frame.pixels.resize(size_t(frame.width) * frame.height * 4);
            for (size_t i = 0; i < frame.pixels.size(); i += 4)
                std::memcpy(&frame.pixels[i], &picture.background, 4);
            for (int i : {1, 0})
            {
                const Circuit &c = picture.circuits[i];
                if (!pixels[i] || c.shownWidth <= 0 || c.shownHeight <= 0)
                    continue;
                const int scale = int(picture.scale), wide = c.shownWidth * scale, high = c.shownHeight * scale;
                const bool copied = c.shownWidth == int(c.width) && (i == 1 || picture.opaque());
                for (int y = std::max(0, -c.top * scale); y < high && y + c.top * scale < int(frame.height); ++y)
                {
                    const uint32_t row = uint32_t(uint64_t(y) * c.height * picture.scale / uint32_t(high));
                    if (copied) // most pictures that come here: the usual one, a few pixels off
                    {
                        const int x = std::max(0, -c.left * scale), end = std::min({wide, int(c.pixels->width), int(frame.width) - c.left * scale});
                        if (row < c.pixels->height && x < end)
                            std::memcpy(&frame.pixels[(size_t(y + c.top * scale) * frame.width + size_t(x + c.left * scale)) * 4],
                                        pixels[i] + (size_t(row) * c.pixels->width + size_t(x)) * 4, size_t(end - x) * 4);
                        continue;
                    }
                    for (int x = std::max(0, -c.left * scale); x < wide && x + c.left * scale < int(frame.width); ++x)
                    {
                        const uint32_t column = uint32_t(uint64_t(x) * c.width * picture.scale / uint32_t(wide));
                        if (row >= c.pixels->height || column >= c.pixels->width)
                            continue;
                        const uint8_t *from = pixels[i] + (size_t(row) * c.pixels->width + column) * 4;
                        uint8_t *to = &frame.pixels[(size_t(y + c.top * scale) * frame.width + size_t(x + c.left * scale)) * 4];
                        // Circuit 1 over what is behind it, by PMODE's alpha or its own (0x80 is 1).
                        const uint32_t alpha = i == 1 || !picture.blendCircuit1 ? 255u
                                               : picture.constantAlpha          ? picture.alpha
                                                                                : std::min(255u, from[3] * 2u);
                        for (int n = 0; n < 3; ++n)
                            to[n] = uint8_t((from[n] * alpha + to[n] * (255u - alpha) + 127u) / 255u);
                    }
                }
            }
            gs_vulkan::printFrameHash(frame);
            return frame;
        }

        GSTransferSnapshot transferNow() const
        {
            const auto &state = gpu.model().state();
            const uint32_t width = bits(state.trxreg, 0, 12), height = bits(state.trxreg, 32, 12);
            GSTransferSnapshot transfer;
            transfer.direction = uint32_t(state.trxdir);
            if (transfer.direction == 3)
                return transfer;
            transfer.totalPixels = width * height;
            if (transfer.direction == 1)
                transfer.localToHostPendingBytes = gpu.model().TransferBytes() - state.read_bytes;
            else
                transfer.copiedPixels = state.trx_active ? state.trx_y * width + state.trx_x : transfer.totalPixels;
            if (transfer.direction == 0 && width)
            {
                transfer.x = transfer.copiedPixels % width;
                transfer.y = transfer.copiedPixels / width;
            }
            return transfer;
        }

    public:
        explicit HardwareBackend(GSRegisters &registers) : priv(registers)
        {
            gpu.model().on_signal = [this](uint32_t address, uint64_t value) {
                if (address == GS_REG_SIGNAL)
                    gs_vulkan::signal(priv, value);
                else if (address == GS_REG_FINISH)
                    gs_vulkan::finish(priv);
                else
                    gs_vulkan::label(priv, value);
            };
            std::printf("[gs] hardware renderer on %s\n", gpu.Describe().c_str());
        }

        ~HardwareBackend() override { ps2x::direct_display::clearDevice(); }

        bool UsesRawCommands() const override { return true; }

        void Initialize(uint8_t *vram, uint32_t size) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (!vram || size < VramSize)
                throw std::invalid_argument("the hardware renderer requires 4 MiB of initial VRAM");
            gpu.SyncMemory(0, kVramBlocks, true);
            std::memcpy(gpu.model().memory.data(), vram, VramSize);
        }

        void Reset() override
        {
            std::lock_guard<std::mutex> lock(mutex);
            gpu.model().gif = {};
            gpu.model().Restore({});
            uploadTailSize = 0;
        }

        void ProcessGIF(uint32_t path, const uint8_t *data, uint32_t size) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (path < 1 || path > 3 || size % 16)
                throw std::invalid_argument("hardware renderer: invalid GIF path or size");
            if (data && size)
                gpu.model().Packet(int(path), data, size / 16);
        }

        void WriteRegisterRaw(uint8_t addr, uint64_t value) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            // Aliases used by runtime stubs for the privileged display registers.
            switch (addr)
            {
            case 0x59: priv.dispfb1 = value; return;
            case 0x5a: priv.display1 = value; return;
            case 0x5b: priv.dispfb2 = value; return;
            case 0x5c: priv.display2 = value; return;
            case 0x5f: priv.bgcolor = value; return;
            }
            if (addr == GS_REG_TRXDIR)
                uploadTailSize = 0;
            gpu.model().WriteRegister(addr, value);
        }

        void Submit(const GSPrimitiveBatch &) override { throw std::logic_error("the hardware renderer received a decoded primitive"); }
        void LoadClut(const GSTex0Reg &, const GSTexClutReg &) override {}
        void BeginTransfer(const GSTransferCommand &) override { throw std::logic_error("the hardware renderer takes transfers as raw registers"); }

        void UploadImage(const uint8_t *data, uint32_t size) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            while (data && size && gpu.model().state().trx_active)
            {
                const auto n = std::min<size_t>(size, uploadTail.size() - uploadTailSize);
                std::memcpy(uploadTail.data() + uploadTailSize, data, n);
                uploadTailSize += n;
                data += n;
                size -= uint32_t(n);
                if (uploadTailSize < uploadTail.size() && size == 0 && !uploadEnds())
                    return;
                std::fill(uploadTail.begin() + uploadTailSize, uploadTail.end(), uint8_t(0));
                uint64_t value;
                std::memcpy(&value, uploadTail.data(), 8);
                gpu.model().WriteRegister(GS_REG_HWREG, value);
                uploadTailSize = 0;
            }
        }

        // The gathered bytes are the transfer's last (its size may not be a multiple of 8).
        bool uploadEnds() const
        {
            const GSTransferSnapshot transfer = transferNow();
            const uint64_t bytes = gpu.model().TransferBytes();
            return uint64_t(transfer.copiedPixels) * bytes / std::max(1u, transfer.totalPixels) + uploadTailSize >= bytes;
        }

        void Flush() override {}        // the renderer hands its work over as it goes, and at each Present
        void TextureFlush() override {} // textures follow the writes to local memory
        void Sync(GSSyncReason) override {}

        PresentationFrame Present(const GSPresentationRequest &request) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            const unsigned submitted = pictureIndex;
            Picture &current = pictures[submitted], &previous = pictures[submitted ^ 1u];
            current = {};
            current.scale = scale;
            current.pending = layOut(request, current);
            const bool direct = ps2x::direct_display::inUse();
            if (current.pending && direct)
                current.direct = current.alone();
            if (current.pending)
                for (int i = 0; i < 2; ++i)
                    if (Circuit &c = current.circuits[i]; c.on && (current.direct < 0 || current.direct == i))
                    {
                        std::optional<ps2gpu::GsPicture::Shown> shown;
                        if (current.direct == i)
                            shown = {c.left, c.top, current.width, current.height, current.background};
                        c.pixels = gpu.ReadPicture(c.fbp, c.fbw, c.psm, c.x, c.y, c.width, c.height, shown);
                    }
            gpu.EndFrame();
            slack = 0.0;
            scale = chooseScale(ps2x::hostSettings()); // from the next frame on
            gpu.SetScale(scale);
            static const bool profile = std::getenv("PS2HOST_GPU_PROFILE") != nullptr;
            if (static unsigned frames = 0; profile && ++frames % 60 == 0)
                std::printf("[gs] 60 frames: %s\n[gs] %s\n[gs] since the start: %s\n", ps2gpu::GpuProfileReport().c_str(),
                            ps2gpu::RendererCounters().c_str(), ps2gpu::SubmitStats().c_str());
            if (!current.pending)
                return {};
            pictureIndex ^= 1u;
            if (direct && current.direct < 0)
            {
                // Two circuits blended, a few frames as the TV mode changes: made here, for Vulkan to show.
                PresentationFrame frame = finishPicture(current);
                if (frame.width)
                {
                    auto kept = std::make_shared<PresentationFrame>(frame);
                    ps2x::direct_display::show({VK_NULL_HANDLE, frame.width, frame.height, kept, kept->view ? kept->view.get() : kept->pixels.data()});
                }
                return frame;
            }
            // Vulkan shows it as soon as it is drawn: waiting for the one before keeps the game within a frame of the GPU.
            if (direct || ps2x::vblankRate() != 0u)
            {
                if (!previous.pending)
                    return {};
                const int64_t since = ps2x::HandOver::now();
                PresentationFrame frame = finishPicture(previous);
                for (const Circuit &c : current.circuits)
                    if (c.pixels)
                        slack = c.pixels->when.slack(since); // the last one's: they are handed over in order
                return frame;
            }
            if (deferred)
            {
                deferredReadback = int(submitted);
                return {};
            }
            return finishPicture(current);
        }

        void deferReadbacks() override { deferred = true; }
        int takeReadback() override { return std::exchange(deferredReadback, -1); }
        double gpuSlack() const override { return slack; }
        PresentationFrame finishReadback(int readback) override { return finishPicture(pictures[readback]); }

        uint32_t ReadVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y) const override
        {
            std::lock_guard<std::mutex> lock(mutex);
            gpu.SyncMemory(0, kVramBlocks, false);
            return gpu.model().memory.Read(base, bw, x, y, psm);
        }

        void WriteVram(uint32_t psm, uint32_t base, uint32_t bw, uint32_t x, uint32_t y, uint32_t value) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            gpu.SyncMemory(0, kVramBlocks, true);
            gpu.model().memory.Write(base, bw, x, y, psm, value);
        }

        void SnapshotVram(std::vector<uint8_t> &out) const override
        {
            std::lock_guard<std::mutex> lock(mutex);
            gpu.SyncMemory(0, kVramBlocks, false);
            const uint8_t *vram = gpu.model().memory.data();
            out.assign(vram, vram + VramSize);
        }

        bool ClearFramebuffer(const GSContext &, uint32_t) override { return false; }

        uint32_t ConsumeLocalToHostBytes(uint8_t *dst, uint32_t maxBytes) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            return dst ? gpu.model().Download(dst, maxBytes) : 0u;
        }

        GSTransferSnapshot GetTransferSnapshot() const override
        {
            std::lock_guard<std::mutex> lock(mutex);
            return transferNow();
        }

        // The paraLLEl-GS backend's format, so that a save state loads whichever engine made it.
        void SerializeState(ps2x::StateArchive &archive) override
        {
            std::lock_guard<std::mutex> lock(mutex);
            ps2host::gs::Gs &model = gpu.model();
            archive.tag("PGS.");
            std::vector<uint8_t> vram;
            if (!archive.loading())
            {
                gpu.SyncMemory(0, kVramBlocks, false);
                vram.assign(model.memory.data(), model.memory.data() + VramSize);
            }
            archive.vector(vram);
            if (archive.loading() && vram.size() != VramSize)
                throw std::runtime_error("save state has a different GS VRAM size");

            ps2host::gs::Gs::State state = model.state();
            ps2host::gs::GifState gif = model.gif;
            ParallelGS::RegisterState registers;
            ParallelGS::PrivRegisterState privileged = {}; // Present sets it
            ParallelGS::GIFPath paths[4] = {};
            GSTransferSnapshot transfer = transferNow();
            size_t transferBytes = model.TransferBytes(), uploadedBytes = 0;
            std::array<uint8_t, 16> fifoTail{};
            size_t fifoOffset = fifoTail.size();
            const bool loading = archive.loading();
            const auto move = [loading](auto &ours, auto &theirs) {
                if (loading)
                    ours = static_cast<std::remove_reference_t<decltype(ours)>>(theirs);
                else
                    theirs = static_cast<std::remove_reference_t<decltype(theirs)>>(ours);
            };
            const auto moveRegisters = [&] {
                for (int i = 0; i < 2; ++i)
                {
                    auto &ours = state.ctx[i];
                    auto &theirs = registers.ctx[i];
                    move(ours.tex0, theirs.tex0.bits), move(ours.tex1, theirs.tex1.bits), move(ours.clamp, theirs.clamp.bits);
                    move(ours.xyoffset, theirs.xyoffset.bits), move(ours.miptbp1, theirs.miptbl_1_3.bits);
                    move(ours.miptbp2, theirs.miptbl_4_6.bits), move(ours.scissor, theirs.scissor.bits);
                    move(ours.alpha, theirs.alpha.bits), move(ours.test, theirs.test.bits), move(ours.fba, theirs.fba.bits);
                    move(ours.frame, theirs.frame.bits), move(ours.zbuf, theirs.zbuf.bits);
                }
                move(state.prim, registers.prim.bits), move(state.prmodecont, registers.prmodecont.bits);
                move(state.texclut, registers.texclut.bits), move(state.texa, registers.texa.bits);
                move(state.fogcol, registers.fogcol.bits), move(state.dimx, registers.dimx.bits), move(state.dthe, registers.dthe.bits);
                move(state.colclamp, registers.colclamp.bits), move(state.pabe, registers.pabe.bits);
                move(state.bitbltbuf, registers.bitbltbuf.bits), move(state.trxpos, registers.trxpos.bits);
                move(state.trxreg, registers.trxreg.bits), move(state.trxdir, registers.trxdir.bits), move(state.scanmsk, registers.scanmsk.bits);
                move(gif.rgbaq, registers.rgbaq.bits), move(gif.st, registers.st.bits), move(gif.uv, registers.uv.bits);
                move(gif.q, registers.internal_q), move(state.cbp0, registers.cached_cbp[0]), move(state.cbp1, registers.cached_cbp[1]);
            };
            if (!loading)
            {
                // paraLLEl-GS keeps PRMODE's bits in PRIM.
                if (!(state.prmodecont & 1))
                    state.prim = (state.prim & 7) | (state.prmode & ~7ull);
                moveRegisters();
                registers.fog.bits = uint64_t(gif.fog) << 56;
                for (int i = 0; i < 4; ++i)
                {
                    const auto &path = gif.paths[i];
                    std::memcpy(&paths[i].tag, &path.tag_low, 8);
                    paths[i].tag.REGS = path.tag_high;
                    paths[i].reg = path.reg;
                    paths[i].loop = paths[i].tag.NLOOP - path.loops; // counted up there, down here
                }
                uploadedBytes = transfer.direction == 0 ? size_t(uint64_t(transfer.copiedPixels) * transferBytes / std::max(1u, transfer.totalPixels)) : 0;
            }
            archive.raw(&registers, sizeof(registers));
            archive.raw(&privileged, sizeof(privileged));
            for (ParallelGS::GIFPath &path : paths)
                archive.raw(&path, sizeof(path));
            archive.value(state.bitbltbuf);
            archive.value(state.trxreg);
            archive.value(transfer);
            archive.value(transferBytes);
            archive.value(uploadedBytes);
            archive.value(uploadTail);
            archive.value(uploadTailSize);
            archive.value(fifoTail);
            archive.value(fifoOffset);
            if (!loading)
                return;

            gpu.SyncMemory(0, kVramBlocks, true);
            std::memcpy(model.memory.data(), vram.data(), VramSize);
            moveRegisters();
            state.prmode = state.prim;
            gif.fog = uint8_t(registers.fog.bits >> 56);
            gif.prim = state.prim, gif.prmode = state.prmode, gif.prmodecont = state.prmodecont;
            for (int i = 0; i < 2; ++i)
                gif.xyoffset[i] = state.ctx[i].xyoffset;
            for (int i = 0; i < 4; ++i)
            {
                auto &path = gif.paths[i];
                std::memcpy(&path.tag_low, &paths[i].tag, 8);
                path.tag_high = paths[i].tag.REGS;
                path.reg = paths[i].reg;
                path.loops = paths[i].tag.NLOOP - paths[i].loop;
                path.nregs = paths[i].tag.NREG ? paths[i].tag.NREG : 16;
                path.format = paths[i].tag.FLG;
            }
            const uint32_t width = std::max(1u, bits(state.trxreg, 0, 12));
            state.trxdir = transfer.direction;
            state.trx_x = transfer.copiedPixels % width;
            state.trx_y = transfer.copiedPixels / width;
            state.trx_active = transfer.direction == 0 && transfer.copiedPixels < transfer.totalPixels;
            state.trx_partial = state.trx_partial_bytes = 0;
            state.read_bytes = uint32_t(transfer.direction == 1 ? transferBytes - transfer.localToHostPendingBytes : 0);
            model.gif = gif;
            model.Restore(state);
        }
    };
}
using namespace hardware_backend;

std::unique_ptr<GSRasterBackend> CreateHardwareGSBackend(GSRegisters &registers)
{
    gs_vulkan::leaveOutOverlayLayers();
    return std::make_unique<HardwareBackend>(registers);
}
