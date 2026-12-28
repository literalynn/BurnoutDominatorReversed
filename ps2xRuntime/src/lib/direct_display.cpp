#if defined(_WIN32) && defined(PS2X_GS_PARALLEL)
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR
#endif
#include <windows.h>
#include <volk.h>
#endif
#include "runtime/direct_display.h"
#include "runtime/ee_idle_loops.h"

#if defined(_WIN32) && defined(PS2X_GS_PARALLEL)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "shaders/display_fxaa_frag.spv.h"
#include "shaders/display_picture_frag.spv.h"
#include "shaders/display_vert.spv.h"

namespace direct_display_impl
{
    using namespace ps2x::direct_display;
    using Clock = std::chrono::steady_clock;

    void check(VkResult result, const char *what)
    {
        if (result < 0)
            throw std::runtime_error(std::string(what) + " failed (VkResult " + std::to_string(result) + ")");
    }

    struct QueueLock
    {
        const Device &device;
        explicit QueueLock(const Device &d) : device(d) { d.lock(d.user); }
        ~QueueLock() { device.unlock(device.user); }
    };

    struct Buffer
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t *mapped = nullptr;
        VkDeviceSize size = 0;
    };
    struct Image
    {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkFramebuffer framebuffer = VK_NULL_HANDLE; // the FXAA one's
        uint32_t width = 0, height = 0;
    };

    // Frames shown so far, and the last one's size: the window asks at each turn of its loop, whoever holds the lock.
    std::atomic<uint64_t> g_frames{0};
    std::atomic<uint32_t> g_width{0}, g_height{0};

    // Everything made on the backend's device. Its functions throw when Vulkan fails; the callers below then give up.
    class Presenter
    {
        // More than the frames the game may have under way (two), so that waiting for a slot is rare.
        static constexpr unsigned kSlots = 4;
        enum Input { FromFrame, FromFxaa, FromOverlay, kInputs };
        struct Slot
        {
            VkCommandPool pool = VK_NULL_HANDLE;
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE; // signalled while the slot is free
            VkDescriptorSet sets[kInputs] = {};
            Buffer uploads[2];             // pixels on their way (upload)
            Image retired[2];              // images replaced while the GPU may read them
            std::shared_ptr<void> keep;    // the frame, and a view of it
            VkImageView view = VK_NULL_HANDLE;
        };

        Device d;
        HWND window;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkSurfaceFormatKHR format{};
        VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkDescriptorPool setPool = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        VkRenderPass windowPass = VK_NULL_HANDLE, fxaaPass = VK_NULL_HANDLE;
        VkPipeline picture = VK_NULL_HANDLE, overlayOver = VK_NULL_HANDLE, fxaa = VK_NULL_HANDLE;
        Slot slots[kSlots];
        unsigned slotIndex = 0;

        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkExtent2D extent{}, drawnExtent{}; // the size asked for; the images'
        bool swapchainVsync = false, stale = false;
        struct Target
        {
            VkImageView view;
            VkFramebuffer framebuffer;
            VkSemaphore drawn; // the presentation waits for it, so it is the image's, not the slot's
        };
        std::vector<Target> targets;
        // The next image to draw. The presentation engine may still show it: the GPU would then wait in the middle of the
        // game's next frame, so the frame waits here instead.
        VkFence acquired = VK_NULL_HANDLE;
        int target = -1;
        // How long the game's frame waits for that image. The card gives images back between two pieces of work: a game that
        // keeps it busy without a pause (16 samples a pixel) got none for up to 0.4 s, and the picture stood still.
        static constexpr std::chrono::nanoseconds kPatience{50'000'000};
        // FIFO: the monitor's period. Pictures one period apart: the monitor is the limit, and a faster game goes on without
        // an image. Further apart, the card is. 0 in the other modes, which always have an image to give.
        std::chrono::nanoseconds period{};
        Clock::time_point lastShown{};
        Clock::duration lastGap{}; // between the last two shown

        Image fxaaImage, overlayImage, pixelsImage; // the last holds a frame that came in host memory
        std::vector<uint8_t> overlayPixels;
        VkExtent2D overlaySize{};
        Frame frame{};
        bool overlayChanged = false, pixelsChanged = false;

    public:
        Look look;
        bool frameNew = false, changed = true; // what update() has left to show: a black window first
        Clock::time_point nextFrame{};

        Presenter(const Device &device, HWND w, const Look &first) : d(device), window(w), look(first)
        {
            try
            {
                VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
                info.hinstance = GetModuleHandleW(nullptr);
                info.hwnd = window;
                check(vkCreateWin32SurfaceKHR(d.instance, &info, nullptr, &surface), "vkCreateWin32SurfaceKHR");
                VkBool32 supported = VK_FALSE;
                check(vkGetPhysicalDeviceSurfaceSupportKHR(d.gpu, d.family, surface, &supported), "vkGetPhysicalDeviceSurfaceSupportKHR");
                if (!supported)
                    throw std::runtime_error("the graphics card cannot show images in this window");
                chooseFormat();
                makePipelines();
                makeSlots();
                makeSwapchain();
            }
            catch (...)
            {
                destroy();
                throw;
            }
        }
        ~Presenter() { destroy(); }
        Presenter(const Presenter &) = delete;
        Presenter &operator=(const Presenter &) = delete;

        const Frame &shown() const { return frame; }
        void refreshPeriod() // the window may have changed monitors
        {
            if (period.count() != 0)
                period = monitorPeriod();
        }
        void setFrame(Frame next)
        {
            frame = std::move(next);
            frameNew = true;
            pixelsChanged = frame.pixels != nullptr;
        }

        void setOverlay(const uint8_t *pixels, int width, int height)
        {
            if (!pixels)
                width = height = 0;
            overlaySize = {uint32_t(width), uint32_t(height)};
            overlayPixels.resize(size_t(width) * height * 4);
            const size_t row = size_t(width) * 4;
            for (int y = 0; y < height; ++y)
                std::memcpy(&overlayPixels[size_t(y) * row], pixels + size_t(height - 1 - y) * row, row);
            overlayChanged = changed = true;
        }

        // Shows the last frame. False: not now (the window has no size, or has no image to give yet, or needs new ones, which
        // only its own thread makes: Windows may send it messages meanwhile).
        bool present(bool onWindowThread)
        {
            if (stale || swapchainVsync != look.vsync || extent.width != uint32_t(look.width) || extent.height != uint32_t(look.height))
            {
                if (!onWindowThread)
                    return false;
                makeSwapchain();
            }
            // Nothing shown for a second: nothing takes the images (a locked session), and the game does not wait for that.
            const auto since = Clock::now() - lastShown;
            const bool patient = !onWindowThread && since < std::chrono::seconds(1) && std::max(since, lastGap) >= period * 5 / 4;
            if (!swapchain || !acquire(patient ? uint64_t(kPatience.count()) : 0u))
                return false;
            lastGap = Clock::now() - lastShown;
            lastShown += lastGap;

            Slot &slot = slots[slotIndex];
            slotIndex = (slotIndex + 1) % kSlots;
            wait(slot.fence);
            vkDestroyImageView(d.device, std::exchange(slot.view, VkImageView(VK_NULL_HANDLE)), nullptr);
            slot.keep = frame.keep;
            for (Image &retired : slot.retired)
                destroyImage(retired);
            check(vkResetCommandPool(d.device, slot.pool, 0), "vkResetCommandPool");
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            check(vkBeginCommandBuffer(slot.cmd, &begin), "vkBeginCommandBuffer");
            if (std::exchange(overlayChanged, false) && !overlayPixels.empty())
                upload(slot, 0, overlayImage, overlaySize, overlayPixels.data());
            if (std::exchange(pixelsChanged, false))
                upload(slot, 1, pixelsImage, {frame.width, frame.height}, frame.pixels);
            if (const VkImage image = frame.pixels ? pixelsImage.image : frame.image)
                slot.view = makeView(image, VK_FORMAT_R8G8B8A8_UNORM); // the backend's own may not exist (descriptor heaps)
            record(slot);
            check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer");

            const Target &shown = targets[size_t(target)];
            const uint32_t index = uint32_t(target);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &slot.cmd;
            submit.signalSemaphoreCount = 1;
            submit.pSignalSemaphores = &shown.drawn;
            VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            info.waitSemaphoreCount = 1;
            info.pWaitSemaphores = &shown.drawn;
            info.swapchainCount = 1;
            info.pSwapchains = &swapchain;
            info.pImageIndices = &index;
            check(vkResetFences(d.device, 1, &slot.fence), "vkResetFences");
            VkResult result;
            {
                QueueLock lock(d);
                check(vkQueueSubmit(d.queue, 1, &submit, slot.fence), "vkQueueSubmit");
                result = vkQueuePresentKHR(d.queue, &info);
            }
            target = -1;
            if (result == VK_ERROR_OUT_OF_DATE_KHR)
                stale = true;
            else
                check(result, "vkQueuePresentKHR");
            g_width = frame.width;
            g_height = frame.height;
            g_frames += frameNew;
            frameNew = changed = false;
            return true;
        }

        bool readFrame(std::vector<uint8_t> &pixels)
        {
            const size_t bytes = size_t(frame.width) * frame.height * 4;
            if (frame.pixels)
                pixels.assign(frame.pixels, frame.pixels + bytes);
            if (!frame.image)
                return frame.pixels != nullptr;
            Slot &slot = slots[slotIndex];
            slotIndex = (slotIndex + 1) % kSlots;
            wait(slot.fence);
            check(vkResetCommandPool(d.device, slot.pool, 0), "vkResetCommandPool");
            Buffer buffer;
            try
            {
                makeBuffer(buffer, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
                VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
                check(vkBeginCommandBuffer(slot.cmd, &begin), "vkBeginCommandBuffer");
                transition(slot.cmd, frame.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
                VkBufferImageCopy copy{};
                copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                copy.imageExtent = {frame.width, frame.height, 1};
                vkCmdCopyImageToBuffer(slot.cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer.buffer, 1, &copy);
                transition(slot.cmd, frame.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
                check(vkEndCommandBuffer(slot.cmd), "vkEndCommandBuffer");
                VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submit.commandBufferCount = 1;
                submit.pCommandBuffers = &slot.cmd;
                check(vkResetFences(d.device, 1, &slot.fence), "vkResetFences");
                {
                    QueueLock lock(d);
                    check(vkQueueSubmit(d.queue, 1, &submit, slot.fence), "vkQueueSubmit");
                }
                wait(slot.fence);
                pixels.assign(buffer.mapped, buffer.mapped + bytes);
            }
            catch (...)
            {
                destroyBuffer(buffer);
                throw;
            }
            destroyBuffer(buffer);
            return true;
        }

    private:
        void wait(VkFence fence)
        {
            const VkResult result = vkWaitForFences(d.device, 1, &fence, VK_TRUE, 5'000'000'000ull);
            check(result == VK_TIMEOUT ? VK_ERROR_DEVICE_LOST : result, "waiting for the GPU");
        }

        bool acquire(uint64_t patience)
        {
            if (target < 0)
            {
                check(vkResetFences(d.device, 1, &acquired), "vkResetFences");
                uint32_t index = 0;
                const VkResult result = vkAcquireNextImageKHR(d.device, swapchain, patience, VK_NULL_HANDLE, acquired, &index);
                if (result == VK_NOT_READY || result == VK_TIMEOUT)
                    return false;
                if (result == VK_ERROR_OUT_OF_DATE_KHR)
                {
                    stale = true;
                    return false;
                }
                check(result, "vkAcquireNextImageKHR");
                target = int(index);
            }
            const VkResult ready = vkWaitForFences(d.device, 1, &acquired, VK_TRUE, patience);
            check(ready, "vkWaitForFences");
            return ready == VK_SUCCESS;
        }

        void chooseFormat()
        {
            uint32_t count = 0;
            check(vkGetPhysicalDeviceSurfaceFormatsKHR(d.gpu, surface, &count, nullptr), "vkGetPhysicalDeviceSurfaceFormatsKHR");
            std::vector<VkSurfaceFormatKHR> formats(count);
            check(vkGetPhysicalDeviceSurfaceFormatsKHR(d.gpu, surface, &count, formats.data()), "vkGetPhysicalDeviceSurfaceFormatsKHR");
            for (const VkSurfaceFormatKHR &f : formats)
                if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
                {
                    format = f;
                    return;
                }
            throw std::runtime_error("the window has no 8-bit format");
        }

        VkRenderPass makePass(VkFormat color, VkAttachmentLoadOp load, VkImageLayout after, VkPipelineStageFlags before, VkPipelineStageFlags next)
        {
            VkAttachmentDescription attachment{};
            attachment.format = color;
            attachment.samples = VK_SAMPLE_COUNT_1_BIT;
            attachment.loadOp = load;
            attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachment.finalLayout = after;
            const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &reference;
            const VkSubpassDependency dependencies[2] = {
                {VK_SUBPASS_EXTERNAL, 0, before, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
                {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, next, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                 next == VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT ? VkAccessFlags(VK_ACCESS_SHADER_READ_BIT) : 0u, 0}};
            VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            info.attachmentCount = 1;
            info.pAttachments = &attachment;
            info.subpassCount = 1;
            info.pSubpasses = &subpass;
            info.dependencyCount = 2;
            info.pDependencies = dependencies;
            VkRenderPass pass = VK_NULL_HANDLE;
            check(vkCreateRenderPass(d.device, &info, nullptr, &pass), "vkCreateRenderPass");
            return pass;
        }

        template <size_t N>
        VkPipeline makePipeline(const uint32_t (&code)[N], VkRenderPass pass, bool blend)
        {
            VkShaderModule modules[2] = {};
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            module.codeSize = sizeof(spirv_display_vert);
            module.pCode = spirv_display_vert;
            VkResult result = vkCreateShaderModule(d.device, &module, nullptr, &modules[0]);
            module.codeSize = sizeof(code);
            module.pCode = code;
            if (result == VK_SUCCESS)
                result = vkCreateShaderModule(d.device, &module, nullptr, &modules[1]);
            VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
            for (int i = 0; i < 2; ++i)
            {
                stages[i].stage = i == 0 ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
                stages[i].module = modules[i];
                stages[i].pName = "main";
            }
            const VkPipelineVertexInputStateCreateInfo vertices{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            viewport.viewportCount = viewport.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            raster.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState over{};
            over.blendEnable = blend;
            over.srcColorBlendFactor = over.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            over.dstColorBlendFactor = over.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            over.colorWriteMask = 0xf;
            VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            blending.attachmentCount = 1;
            blending.pAttachments = &over;
            const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo dynamics{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            dynamics.dynamicStateCount = 2;
            dynamics.pDynamicStates = dynamic;
            VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            info.stageCount = 2;
            info.pStages = stages;
            info.pVertexInputState = &vertices;
            info.pInputAssemblyState = &assembly;
            info.pViewportState = &viewport;
            info.pRasterizationState = &raster;
            info.pMultisampleState = &samples;
            info.pColorBlendState = &blending;
            info.pDynamicState = &dynamics;
            info.layout = layout;
            info.renderPass = pass;
            if (result == VK_SUCCESS)
                result = vkCreateGraphicsPipelines(d.device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
            for (VkShaderModule m : modules)
                vkDestroyShaderModule(d.device, m, nullptr);
            check(result, "vkCreateGraphicsPipelines");
            return pipeline;
        }

        void makePipelines()
        {
            VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            check(vkCreateSampler(d.device, &sampler, nullptr, &nearest), "vkCreateSampler");
            sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
            check(vkCreateSampler(d.device, &sampler, nullptr, &linear), "vkCreateSampler");

            const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
            VkDescriptorSetLayoutCreateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            set.bindingCount = 1;
            set.pBindings = &binding;
            check(vkCreateDescriptorSetLayout(d.device, &set, nullptr, &setLayout), "vkCreateDescriptorSetLayout");
            VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            info.setLayoutCount = 1;
            info.pSetLayouts = &setLayout;
            check(vkCreatePipelineLayout(d.device, &info, nullptr, &layout), "vkCreatePipelineLayout");

            windowPass = makePass(format.format, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                  VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
            fxaaPass = makePass(VK_FORMAT_R8G8B8A8_UNORM, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            picture = makePipeline(spirv_display_picture_frag, windowPass, false);
            overlayOver = makePipeline(spirv_display_picture_frag, windowPass, true);
            fxaa = makePipeline(spirv_display_fxaa_frag, fxaaPass, false);
        }

        void makeSlots()
        {
            const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSlots * kInputs};
            VkDescriptorPoolCreateInfo sets{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            sets.maxSets = kSlots * kInputs;
            sets.poolSizeCount = 1;
            sets.pPoolSizes = &size;
            check(vkCreateDescriptorPool(d.device, &sets, nullptr, &setPool), "vkCreateDescriptorPool");
            const VkDescriptorSetLayout layouts[kInputs] = {setLayout, setLayout, setLayout};
            VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
            check(vkCreateFence(d.device, &fence, nullptr, &acquired), "vkCreateFence");
            fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            for (Slot &slot : slots)
            {
                VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
                pool.queueFamilyIndex = d.family;
                check(vkCreateCommandPool(d.device, &pool, nullptr, &slot.pool), "vkCreateCommandPool");
                VkCommandBufferAllocateInfo cmd{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
                cmd.commandPool = slot.pool;
                cmd.commandBufferCount = 1;
                check(vkAllocateCommandBuffers(d.device, &cmd, &slot.cmd), "vkAllocateCommandBuffers");
                check(vkCreateFence(d.device, &fence, nullptr, &slot.fence), "vkCreateFence");
                VkDescriptorSetAllocateInfo set{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
                set.descriptorPool = setPool;
                set.descriptorSetCount = kInputs;
                set.pSetLayouts = layouts;
                check(vkAllocateDescriptorSets(d.device, &set, slot.sets), "vkAllocateDescriptorSets");
            }
        }

        void waitIdle()
        {
            for (Slot &slot : slots)
                if (slot.fence)
                    vkWaitForFences(d.device, 1, &slot.fence, VK_TRUE, 1'000'000'000ull);
            if (target >= 0)
                vkWaitForFences(d.device, 1, &acquired, VK_TRUE, 1'000'000'000ull);
            QueueLock lock(d);
            vkQueueWaitIdle(d.queue); // the presentations, which no fence tells
        }

        void destroyTargets()
        {
            for (const Target &t : targets)
            {
                vkDestroyFramebuffer(d.device, t.framebuffer, nullptr);
                vkDestroyImageView(d.device, t.view, nullptr);
                vkDestroySemaphore(d.device, t.drawn, nullptr);
            }
            targets.clear();
            target = -1;
        }

        std::chrono::nanoseconds monitorPeriod() const
        {
            MONITORINFOEXW monitor{};
            monitor.cbSize = sizeof(monitor);
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            const bool known = GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
                               EnumDisplaySettingsW(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1; // 0, 1: "default"
            return std::chrono::nanoseconds(1'000'000'000ll / (known ? mode.dmDisplayFrequency : 60));
        }

        // For the window's size now and vsync: none while it is minimised.
        void makeSwapchain()
        {
            waitIdle();
            destroyTargets();
            stale = false;
            swapchainVsync = look.vsync;
            extent = {uint32_t(look.width), uint32_t(look.height)};
            VkSwapchainKHR old = std::exchange(swapchain, VkSwapchainKHR(VK_NULL_HANDLE));
            VkSurfaceCapabilitiesKHR can{};
            const VkResult known = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(d.gpu, surface, &can);
            if (known == VK_SUCCESS && can.currentExtent.width != 0 && can.currentExtent.height != 0 && look.width > 0 && look.height > 0)
            {
                VkPresentModeKHR modes[16];
                uint32_t count = 16;
                check(vkGetPhysicalDeviceSurfacePresentModesKHR(d.gpu, surface, &count, modes), "vkGetPhysicalDeviceSurfacePresentModesKHR");
                const auto has = [&](VkPresentModeKHR mode) { return std::find(modes, modes + count, mode) != modes + count; };
                VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
                info.surface = surface;
                info.imageFormat = format.format;
                info.imageColorSpace = format.colorSpace;
                info.imageExtent = can.currentExtent.width != UINT32_MAX ? can.currentExtent : extent;
                info.imageArrayLayers = 1;
                info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                info.preTransform = can.currentTransform;
                info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
                // With vsync, the newest frame at each refresh (mailbox); without mailbox the monitor's rate limits the frames
                // shown, not the game: see period.
                info.presentMode = look.vsync ? (has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR)
                                   : has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                   : has(VK_PRESENT_MODE_MAILBOX_KHR)   ? VK_PRESENT_MODE_MAILBOX_KHR
                                                                        : VK_PRESENT_MODE_FIFO_KHR;
                period = info.presentMode == VK_PRESENT_MODE_FIFO_KHR ? monitorPeriod() : std::chrono::nanoseconds{};
                // Without mailbox every frame waits its turn at the monitor: one image fewer is one refresh less to wait.
                info.minImageCount = info.presentMode == VK_PRESENT_MODE_FIFO_KHR ? can.minImageCount + 1u : std::max(4u, can.minImageCount + 1u);
                if (can.maxImageCount != 0)
                    info.minImageCount = std::min(info.minImageCount, can.maxImageCount);
                info.clipped = VK_TRUE;
                info.oldSwapchain = old;
                const VkResult made = vkCreateSwapchainKHR(d.device, &info, nullptr, &swapchain);
                vkDestroySwapchainKHR(d.device, old, nullptr);
                old = VK_NULL_HANDLE;
                check(made, "vkCreateSwapchainKHR");
                drawnExtent = info.imageExtent;
                makeTargets();
            }
            vkDestroySwapchainKHR(d.device, old, nullptr);
            if (known == VK_ERROR_SURFACE_LOST_KHR)
                check(known, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        }

        void makeTargets()
        {
            uint32_t count = 0;
            check(vkGetSwapchainImagesKHR(d.device, swapchain, &count, nullptr), "vkGetSwapchainImagesKHR");
            std::vector<VkImage> images(count);
            check(vkGetSwapchainImagesKHR(d.device, swapchain, &count, images.data()), "vkGetSwapchainImagesKHR");
            for (VkImage image : images)
            {
                Target &t = targets.emplace_back(Target{});
                t.view = makeView(image, format.format);
                t.framebuffer = makeFramebuffer(windowPass, t.view, drawnExtent.width, drawnExtent.height);
                const VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                check(vkCreateSemaphore(d.device, &info, nullptr, &t.drawn), "vkCreateSemaphore");
            }
        }

        VkImageView makeView(VkImage image, VkFormat imageFormat)
        {
            VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            info.image = image;
            info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            info.format = imageFormat;
            info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkImageView view = VK_NULL_HANDLE;
            check(vkCreateImageView(d.device, &info, nullptr, &view), "vkCreateImageView");
            return view;
        }
        VkFramebuffer makeFramebuffer(VkRenderPass pass, VkImageView view, uint32_t width, uint32_t height)
        {
            VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            info.renderPass = pass;
            info.attachmentCount = 1;
            info.pAttachments = &view;
            info.width = width;
            info.height = height;
            info.layers = 1;
            VkFramebuffer framebuffer = VK_NULL_HANDLE;
            check(vkCreateFramebuffer(d.device, &info, nullptr, &framebuffer), "vkCreateFramebuffer");
            return framebuffer;
        }

        VkDeviceMemory allocate(const VkMemoryRequirements &needs, VkMemoryPropertyFlags wanted)
        {
            VkPhysicalDeviceMemoryProperties memory;
            vkGetPhysicalDeviceMemoryProperties(d.gpu, &memory);
            for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
                if ((needs.memoryTypeBits >> i & 1u) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
                {
                    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                    info.allocationSize = needs.size;
                    info.memoryTypeIndex = i;
                    VkDeviceMemory made = VK_NULL_HANDLE;
                    check(vkAllocateMemory(d.device, &info, nullptr, &made), "vkAllocateMemory");
                    return made;
                }
            throw std::runtime_error("the graphics card has no such memory");
        }
        void makeBuffer(Buffer &b, VkDeviceSize size, VkBufferUsageFlags usage)
        {
            VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            info.size = b.size = size;
            info.usage = usage;
            check(vkCreateBuffer(d.device, &info, nullptr, &b.buffer), "vkCreateBuffer");
            VkMemoryRequirements needs;
            vkGetBufferMemoryRequirements(d.device, b.buffer, &needs);
            b.memory = allocate(needs, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            check(vkBindBufferMemory(d.device, b.buffer, b.memory, 0), "vkBindBufferMemory");
            void *mapped = nullptr;
            check(vkMapMemory(d.device, b.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
            b.mapped = static_cast<uint8_t *>(mapped);
        }
        void makeImage(Image &i, uint32_t width, uint32_t height, VkImageUsageFlags usage)
        {
            VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            info.imageType = VK_IMAGE_TYPE_2D;
            info.format = VK_FORMAT_R8G8B8A8_UNORM;
            info.extent = {i.width = width, i.height = height, 1};
            info.mipLevels = info.arrayLayers = 1;
            info.samples = VK_SAMPLE_COUNT_1_BIT;
            info.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
            check(vkCreateImage(d.device, &info, nullptr, &i.image), "vkCreateImage");
            VkMemoryRequirements needs;
            vkGetImageMemoryRequirements(d.device, i.image, &needs);
            i.memory = allocate(needs, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            check(vkBindImageMemory(d.device, i.image, i.memory, 0), "vkBindImageMemory");
            i.view = makeView(i.image, info.format);
        }
        void destroyBuffer(Buffer &b)
        {
            vkDestroyBuffer(d.device, b.buffer, nullptr);
            vkFreeMemory(d.device, b.memory, nullptr);
            b = {};
        }
        void destroyImage(Image &i)
        {
            vkDestroyFramebuffer(d.device, i.framebuffer, nullptr);
            vkDestroyImageView(d.device, i.view, nullptr);
            vkDestroyImage(d.device, i.image, nullptr);
            vkFreeMemory(d.device, i.memory, nullptr);
            i = {};
        }

        void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkPipelineStageFlags fromStage, VkAccessFlags fromAccess,
                        VkImageLayout to, VkPipelineStageFlags toStage, VkAccessFlags toAccess)
        {
            VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            barrier.srcAccessMask = fromAccess;
            barrier.dstAccessMask = toAccess;
            barrier.oldLayout = from;
            barrier.newLayout = to;
            barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image;
            barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, fromStage, toStage, 0, 0, nullptr, 0, nullptr, 1, &barrier);
        }

        // Pixels of that size into an image of their own; `which`: the slot's buffer for them.
        void upload(Slot &slot, int which, Image &image, VkExtent2D size, const uint8_t *pixels)
        {
            Buffer &buffer = slot.uploads[which];
            const size_t bytes = size_t(size.width) * size.height * 4;
            if (image.width != size.width || image.height != size.height)
            {
                slot.retired[which] = std::exchange(image, Image{});
                makeImage(image, size.width, size.height, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
            }
            if (buffer.size < bytes)
            {
                destroyBuffer(buffer);
                makeBuffer(buffer, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            }
            std::memcpy(buffer.mapped, pixels, bytes);
            transition(slot.cmd, image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            copy.imageExtent = {size.width, size.height, 1};
            vkCmdCopyBufferToImage(slot.cmd, buffer.buffer, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            transition(slot.cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
        }

        void draw(Slot &slot, VkPipeline pipeline, Input input, VkImageView view, VkSampler sampler, float x, float y, float width, float height,
                  VkExtent2D within)
        {
            const VkDescriptorImageInfo image{sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = slot.sets[input];
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &image;
            vkUpdateDescriptorSets(d.device, 1, &write, 0, nullptr);
            const VkViewport viewport{x, y, width, height, 0.0f, 1.0f};
            const VkRect2D scissor{{0, 0}, within};
            vkCmdBindPipeline(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdSetViewport(slot.cmd, 0, 1, &viewport);
            vkCmdSetScissor(slot.cmd, 0, 1, &scissor);
            vkCmdBindDescriptorSets(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &slot.sets[input], 0, nullptr);
            vkCmdDraw(slot.cmd, 3, 1, 0, 0);
        }

        void record(Slot &slot)
        {
            VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
            const bool smoothed = look.fxaa && slot.view;
            if (smoothed)
            {
                if (fxaaImage.width != frame.width || fxaaImage.height != frame.height)
                {
                    // A new resolution: rare enough to wait for the frames that read the old one.
                    for (Slot &other : slots)
                        if (&other != &slot)
                            wait(other.fence);
                    destroyImage(fxaaImage);
                    makeImage(fxaaImage, frame.width, frame.height, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
                    fxaaImage.framebuffer = makeFramebuffer(fxaaPass, fxaaImage.view, frame.width, frame.height);
                }
                pass.renderPass = fxaaPass;
                pass.framebuffer = fxaaImage.framebuffer;
                pass.renderArea.extent = {frame.width, frame.height};
                vkCmdBeginRenderPass(slot.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
                draw(slot, fxaa, FromFrame, slot.view, linear, 0.0f, 0.0f, float(frame.width), float(frame.height), pass.renderArea.extent);
                vkCmdEndRenderPass(slot.cmd);
            }
            const VkClearValue black{{{0.0f, 0.0f, 0.0f, 1.0f}}};
            pass.renderPass = windowPass;
            pass.framebuffer = targets[size_t(target)].framebuffer;
            pass.renderArea.extent = drawnExtent;
            pass.clearValueCount = 1;
            pass.pClearValues = &black;
            vkCmdBeginRenderPass(slot.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
            const float width = float(drawnExtent.width), height = float(drawnExtent.height);
            const float aspect = look.aspect > 0.0f ? look.aspect : width / height;
            const float shownWidth = std::min(width, height * aspect), shownHeight = shownWidth / aspect;
            if (slot.view)
                draw(slot, picture, smoothed ? FromFxaa : FromFrame, smoothed ? fxaaImage.view : slot.view, look.smooth ? linear : nearest,
                     (width - shownWidth) * 0.5f, (height - shownHeight) * 0.5f, shownWidth, shownHeight, drawnExtent);
            if (!overlayPixels.empty())
                draw(slot, overlayOver, FromOverlay, overlayImage.view, nearest, 0.0f, 0.0f, float(overlayImage.width), float(overlayImage.height), drawnExtent);
            vkCmdEndRenderPass(slot.cmd);
        }

        void destroy()
        {
            waitIdle();
            destroyTargets();
            vkDestroySwapchainKHR(d.device, swapchain, nullptr);
            vkDestroySurfaceKHR(d.instance, surface, nullptr);
            destroyImage(fxaaImage);
            destroyImage(overlayImage);
            destroyImage(pixelsImage);
            for (Slot &slot : slots)
            {
                for (Buffer &buffer : slot.uploads)
                    destroyBuffer(buffer);
                for (Image &retired : slot.retired)
                    destroyImage(retired);
                vkDestroyImageView(d.device, slot.view, nullptr);
                vkDestroyFence(d.device, slot.fence, nullptr);
                vkDestroyCommandPool(d.device, slot.pool, nullptr);
                slot.keep.reset();
            }
            vkDestroyFence(d.device, acquired, nullptr);
            for (VkPipeline pipeline : {picture, overlayOver, fxaa})
                vkDestroyPipeline(d.device, pipeline, nullptr);
            for (VkRenderPass pass : {windowPass, fxaaPass})
                vkDestroyRenderPass(d.device, pass, nullptr);
            vkDestroyPipelineLayout(d.device, layout, nullptr);
            vkDestroyDescriptorPool(d.device, setPool, nullptr);
            vkDestroyDescriptorSetLayout(d.device, setLayout, nullptr);
            vkDestroySampler(d.device, linear, nullptr);
            vkDestroySampler(d.device, nearest, nullptr);
        }
    };

    std::mutex g_mutex; // everything below; the backend's queue lock is taken inside it, never the other way round
    std::optional<Device> g_device;
    std::unique_ptr<Presenter> g_presenter;
    std::atomic<bool> g_active{false};
    HWND g_window = nullptr; // the child; the window thread's

    // g_mutex on the window's thread: under it, the backend's thread may present, and Windows then wait for this one to
    // answer a message. What the window does at each turn of its loop only tries the lock: that thread may be waiting for
    // an image, and the keyboard is read once a turn.
    struct WindowLock
    {
        WindowLock()
        {
            while (!g_mutex.try_lock())
            {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 1, QS_SENDMESSAGE);
                MSG message;
                PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            }
        }
        ~WindowLock() { g_mutex.unlock(); }
        WindowLock(const WindowLock &) = delete;
        WindowLock &operator=(const WindowLock &) = delete;
    };

    // Programs that record the window or draw over it do so from its OpenGL swap, and the Vulkan device runs without
    // their layers (gs_vulkan_common.h). Their part in this process, when they have one: the window swaps for them again.
    const char *openglHook()
    {
        static constexpr std::pair<const wchar_t *, const char *> kHooks[] = {{L"graphics-hook64.dll", "OBS"},
                                                                              {L"GameOverlayRenderer64.dll", "Steam's overlay"},
                                                                              {L"DiscordHook64.dll", "Discord's overlay"}};
        for (const auto &[module, name] : kHooks)
            if (GetModuleHandleW(module))
                return name;
        return nullptr;
    }

    // stopWindow() then destroys the presenter, on the window's thread.
    void giveUp(const std::exception &e)
    {
        g_active = false;
        std::printf("[display] the window's OpenGL shows the frames: %s\n", e.what());
    }

}

namespace ps2x::direct_display
{
    using namespace direct_display_impl;

    void setDevice(const Device &device)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_device = device;
    }

    void clearDevice()
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_active = false;
        g_presenter.reset();
        g_device.reset();
    }

    bool inUse() { return g_active; }
    bool active() { return g_active; }

    bool startWindow(void *window, const Look &look)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_device)
            return false;
        static const bool known = [] {
            WNDCLASSW c{};
            c.lpfnWndProc = DefWindowProcW;
            c.hInstance = GetModuleHandleW(nullptr);
            c.lpszClassName = L"BdrDirectDisplay";
            return RegisterClassW(&c) != 0;
        }();
        // Disabled: the mouse is the game's window's, behind this one.
        if (known)
            g_window = CreateWindowExW(WS_EX_NOPARENTNOTIFY | WS_EX_NOACTIVATE, L"BdrDirectDisplay", L"", WS_CHILD | WS_VISIBLE | WS_DISABLED, 0, 0, std::max(1, look.width),
                                       std::max(1, look.height), static_cast<HWND>(window), nullptr, GetModuleHandleW(nullptr), nullptr);
        try
        {
            if (!g_window)
                throw std::runtime_error("no window for them (error " + std::to_string(GetLastError()) + ")");
            g_presenter = std::make_unique<Presenter>(*g_device, g_window, look);
        }
        catch (const std::exception &e)
        {
            giveUp(e);
            if (g_window)
                DestroyWindow(std::exchange(g_window, nullptr));
            return false;
        }
        g_active = true;
        std::printf("[display] Vulkan shows the frames itself\n");
        return true;
    }

    void stopWindow()
    {
        WindowLock lock;
        g_active = false;
        g_presenter.reset();
        if (g_window)
            DestroyWindow(std::exchange(g_window, nullptr));
    }

    void setLook(const Look &look)
    {
        // The window first: the surface takes its size. Without g_mutex, as only this thread changes g_window, and moving
        // it may wait for messages.
        RECT now{};
        if (g_window && GetClientRect(g_window, &now) && (now.right != look.width || now.bottom != look.height) && look.width > 0 && look.height > 0)
            SetWindowPos(g_window, nullptr, 0, 0, look.width, look.height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
        std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
        if (lock && g_presenter && !(g_presenter->look == look))
        {
            g_presenter->look = look;
            g_presenter->changed = true;
        }
    }

    void setOverlay(const uint8_t *pixels, int width, int height)
    {
        WindowLock lock;
        if (g_presenter)
            g_presenter->setOverlay(pixels, width, height);
    }

    // Now, or when update() finds that it can, unless a newer frame comes first.
    static void present(bool onWindowThread)
    {
        Presenter &p = *g_presenter;
        const auto now = Clock::now();
        if (now < p.nextFrame)
            return;
        try
        {
            if (p.present(onWindowThread) && p.look.fpsLimit > 0)
                p.nextFrame = std::max(p.nextFrame + std::chrono::nanoseconds(1'000'000'000ll / p.look.fpsLimit), now);
        }
        catch (const std::exception &e)
        {
            giveUp(e);
        }
    }

    void show(Frame frame)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_active)
            return;
        g_presenter->setFrame(std::move(frame));
        present(false);
    }

    void update()
    {
        std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);
        if (!lock)
            return;
        static Clock::time_point nextLook{};
        if (const auto now = Clock::now(); g_active && now >= nextLook)
        {
            nextLook = now + std::chrono::seconds(1);
            // Not while paused: OpenGL would have no picture to show until the game goes on.
            if (const char *hook = ps2x::emulationPaused() ? nullptr : openglHook())
                return giveUp(std::runtime_error(std::string(hook) + " needs it"));
            g_presenter->refreshPeriod();
        }
        if (g_active && (g_presenter->frameNew || g_presenter->changed))
            present(true);
    }

    uint64_t framesShown(uint32_t &width, uint32_t &height)
    {
        const uint64_t frames = g_frames;
        width = g_width;
        height = g_height;
        return frames;
    }

    bool readFrame(std::vector<uint8_t> &pixels, uint32_t &width, uint32_t &height)
    {
        WindowLock lock;
        try
        {
            if (!g_active || !g_presenter->readFrame(pixels))
                return false;
            width = g_presenter->shown().width;
            height = g_presenter->shown().height;
            return true;
        }
        catch (const std::exception &e)
        {
            giveUp(e);
            return false;
        }
    }
}
#else
namespace ps2x::direct_display
{
    bool startWindow(void *, const Look &) { return false; }
    void stopWindow() {}
    bool active() { return false; }
    void setLook(const Look &) {}
    void setOverlay(const uint8_t *, int, int) {}
    void update() {}
    uint64_t framesShown(uint32_t &, uint32_t &) { return 0; }
    bool readFrame(std::vector<uint8_t> &, uint32_t &, uint32_t &) { return false; }
    bool inUse() { return false; }
}
#endif
