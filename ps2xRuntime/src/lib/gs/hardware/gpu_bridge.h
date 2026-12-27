/* The GS drawn on the GPU: the GS model (gs.h) with its primitives handed to the
   Vulkan renderer (gs_renderer.h), and local memory kept in step on both sides. */

#ifndef PS2HOST_GPU_BRIDGE_H
#define PS2HOST_GPU_BRIDGE_H

#include <cstdint>
#include <memory>
#include <string>

#include "gs.h"
#include "gs_renderer.h"

namespace ps2host {

class GpuGs {
public:
    /* `pack`: [Burnout] images to draw in the textures' place, kept by the caller. */
    explicit GpuGs(ps2x::TexturePack* pack = nullptr);  // std::runtime_error: no Vulkan device that can draw it
    ~GpuGs();

    gs::Gs& model();
    std::string Describe() const;

    /* Before local memory's blocks [begin, end) (256 bytes each) are read or
       written on the CPU. */
    void SyncMemory(std::uint32_t begin, std::uint32_t end, bool write);
    /* The internal resolution: `scale` times the GS's each way (1-4). */
    void SetScale(std::uint32_t scale);
    /* [Burnout] The picture of `width` by `height` pixels at (x, y) in the
       buffer at FBP (pages), FBW wide, on its way back (GsPicture::Wait),
       drawn there or only in local memory (a film's). `psm`: a colour format.
       With `shown`, Vulkan shows it instead (GsPicture::shown). */
    std::shared_ptr<ps2gpu::GsPicture> ReadPicture(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t psm,
                                                   std::uint32_t x, std::uint32_t y, std::uint32_t width,
                                                   std::uint32_t height,
                                                   std::optional<ps2gpu::GsPicture::Shown> shown = {});
    /* What was drawn goes to the GPU. A lost device is made again here
       (std::runtime_error when it cannot be). */
    void EndFrame();

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace ps2host

#endif  /* PS2HOST_GPU_BRIDGE_H */
