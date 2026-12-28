#pragma once

#include <cstdint>
#include <memory>
#include <vector>

// Frames shown by Vulkan itself. The GS backend's thread draws each finished frame into a swapchain, in a child window
// that covers the game's, with what the menu draws over it. The window's OpenGL drew them before: its commands and its
// swap kept the GPU from the backend's for about 0.45 ms a frame (docs/CHANGES.md). Windows only. With direct_display =
// false, without a backend that offers its device, or once something fails here, OpenGL shows the frames as before
// (shared_frames.h).
namespace ps2x::direct_display
{
    // Window, on its thread.
    struct Look
    {
        int width = 0, height = 0; // of the window's inside
        float aspect = 0.0f;       // the picture's width over its height; 0 fills the window
        bool smooth = true, fxaa = false, vsync = false;
        int fpsLimit = 0;
        bool operator==(const Look &) const = default;
    };
    bool startWindow(void *window, const Look &look); // a HWND: whether frames go to it from now on
    void stopWindow();
    bool active();              // still: false after a failure, the window then stops this and draws again
    void setLook(const Look &look); // at each turn of the window's loop: it may skip one
    // What to draw over the picture from the window's top left corner: width x height pixels in RGBA, colours multiplied by
    // alpha, rows from the bottom. No pixels: nothing.
    void setOverlay(const uint8_t *pixels, int width, int height);
    void update();              // shows the last frame again if anything above changed, or if it could not be shown at once
    uint64_t framesShown(uint32_t &width, uint32_t &height); // so far, and the last one's size
    bool readFrame(std::vector<uint8_t> &pixels, uint32_t &width, uint32_t &height); // the last one, for a screenshot

    // GS backend, on any one thread at a time.
    bool inUse(); // frames go to show() instead of host memory or the window's OpenGL
#ifdef VK_VERSION_1_0
    struct Device
    {
        VkInstance instance;
        VkPhysicalDevice gpu;
        VkDevice device;
        VkQueue queue; // the one the frames are drawn on
        uint32_t family;
        void (*lock)(void *user), (*unlock)(void *user); // around each use of the queue
        void *user;
    };
    struct Frame
    {
        // R8G8B8A8, sampled and copied from, in the shader-read layout for the fragment shader, its commands handed to the
        // queue. None: `pixels`, in host memory.
        VkImage image;
        uint32_t width, height;
        std::shared_ptr<void> keep; // holds either as long as it is needed
        const uint8_t *pixels = nullptr;
    };
#ifdef _WIN32
    void setDevice(const Device &device); // before startWindow
    void clearDevice();                   // before the device goes
    void show(Frame frame);
#else
    inline void setDevice(const Device &) {}
    inline void clearDevice() {}
    inline void show(Frame) {}
#endif
#endif
}
