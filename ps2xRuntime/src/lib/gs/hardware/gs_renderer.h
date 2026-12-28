/*
 * The GS on the GPU: the primitives the GS model (gs.h) has assembled, drawn
 * with Vulkan into render targets that stand for regions of the GS's local
 * memory, a copy of which is on the GPU too.
 *
 * Colours are in the GS's terms throughout: 0-255 per channel, with 0x80 as
 * 1.0 where the GS multiplies (vertex colour against texture, alpha as a blend
 * factor).
 *
 * Gpu is the device, which shows nothing itself.
 */

#ifndef PS2GPU_GS_RENDERER_H
#define PS2GPU_GS_RENDERER_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "runtime/frame_queue.h"
#include "runtime/texture_pack.h"

namespace ps2gpu {

/* [Burnout] An image drawn in the place of a texture (UploadTexture). */
struct GsImage {
    std::unique_ptr<ps2x::TexturePackImage> from;       // let go once it is on its way to the GPU
    enum Made : int { kWaiting, kMade, kFailed };
    std::atomic<int> made{kWaiting};                    // by the renderer: may be drawn, or never
};

/* A GPU device the GS renderer draws with: a Vulkan instance and device with
   one graphics queue (Vulkan 1.3, or 1.2 or 1.1 with its extensions). */
class Gpu : public std::enable_shared_from_this<Gpu> {
public:
    virtual ~Gpu() = default;
    virtual std::string Describe() const = 0;
};
std::shared_ptr<Gpu> CreateGpu(std::string* error);
/* [Burnout] Before the device goes: the window shows no frame of its any more (runtime/direct_display.h). */
void StopShowing();

/* A vertex as the GS has it after XYOFFSET: position in pixels (the GS samples
   at whole pixel coordinates), colour 0-255, and the texture coordinate as
   S/Q, T/Q over the texture's size (with UV, the host passes u / 16 / width,
   v / 16 / height and q = 1). */
struct GsVertex {
    float x, y;
    std::uint32_t z;
    std::uint8_t r, g, b, a;
    float s, t, q;
    std::uint8_t fog = 0xFF;            /* F: 255 keeps the colour, 0 is all FOGCOL */
};

/* TEX0.TFX: how the texel and the vertex colour combine. */
enum class TextureFunction : std::uint32_t { Modulate = 0, Decal = 1, Highlight = 2, Highlight2 = 3 };

/* ALPHA's operands: Cv = (A - B) * C / 128 + D. */
enum class BlendColour : std::uint32_t { Source = 0, Dest = 1, Zero = 2 };
enum class BlendAlpha : std::uint32_t { Source = 0, Dest = 1, Fix = 2 };

/* The state a batch of triangles is drawn with. */
struct GsDrawState {
    std::uint32_t fbp = 0, fbw = 1, psm = 0;            /* FRAME: the target */
    std::uint32_t fbmsk = 0;                             /* FRAME.FBMSK: bits not written */
    std::uint32_t width = 640, height = 448;            /* how much of it to make */
    std::int32_t scissor_x0 = 0, scissor_y0 = 0, scissor_x1 = 639, scissor_y1 = 447;   /* inclusive */
    bool gouraud = true;                                 /* else the last vertex's colour */
    /* A sprite (PRIM 6): on a target drawn larger, sampled where the GS
       samples - at its pixel's centre - not between (a 2D blit's strips met
       at seams of texels from beyond them). */
    bool sprite = false;
    /* A sprite (PRIM 6) at any internal resolution: what blends by the
       destination's alpha in the shader (ShaderBlend). */
    bool sprite_prim = false;

    /* [Burnout] A small sprite that shrinks part of the target onto itself, on a
       target drawn larger: drawn as at the PS2's own resolution, each GS
       pixel one colour and each texel the pixel at its middle. The game
       averages an area down to one pixel this way (how much of the sun shows,
       which sets its glare); sampled finely, only the area's middle counted. */
    bool reduces = false;

    /* Texturing (PRIM.TME): a texture uploaded under this key. */
    bool textured = false;
    std::uint64_t texture = 0;
    TextureFunction tfx = TextureFunction::Modulate;
    bool tcc = true;                                     /* TEX0.TCC: the texel's alpha counts */
    bool bilinear = false;                               /* TEX1: the four texels around */
    /* TEX1's mipmapping, per pixel (0: none - `bilinear` throughout): bit 1
       set, MXL in bits 2-4, MMIN 5-7, MMAG 8, LCM 9, L 10-11, K 16-27 (as
       TEX1 has them). A texture decoded with MXL + 1 levels holds levels 1
       and on below level 0 (GsTextureDecode). */
    std::uint32_t mip = 0;
    /* CLAMP: WMS/WMT 0 REPEAT, 1 CLAMP, 2 REGION_CLAMP (to MIN..MAX), 3
       REGION_REPEAT (MIN is a mask, MAX ORed in). */
    std::uint32_t wms = 0, wmt = 0, minu = 0, maxu = 0, minv = 0, maxv = 0;
    std::uint32_t tw = 0, th = 0;                        /* TEX0's size (0: the texture's own) */
    /* ...or a target sampled as the texture (render to texture): TEX0's TBP is
       the target's FBP * 32 and TBW its FBW. 24- and 16-bit texture formats
       read it as the GS would - TEXA's alpha, 16-bit colour to 5 bits. */
    bool texture_target = false;
    std::uint32_t tex_fbp = 0, tex_fbw = 0, tex_target_psm = 0;
    std::uint32_t tex_format = 0;                        /* 0 32-bit, 1 24-bit, 2 16-bit, 4 PSMT8H through the CLUT */
    std::uint32_t ta0 = 0, ta1 = 0x80;                   /* TEXA */
    bool aem = false;

    /* The alpha test (TEST.ATE, ATST, AREF, AFAIL). What a failing pixel
       writes: AFAIL 0 KEEP nothing, 1 FB_ONLY its colour (not depth), 2
       ZB_ONLY its depth (not colour), 3 RGB_ONLY its colour without alpha
       (not depth) - drawn as a second pass over the failing pixels. */
    bool alpha_test = false;
    std::uint32_t atst = 1, aref = 0, afail = 0;         /* ATST 1 is ALWAYS */

    /* The destination alpha test (TEST.DATE, DATM): a pixel is drawn only
       where the target's alpha bit (its alpha's top bit) equals DATM. */
    bool date = false;
    std::uint32_t datm = 0;

    /* Blending (PRIM.ABE) with ALPHA's operands and FIX. */
    bool blend = false;
    BlendColour a = BlendColour::Source, b = BlendColour::Dest, d = BlendColour::Dest;
    BlendAlpha c = BlendAlpha::Source;
    std::uint32_t fix = 0x80;
    bool pabe = false;                                   /* PABE: blend only where As >= 0x80 */

    /* Fog (PRIM.FGE): C = (F * C + (255 - F) * FOGCOL) / 256, colour only. */
    bool fog = false;
    std::uint32_t fogcol = 0;                            /* FOGCOL: R, G, B in bytes 0-2 */

    /* [Burnout] Dithering (DTHE) into a 16-bit target: DIMX, a signed 3-bit
       offset for each pixel of a 4 by 4 square, a nibble each. 0: none. */
    std::uint64_t dimx = 0;
    /* [Burnout] ...or, without the setting `dithering`: the draw the game dithers keeps all the bits of its colours. */
    bool whole = false;

    /* Depth (ZBUF, TEST.ZTE/ZTST): a depth buffer named by ZBP, as large as
       the target. ZTST 0 NEVER, 1 ALWAYS, 2 GEQUAL, 3 GREATER - the GS keeps
       the larger Z. Without `depth` nothing is tested or written. */
    bool depth = false;
    std::uint32_t zbp = 0, ztst = 1;
    bool depth_write = true;                             /* !ZBUF.ZMSK */

};

/* A texture in GS local memory, and how its texels expand: TEX0's TBP0 (in
   blocks), TBW, PSM and size, CLAMP's modes and region, TEXA, CSA, and the
   CLUT as the GS model holds it (256 RGBA entries; palettized formats). */
struct GsTextureDecode {
    std::uint32_t tbp = 0, tbw = 1, psm = 0, tw = 1, th = 1;
    std::uint32_t wms = 0, wmt = 0, minu = 0, maxu = 0, minv = 0, maxv = 0;
    std::uint32_t texa_lo = 0;      // TA0, and AEM at bit 15
    std::uint32_t ta1 = 0, csa = 0;
    /* Mipmap levels (1-7): level n, TW-n by TH-n from level_tbp[n] and
       level_tbw[n] (MIPTBP1/2), goes below level n-1 in the same image, at
       its left edge - the image tw wide, as tall as all of them. */
    std::uint32_t levels = 1;
    std::uint32_t level_tbp[7] = {}, level_tbw[7] = {};
    /* The CLUT as the GS model holds it, or null: the CLUT the GPU holds
       (ClutFromMemory, ClutRows) at this point of what is recorded. */
    const std::uint32_t* clut = nullptr;
};

/* A CLUT load (TEX0's CLD) from GS local memory, as the host's GS model does
   one: CBP (blocks), CPSM, CSA, an 8-bit texture's 256 entries or a 4-bit
   one's 16, 16-bit entries expanded by TEXA (TA0 and AEM at bit 15, TA1). */
struct GsClutLoad {
    std::uint32_t cbp = 0, cpsm = 0, csa = 0;
    bool eight = true;
    std::uint32_t texa_lo = 0, ta1 = 0;
};

/* A channel shuffle: a sprite drawn into a 16-bit view (VIEW_PSM) of a
   32-bit colour target, its texels a 16-bit view (TEX_PSM, Z16 or Z16S) of a
   depth buffer, copied 1:1 (the texel the pixel plus (du, dv)) - each 16-bit
   pixel a half of a 32-bit word (Burnout 3's fog: the depth's bits 8-15 into
   the picture's alpha). ChannelShuffle does it on the 32-bit target itself,
   as the GS would through memory: the bits WRITE16 of each 16-bit pixel the
   sprite covers (FRAME's mask), from its texel as the GS expands it (TEXA,
   AEM; FBA sets the alpha bit). The target and the depth buffer are named as
   they were made (FBP, FBW, CT32; ZBP and the size it was made at); the view
   can start further into the target (VIEW_FBP: Burnout 3's player 2, 224
   rows down), the texture further into the depth buffer (TBP). */
struct GsShuffle {
    std::uint32_t fbp = 0, fbw = 1, view_fbp = 0, view_psm = 0;
    std::int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;        /* the sprite in the view, ends exclusive */
    std::int32_t du = 0, dv = 0;
    std::uint32_t tbp = 0, tbw = 1, tex_psm = 0;        /* TEX0: TBP in blocks */
    std::uint32_t zbp = 0, zwidth = 0, zheight = 0;
    std::uint32_t write16 = 0;
    std::uint32_t ta0 = 0, ta1 = 0x80;
    bool aem = false, fba = false;
    /* [Burnout] Each pixel is the top half of a word of the target, its texel the bottom
       half of the depth buffer's word at the same place. */
    bool in_place = false;
};

/* [Burnout] A picture on its way back from the GPU (GsRenderer::ReadTarget). */
struct GsPicture {
    /* Where it lies in a frame of `width` by `height`, in GS pixels, over a colour (BGCOLOR): the renderer then hands
       that frame to runtime/direct_display.h, and nothing comes back but the word that the GPU has drawn it. */
    struct Shown {
        std::int32_t left, top;
        std::uint32_t width, height, background;
    };
    std::optional<Shown> shown;
    /* Once the renderer has handed the copy to the GPU: the picture's size,
       the internal resolution's, and what waits for the copy. */
    std::uint32_t width = 0, height = 0;
    std::function<const std::uint8_t*()> copied;
    std::atomic<bool> handed_over{false};
    ps2x::HandOver when;
    /* The picture's RGBA rows, the first at the top, once the GPU has copied
       them - from any thread; null when there are none (no such target, the
       device lost). They stay as long as this does. (A shown one: not null
       once drawn, and nothing to read there.) */
    const std::uint8_t* Wait() const {
        handed_over.wait(false);
        return copied ? copied() : nullptr;
    }
};

class GsRenderer {
public:
    virtual ~GsRenderer() = default;
    /* [Burnout] Columns [x, x + width) and rows [y, y + height) of a target,
       in GS pixels, as drawn so far, into `picture`: nothing waits here. */
    virtual void ReadTarget(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t psm, std::uint32_t x, std::uint32_t y,
                            std::uint32_t width, std::uint32_t height, std::shared_ptr<GsPicture> picture) = 0;
    /* The internal resolution: targets and depth buffers drawn `scale` times
       as large each way (1-4); textures, memory and everything read back
       stay in GS pixels. Changing it drops every target and depth buffer:
       what the GPU drew must be in local memory first; they come back from
       it. */
    virtual std::uint32_t Scale() const { return 1; }
    virtual void SetScale(std::uint32_t scale) { (void)scale; }
    /* [Burnout] An image of any size under a texture's key, for the draws whose GsDrawState::texture it then is: their
       coordinates, sizes and wrapping stay the texture's own (a region's repeat apart: never drawn with one). */
    virtual void UploadTexture(std::uint64_t key, std::shared_ptr<GsImage> image) = 0;
    /* Forgets a texture (after what is recorded has used it). */
    virtual void ReleaseTexture(std::uint64_t key) = 0;
    /* Triangles, three vertices each, in GS order. */
    virtual void DrawTriangles(const GsDrawState& state, const GsVertex* vertices, std::size_t count) = 0;
    /* The same, where the caller knows `state` is the last DrawTriangles'
       (or DrawTrianglesAgain's) but for `gouraud`: a renderer that compares
       each draw's state with the last may take less care. */
    virtual void DrawTrianglesAgain(const GsDrawState& state, const GsVertex* vertices, std::size_t count) {
        DrawTriangles(state, vertices, count);
    }
    /* `prims` primitives of `per` vertices each (3, or a sprite's 6), one
       after another in one state: as DrawTriangles for each, in order - a
       renderer may take them at once where nothing it does looks at them a
       primitive at a time. */
    virtual void DrawTriangleRun(const GsDrawState& state, const GsVertex* vertices, std::size_t per,
                                 std::size_t prims) {
        for (std::size_t i = 0; i < prims; ++i) DrawTriangles(state, vertices + i * per, per);
    }
    /* How many bytes of textures the bridge's cache may keep on the GPU (TextureFromMemory's images): a share
       of the device's own memory - past it, the least recently drawn go. */
    virtual std::uint64_t TextureBudget() const { return std::uint64_t(512) << 20; }
    /* Runs what has been drawn. */
    virtual void Flush() = 0;
    /* Hands what has been recorded to the GPU without waiting for it (once a
       frame, say), so that the GPU draws while the CPU goes on rather than
       all at once when something next waits. */
    virtual void Kick() {}
    /* GS local memory on the GPU: 4 MB, as the GS lays it out, which targets
       and depth buffers are swizzled into and out of without the CPU. Blocks
       are 256 bytes; [begin, end) in blocks. Nothing waits but MemoryRead. */
    /* The CPU's copy of blocks, into the GPU's. */
    virtual void MemoryWrite(std::uint32_t begin, std::uint32_t end, const std::uint8_t* bytes) = 0;
    /* The GPU's copy of blocks, into `bytes` (runs what is recorded, waits). */
    virtual void MemoryRead(std::uint32_t begin, std::uint32_t end, std::uint8_t* bytes) = 0;
    /* Words of the GPU's copy patched under masks - `count` of (word index,
       value, mask), the mask's bits set taken from the value - in turn with
       what is recorded, nothing waiting: part of a block written over what
       the GPU drew there, without bringing it back. */
    virtual void MemoryPatch(const std::uint32_t* words, std::size_t count) { (void)words, (void)count; }
    /* A target's rows [first_row, rows), columns [first_col, cols), into GPU
       memory at FBP as its PSM lays them out (CT32, CT24, CT16, CT16S); false
       if there is none. */
    virtual bool TargetToMemory(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t psm, std::uint32_t cols,
                                std::uint32_t rows, std::uint32_t first_row = 0, std::uint32_t first_col = 0) = 0;
    /* A target, made at this size if there is none, loaded from GPU memory. */
    virtual void TargetFromMemory(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t psm, std::uint32_t width,
                                  std::uint32_t height) = 0;
    /* The same for the depth buffer at ZBP of this size, laid out by ZPSM
       (Z32, Z24, Z16, Z16S) FBW pages wide. */
    virtual bool DepthToMemory(std::uint32_t zbp, std::uint32_t width, std::uint32_t height, std::uint32_t fbw,
                               std::uint32_t zpsm, std::uint32_t cols, std::uint32_t rows,
                               std::uint32_t first_row = 0, std::uint32_t first_col = 0) = 0;
    virtual void DepthFromMemory(std::uint32_t zbp, std::uint32_t width, std::uint32_t height, std::uint32_t fbw,
                                 std::uint32_t zpsm) = 0;
    /* A texture decoded from GPU memory, as the host's software GS decodes
       one (GsTextureDecode); replaces what the key named. */
    virtual void TextureFromMemory(std::uint64_t key, const GsTextureDecode& decode) = 0;
    /* The GPU's CLUT - the 256 RGBA entries textures decoded on the GPU with
       no CLUT of their own read - loaded from GPU memory, in order with what
       is recorded: a CLUT the GPU drew never waits to come back. */
    virtual void ClutFromMemory(const GsClutLoad& load) = 0;
    /* Rows of the GPU's CLUT (16 entries each; bit r of `rows` for row r)
       from the host's copy, `clut` being all 256 entries. */
    virtual void ClutRows(const std::uint32_t* clut, std::uint32_t rows) = 0;
    /* GsShuffle, on the target's image (and nothing in memory): false when
       this renderer cannot, the draw then made as it is. */
    virtual bool CanShuffle() const { return false; }
    virtual void ChannelShuffle(const GsShuffle& shuffle) { (void)shuffle; }
    /* For the TargetFromMemory / TargetRowsFromMemory calls that follow: an
       image drawn larger (the internal resolution) keeps its own colour
       where memory differs from it in alpha alone - another view's write
       into its alpha (Burnout 3's depth into the frame's alpha, through a
       16-bit view) leaves the picture as fine as it was drawn, rather than
       as memory holds it (a GS pixel a square). Where the colour differs,
       memory's, as ever. */
    virtual void ReloadKeepsColour(bool keep) { (void)keep; }
    /* TargetFromMemory / DepthFromMemory for rows [first_row, first_row +
       rows) alone (the rest of the image as it is) - of a target, columns
       [first_col, end_col) of them. */
    virtual void TargetRowsFromMemory(std::uint32_t fbp, std::uint32_t fbw, std::uint32_t psm, std::uint32_t width,
                                      std::uint32_t height, std::uint32_t first_row, std::uint32_t rows,
                                      std::uint32_t first_col = 0, std::uint32_t end_col = ~0u) {
        (void)first_row, (void)rows, (void)first_col, (void)end_col;
        TargetFromMemory(fbp, fbw, psm, width, height);
    }
    virtual void DepthRowsFromMemory(std::uint32_t zbp, std::uint32_t width, std::uint32_t height, std::uint32_t fbw,
                                     std::uint32_t zpsm, std::uint32_t first_row, std::uint32_t rows) {
        (void)first_row, (void)rows;
        DepthFromMemory(zbp, width, height, fbw, zpsm);
    }
};
/* `packs`: UploadTexture will be called. */
std::unique_ptr<GsRenderer> CreateGsRenderer(Gpu& gpu, std::string* error, bool packs = false);
/* The GPU's device lost (a submission, present or wait said VK_ERROR_DEVICE_LOST): the renderer on it draws
   nothing more, and its owner makes it again. */
bool DeviceLost();
void DeviceMadeAgain();
/* `inner` on a thread of its own (threaded_renderer.cpp): what only hands
   work over is queued and made there in order; what answers or reads waits
   for the queue to empty first. One caller thread. */
std::unique_ptr<GsRenderer> MakeThreadedGsRenderer(std::unique_ptr<GsRenderer> inner);

/* How often the CPU has waited for the GPU to finish what was submitted, and
   for how long in all: "N submissions, S s waiting". */
std::string SubmitStats();
/* What went into the command buffers since the last call: barriers, layout
   transitions, compute dispatches, draws, rendering passes, feedback copies. */
std::string RendererCounters();
/* The GPU's time on the frames' command buffers, in all (nanoseconds; 0
   where the GPU keeps no time). */
std::uint64_t GpuBusyNanoseconds();
/* PS2HOST_GPU_PROFILE: the GPU's time since the last call, by what it did. */
std::string GpuProfileReport();

}  // namespace ps2gpu

#endif  /* PS2GPU_GS_RENDERER_H */
