// Vulkan 1.0 renderer with the CRT shader (see renderer.h). The Vulkan loader (vulkan-1.dll, part of every
// graphics driver) is loaded at run time through SDL, so the program does not link against it and still starts
// on systems without Vulkan (it then falls back to OpenGL).
#pragma once

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "renderer.h"

class VkRenderer final : public Renderer {
public:
    ~VkRenderer() override { shutdown(); }

    bool init(SDL_Window* window, bool vsync, std::string& error) override;
    const char* name() const override { return "Vulkan"; }
    const std::string& info() const override { return info_; }
    void set_bezel(const uint32_t* argb, int w, int h) override;
    void output_size(int& w, int& h) override;
    void draw(const FrameDesc& f, const VideoSettings& vs) override;
    bool read_pixels(std::vector<uint32_t>& out, int& w, int& h) override;
    void present() override;
    void set_vsync(bool on) override;

private:
    struct Buffer {
        VkBuffer buf = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        void* ptr = nullptr;   // persistently mapped
        VkDeviceSize size = 0;
    };
    struct Texture {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
        int w = 0, h = 0, mips = 1;
    };
    struct Frame {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkSemaphore image_ready = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        Buffer staging;
    };
    static constexpr int kFrames = 2;   // frames in flight

    void shutdown();
    bool create_device(std::string& error);
    bool create_swapchain();            // false: nothing to draw into (window minimised) or an error
    void destroy_swapchain_parts();
    bool create_pipelines(std::string& error);
    bool create_buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage);
    void destroy_buffer(Buffer& b);
    bool create_texture(Texture& t, int w, int h, int mips);
    void destroy_texture(Texture& t);
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback = 0) const;
    void upload(VkCommandBuffer cmd, Texture& t, VkBuffer src, VkDeviceSize offset);

    SDL_Window* window_ = nullptr;
    std::string info_;
    bool vsync_ = true;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkPhysicalDevice gpu_ = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties mem_props_{};
    VkDevice device_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkQueue queue_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;

    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{0, 0};
    bool can_capture_ = false;          // swapchain images can be copied (TRANSFER_SRC)
    bool need_recreate_ = false;
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    std::vector<VkSemaphore> render_done_;   // one per swapchain image

    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkPipelineLayout pipe_layout_ = VK_NULL_HANDLE;
    VkPipeline pipe_crt_ = VK_NULL_HANDLE, pipe_blit_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;

    Texture tex_game_, tex_overlay_, tex_bezel_;
    Frame frames_[kFrames];
    int cur_ = 0;                        // frame in flight being built
    bool frame_pending_ = false;         // draw() submitted a frame that present() has to show
    uint32_t image_index_ = 0;
    Buffer capture_;
    int capture_frame_ = -1;             // frame whose picture is in capture_ (-1: none)
    int capture_w_ = 0, capture_h_ = 0;
    Afterglow afterglow_;
};
