#include "vk_renderer.h"

#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

// SPIR-V of src/shaders/*, compiled by glslangValidator at build time (see CMakeLists.txt)
#include "blit_frag.h"
#include "crt_frag.h"
#include "quad_vert.h"

namespace {

// ---- Vulkan entry points, loaded at run time ----
#define VK_GLOBAL_FUNCS(X) X(vkCreateInstance) X(vkEnumerateInstanceLayerProperties)
#define VK_INSTANCE_FUNCS(X)                                                                                         \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties)                              \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties)                               \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)                             \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) X(vkGetPhysicalDeviceSurfacePresentModesKHR)                             \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkDestroySurfaceKHR)
#define VK_DEVICE_FUNCS(X)                                                                                           \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR)      \
    X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkQueueWaitIdle)     \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements)    \
    X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkInvalidateMappedMemoryRanges)            \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer)                      \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout)            \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets)         \
    X(vkUpdateDescriptorSets) X(vkCreateSampler) X(vkDestroySampler) X(vkCreateCommandPool) X(vkDestroyCommandPool)  \
    X(vkAllocateCommandBuffers) X(vkFreeCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer)                \
    X(vkResetCommandBuffer) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateFence) X(vkDestroyFence)            \
    X(vkWaitForFences) X(vkResetFences) X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer)  \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets)                    \
    X(vkCmdPushConstants) X(vkCmdSetViewport) X(vkCmdSetScissor) X(vkCmdDraw)

PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
#define VK_DECLARE(f) PFN_##f f;
VK_GLOBAL_FUNCS(VK_DECLARE)
VK_INSTANCE_FUNCS(VK_DECLARE)
VK_DEVICE_FUNCS(VK_DECLARE)
#undef VK_DECLARE

// 0xAARRGGBB in memory (little endian) is B, G, R, A
constexpr VkFormat kTexFormat = VK_FORMAT_B8G8R8A8_UNORM;

// what the CRT shader gets (push constants, std430 layout: 48 bytes)
struct CrtParams {
    float src_size[2], out_size[2];
    float scan, mask, curv, glow, vig, bright, sat;
    int32_t filter;
};
static_assert(sizeof(CrtParams) == 48, "push constant layout");

std::string vk_version(uint32_t v) {
    return std::to_string(VK_VERSION_MAJOR(v)) + "." + std::to_string(VK_VERSION_MINOR(v)) + "." +
           std::to_string(VK_VERSION_PATCH(v));
}

VkImageMemoryBarrier image_barrier(VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                                   VkAccessFlags dst, uint32_t mips = 1) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    return b;
}

// Box-filtered mipmaps of a straight-alpha ARGB picture (the bezel is usually shown smaller than it is).
// Returns all levels one after the other and their sizes.
std::vector<uint32_t> make_mips(const uint32_t* argb, int w, int h, std::vector<std::pair<int, int>>& sizes) {
    std::vector<uint32_t> all(argb, argb + (size_t)w * h);
    sizes.assign(1, {w, h});
    size_t prev = 0;
    while (w > 1 || h > 1) {
        const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        const size_t base = all.size();
        all.resize(base + (size_t)nw * nh);
        const uint32_t* src = &all[prev];
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                const int x0 = std::min(x * 2, w - 1), x1 = std::min(x * 2 + 1, w - 1);
                const int y0 = std::min(y * 2, h - 1), y1 = std::min(y * 2 + 1, h - 1);
                const uint32_t p[4] = {src[(size_t)y0 * w + x0], src[(size_t)y0 * w + x1], src[(size_t)y1 * w + x0],
                                       src[(size_t)y1 * w + x1]};
                uint32_t out = 0;
                for (int sh = 0; sh < 32; sh += 8) {
                    unsigned s = 0;
                    for (uint32_t q : p) s += (q >> sh) & 0xFF;
                    out |= ((s + 2) / 4) << sh;
                }
                all[base + (size_t)y * nw + x] = out;
            }
        prev = base;   // `src` is taken again after the next resize (the vector may move)
        w = nw;
        h = nh;
        sizes.push_back({w, h});
    }
    return all;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// start-up
// ---------------------------------------------------------------------------------------------------------------

bool VkRenderer::init(SDL_Window* window, bool vsync, std::string& error) {
    window_ = window;
    vsync_ = vsync;
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (!vkGetInstanceProcAddr) {
        error = std::string("no Vulkan loader: ") + SDL_GetError();
        return false;
    }
#define VK_LOAD_GLOBAL(f) f = reinterpret_cast<PFN_##f>(vkGetInstanceProcAddr(VK_NULL_HANDLE, #f));
    VK_GLOBAL_FUNCS(VK_LOAD_GLOBAL)
#undef VK_LOAD_GLOBAL
    if (!vkCreateInstance) {
        error = "the Vulkan loader has no vkCreateInstance";
        return false;
    }

    Uint32 n_ext = 0;
    const char* const* sdl_ext = SDL_Vulkan_GetInstanceExtensions(&n_ext);
    if (!sdl_ext) {
        error = std::string("no Vulkan surface extensions: ") + SDL_GetError();
        return false;
    }
    std::vector<const char*> exts(sdl_ext, sdl_ext + n_ext);

    // WRALLY_VK_VALIDATION=1: the Khronos validation layer (only if it is installed, e.g. with the Vulkan SDK)
    std::vector<const char*> layers;
    if (std::getenv("WRALLY_VK_VALIDATION") && vkEnumerateInstanceLayerProperties) {
        uint32_t nl = 0;
        vkEnumerateInstanceLayerProperties(&nl, nullptr);
        std::vector<VkLayerProperties> lp(nl);
        vkEnumerateInstanceLayerProperties(&nl, lp.data());
        for (const auto& l : lp)
            if (std::strcmp(l.layerName, "VK_LAYER_KHRONOS_validation") == 0) layers.push_back("VK_LAYER_KHRONOS_validation");
        std::printf("vulkan: validation layer %s\n", layers.empty() ? "not installed" : "on");
    }

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "World Rally (recompiled)";
    app.applicationVersion = 1;
    app.pEngineName = "wrally";
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = (uint32_t)exts.size();
    ici.ppEnabledExtensionNames = exts.data();
    ici.enabledLayerCount = (uint32_t)layers.size();
    ici.ppEnabledLayerNames = layers.data();
    VkResult r = vkCreateInstance(&ici, nullptr, &instance_);
    if (r != VK_SUCCESS) {
        error = "vkCreateInstance failed (" + std::to_string((int)r) + ")";
        instance_ = VK_NULL_HANDLE;
        return false;
    }
#define VK_LOAD_INSTANCE(f) f = reinterpret_cast<PFN_##f>(vkGetInstanceProcAddr(instance_, #f));
    VK_INSTANCE_FUNCS(VK_LOAD_INSTANCE)
#undef VK_LOAD_INSTANCE

    if (!SDL_Vulkan_CreateSurface(window, instance_, nullptr, &surface_)) {
        error = std::string("no Vulkan surface: ") + SDL_GetError();
        shutdown();
        return false;
    }
    if (!create_device(error) || !create_pipelines(error)) {
        shutdown();
        return false;
    }
    for (Frame& f : frames_) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool_;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkAllocateCommandBuffers(device_, &ai, &f.cmd) != VK_SUCCESS ||
            vkCreateSemaphore(device_, &si, nullptr, &f.image_ready) != VK_SUCCESS ||
            vkCreateFence(device_, &fi, nullptr, &f.fence) != VK_SUCCESS) {
            error = "cannot create the Vulkan frame objects";
            shutdown();
            return false;
        }
    }
    create_swapchain();   // may fail while the window is minimised: draw() tries again
    if (!swapchain_ && !(SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED)) {
        error = "cannot create the Vulkan swapchain";
        shutdown();
        return false;
    }
    return true;
}

bool VkRenderer::create_device(std::string& error) {
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(instance_, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    if (n) vkEnumeratePhysicalDevices(instance_, &n, gpus.data());

    // the best GPU with a queue that draws and presents to the window, and swapchain support
    // (WRALLY_VK_DEVICE=N picks the N-th usable one)
    const char* want = std::getenv("WRALLY_VK_DEVICE");
    int best_score = -1, usable = 0;
    for (VkPhysicalDevice g : gpus) {
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(g, nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> ext(ne);
        vkEnumerateDeviceExtensionProperties(g, nullptr, &ne, ext.data());
        bool has_swapchain = false;
        for (const auto& e : ext)
            if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) has_swapchain = true;
        if (!has_swapchain) continue;
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qf(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &nq, qf.data());
        int family = -1;
        for (uint32_t i = 0; i < nq && family < 0; i++) {
            VkBool32 present = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(g, i, surface_, &present);
            if ((qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present) family = (int)i;
        }
        if (family < 0) continue;
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(g, &p);
        int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3
                  : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                  : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1;
        if (want && std::atoi(want) == usable) score = 100;
        usable++;
        if (score > best_score) {
            best_score = score;
            gpu_ = g;
            queue_family_ = (uint32_t)family;
        }
    }
    if (!gpu_) {
        error = n ? "no Vulkan GPU can draw into the window" : "no Vulkan GPU found";
        return false;
    }
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu_, &props);
    vkGetPhysicalDeviceMemoryProperties(gpu_, &mem_props_);
    info_ = std::string(props.deviceName) + ", Vulkan " + vk_version(props.apiVersion);

    const float prio = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueFamilyIndex = queue_family_;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    const char* dev_ext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = dev_ext;
    if (vkCreateDevice(gpu_, &di, nullptr, &device_) != VK_SUCCESS) {
        device_ = VK_NULL_HANDLE;
        error = "vkCreateDevice failed (" + info_ + ")";
        return false;
    }
#define VK_LOAD_DEVICE(f) f = reinterpret_cast<PFN_##f>(vkGetDeviceProcAddr(device_, #f));
    VK_DEVICE_FUNCS(VK_LOAD_DEVICE)
#undef VK_LOAD_DEVICE
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);

    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = queue_family_;
    if (vkCreateCommandPool(device_, &pi, nullptr, &pool_) != VK_SUCCESS) {
        error = "vkCreateCommandPool failed";
        return false;
    }

    // the swapchain format decides the render pass: pick it now
    uint32_t nf = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &nf, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(nf);
    if (nf) vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surface_, &nf, formats.data());
    if (formats.empty()) {
        error = "the window has no Vulkan surface formats";
        return false;
    }
    // UNORM (no sRGB conversion): the shader does its own gamma, like the OpenGL path
    format_ = formats[0].format == VK_FORMAT_UNDEFINED ? VK_FORMAT_B8G8R8A8_UNORM : formats[0].format;
    for (const auto& f : formats)
        if (f.format == VK_FORMAT_R8G8B8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) format_ = f.format;
    for (const auto& f : formats)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) format_ = f.format;
    return true;
}

bool VkRenderer::create_pipelines(std::string& error) {
    // render pass: one colour attachment, cleared, shown afterwards (or copied for a screenshot)
    VkAttachmentDescription att{};
    att.format = format_;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ref;
    VkSubpassDependency deps[2]{};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;   // wait for the acquired image
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;                     // the screenshot copy reads the picture
    deps[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1;
    rpi.pAttachments = &att;
    rpi.subpassCount = 1;
    rpi.pSubpasses = &sub;
    rpi.dependencyCount = 2;
    rpi.pDependencies = deps;
    if (vkCreateRenderPass(device_, &rpi, nullptr, &render_pass_) != VK_SUCCESS) {
        error = "vkCreateRenderPass failed";
        return false;
    }

    // one texture per draw call
    VkDescriptorSetLayoutBinding bind{};
    bind.binding = 0;
    bind.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bind.descriptorCount = 1;
    bind.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 1;
    dli.pBindings = &bind;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    dpi.maxSets = 8;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &ps;
    VkPushConstantRange pcr{VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(CrtParams)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    if (vkCreateDescriptorSetLayout(device_, &dli, nullptr, &set_layout_) != VK_SUCCESS ||
        vkCreateDescriptorPool(device_, &dpi, nullptr, &desc_pool_) != VK_SUCCESS ||
        vkCreatePipelineLayout(device_, &pli, nullptr, &pipe_layout_) != VK_SUCCESS) {
        error = "cannot create the Vulkan pipeline layout";
        return false;
    }

    // linear, clamped, with mipmaps (used by the bezel; the other textures have one level)
    VkSamplerCreateInfo smi{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    smi.magFilter = VK_FILTER_LINEAR;
    smi.minFilter = VK_FILTER_LINEAR;
    smi.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    smi.addressModeU = smi.addressModeV = smi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    smi.maxLod = VK_LOD_CLAMP_NONE;
    if (vkCreateSampler(device_, &smi, nullptr, &sampler_) != VK_SUCCESS) {
        error = "vkCreateSampler failed";
        return false;
    }

    auto module = [&](const uint32_t* code, size_t bytes) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = bytes;
        mi.pCode = code;
        VkShaderModule m = VK_NULL_HANDLE;
        vkCreateShaderModule(device_, &mi, nullptr, &m);
        return m;
    };
    VkShaderModule vs = module(kQuadVertSpv, sizeof kQuadVertSpv);
    VkShaderModule fs_crt = module(kCrtFragSpv, sizeof kCrtFragSpv);
    VkShaderModule fs_blit = module(kBlitFragSpv, sizeof kBlitFragSpv);
    bool ok = vs && fs_crt && fs_blit;

    auto make = [&](VkShaderModule fs, bool blend, VkPipeline& out) {
        VkPipelineShaderStageCreateInfo st[2]{};
        st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        st[0].module = vs;
        st[0].pName = "main";
        st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        st[1].module = fs;
        st[1].pName = "main";
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba{};
        ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        if (blend) {   // straight alpha, like glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
            ba.blendEnable = VK_TRUE;
            ba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            ba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.colorBlendOp = VK_BLEND_OP_ADD;
            ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            ba.alphaBlendOp = VK_BLEND_OP_ADD;
        }
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = 1;
        cb.pAttachments = &ba;
        const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        gi.stageCount = 2;
        gi.pStages = st;
        gi.pVertexInputState = &vi;
        gi.pInputAssemblyState = &ia;
        gi.pViewportState = &vp;
        gi.pRasterizationState = &rs;
        gi.pMultisampleState = &ms;
        gi.pColorBlendState = &cb;
        gi.pDynamicState = &ds;
        gi.layout = pipe_layout_;
        gi.renderPass = render_pass_;
        gi.subpass = 0;
        return vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &gi, nullptr, &out) == VK_SUCCESS;
    };
    ok = ok && make(fs_crt, false, pipe_crt_) && make(fs_blit, true, pipe_blit_);
    if (vs) vkDestroyShaderModule(device_, vs, nullptr);
    if (fs_crt) vkDestroyShaderModule(device_, fs_crt, nullptr);
    if (fs_blit) vkDestroyShaderModule(device_, fs_blit, nullptr);
    if (!ok) error = "cannot create the Vulkan pipelines";
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------
// swapchain
// ---------------------------------------------------------------------------------------------------------------

bool VkRenderer::create_swapchain() {
    need_recreate_ = false;
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surface_, &caps) != VK_SUCCESS) return false;
    VkExtent2D ext = caps.currentExtent;
    if (ext.width == 0xFFFFFFFFu) {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window_, &w, &h);
        ext.width = (uint32_t)std::clamp(w, (int)caps.minImageExtent.width, (int)caps.maxImageExtent.width);
        ext.height = (uint32_t)std::clamp(h, (int)caps.minImageExtent.height, (int)caps.maxImageExtent.height);
    }
    VkSwapchainKHR old = swapchain_;
    if (old) {
        vkDeviceWaitIdle(device_);
        destroy_swapchain_parts();
    }
    if (ext.width == 0 || ext.height == 0) {   // minimised
        if (old) vkDestroySwapchainKHR(device_, old, nullptr);
        swapchain_ = VK_NULL_HANDLE;
        extent_ = {0, 0};
        return false;
    }

    uint32_t np = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &np, nullptr);
    std::vector<VkPresentModeKHR> modes(np);
    if (np) vkGetPhysicalDeviceSurfacePresentModesKHR(gpu_, surface_, &np, modes.data());
    auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;   // always there: vsync
    if (!vsync_) mode = has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR
                      : has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_FIFO_KHR;

    uint32_t count = std::max(2u, caps.minImageCount + 1);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    can_capture_ = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha))
        for (uint32_t b = 1; b; b <<= 1)
            if (caps.supportedCompositeAlpha & b) { alpha = (VkCompositeAlphaFlagBitsKHR)b; break; }

    VkSwapchainCreateInfoKHR si{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    si.surface = surface_;
    si.minImageCount = count;
    si.imageFormat = format_;
    si.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    si.imageExtent = ext;
    si.imageArrayLayers = 1;
    si.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (can_capture_ ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    si.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    si.preTransform = caps.currentTransform;
    si.compositeAlpha = alpha;
    si.presentMode = mode;
    si.clipped = VK_TRUE;
    si.oldSwapchain = old;
    const VkResult r = vkCreateSwapchainKHR(device_, &si, nullptr, &swapchain_);
    if (old) vkDestroySwapchainKHR(device_, old, nullptr);
    if (r != VK_SUCCESS) {
        swapchain_ = VK_NULL_HANDLE;
        extent_ = {0, 0};
        return false;
    }
    extent_ = ext;

    uint32_t ni = 0;
    vkGetSwapchainImagesKHR(device_, swapchain_, &ni, nullptr);
    images_.resize(ni);
    vkGetSwapchainImagesKHR(device_, swapchain_, &ni, images_.data());
    views_.assign(ni, VK_NULL_HANDLE);
    framebuffers_.assign(ni, VK_NULL_HANDLE);
    render_done_.assign(ni, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < ni; i++) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = images_[i];
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format_;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(device_, &vi, nullptr, &views_[i]);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = render_pass_;
        fi.attachmentCount = 1;
        fi.pAttachments = &views_[i];
        fi.width = ext.width;
        fi.height = ext.height;
        fi.layers = 1;
        vkCreateFramebuffer(device_, &fi, nullptr, &framebuffers_[i]);
        VkSemaphoreCreateInfo smi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        vkCreateSemaphore(device_, &smi, nullptr, &render_done_[i]);
    }
    return true;
}

void VkRenderer::destroy_swapchain_parts() {
    for (VkFramebuffer f : framebuffers_) if (f) vkDestroyFramebuffer(device_, f, nullptr);
    for (VkImageView v : views_) if (v) vkDestroyImageView(device_, v, nullptr);
    for (VkSemaphore s : render_done_) if (s) vkDestroySemaphore(device_, s, nullptr);
    framebuffers_.clear();
    views_.clear();
    render_done_.clear();
    images_.clear();
}

void VkRenderer::set_vsync(bool on) {
    if (on == vsync_) return;
    vsync_ = on;
    need_recreate_ = true;   // the present mode belongs to the swapchain
}

void VkRenderer::output_size(int& w, int& h) { SDL_GetWindowSizeInPixels(window_, &w, &h); }

// ---------------------------------------------------------------------------------------------------------------
// buffers and textures
// ---------------------------------------------------------------------------------------------------------------

uint32_t VkRenderer::memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags fallback) const {
    for (VkMemoryPropertyFlags flags : {want, fallback}) {
        if (!flags) continue;
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (mem_props_.memoryTypes[i].propertyFlags & flags) == flags) return i;
    }
    return UINT32_MAX;
}

bool VkRenderer::create_buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bi, nullptr, &b.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device_, b.buf, &req);
    // read back buffers prefer cached memory (fast CPU reads), upload buffers plain coherent memory
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const uint32_t type = (usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)
                              ? memory_type(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, host)
                              : memory_type(req.memoryTypeBits, host);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    if (type == UINT32_MAX || vkAllocateMemory(device_, &ai, nullptr, &b.mem) != VK_SUCCESS) {
        destroy_buffer(b);
        return false;
    }
    vkBindBufferMemory(device_, b.buf, b.mem, 0);
    if (vkMapMemory(device_, b.mem, 0, VK_WHOLE_SIZE, 0, &b.ptr) != VK_SUCCESS) {
        destroy_buffer(b);
        return false;
    }
    b.size = size;
    return true;
}

void VkRenderer::destroy_buffer(Buffer& b) {
    if (b.ptr) vkUnmapMemory(device_, b.mem);
    if (b.buf) vkDestroyBuffer(device_, b.buf, nullptr);
    if (b.mem) vkFreeMemory(device_, b.mem, nullptr);
    b = Buffer();
}

bool VkRenderer::create_texture(Texture& t, int w, int h, int mips) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = kTexFormat;
    ii.extent = {(uint32_t)w, (uint32_t)h, 1};
    ii.mipLevels = (uint32_t)mips;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &ii, nullptr, &t.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device_, t.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX) {   // any type the image accepts
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; i++)
            if (req.memoryTypeBits & (1u << i)) { ai.memoryTypeIndex = i; break; }
    }
    if (vkAllocateMemory(device_, &ai, nullptr, &t.mem) != VK_SUCCESS) {
        destroy_texture(t);
        return false;
    }
    vkBindImageMemory(device_, t.image, t.mem, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = t.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = kTexFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, (uint32_t)mips, 0, 1};
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = desc_pool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &set_layout_;
    if (vkCreateImageView(device_, &vi, nullptr, &t.view) != VK_SUCCESS ||
        vkAllocateDescriptorSets(device_, &dai, &t.set) != VK_SUCCESS) {
        destroy_texture(t);
        return false;
    }
    VkDescriptorImageInfo di{sampler_, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    wr.dstSet = t.set;
    wr.dstBinding = 0;
    wr.descriptorCount = 1;
    wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    wr.pImageInfo = &di;
    vkUpdateDescriptorSets(device_, 1, &wr, 0, nullptr);
    t.w = w;
    t.h = h;
    t.mips = mips;
    t.layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

void VkRenderer::destroy_texture(Texture& t) {
    if (t.set) vkFreeDescriptorSets(device_, desc_pool_, 1, &t.set);
    if (t.view) vkDestroyImageView(device_, t.view, nullptr);
    if (t.image) vkDestroyImage(device_, t.image, nullptr);
    if (t.mem) vkFreeMemory(device_, t.mem, nullptr);
    t = Texture();
}

// Copies one picture (all mip levels one after the other, starting at `offset`) from a buffer into a texture.
void VkRenderer::upload(VkCommandBuffer cmd, Texture& t, VkBuffer src, VkDeviceSize offset) {
    // the previous frame may still sample the texture: the barrier orders the copy after it
    VkImageMemoryBarrier b = image_barrier(t.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                                           VK_ACCESS_TRANSFER_WRITE_BIT, (uint32_t)t.mips);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    std::vector<VkBufferImageCopy> regions;
    int w = t.w, h = t.h;
    for (int m = 0; m < t.mips; m++) {
        VkBufferImageCopy c{};
        c.bufferOffset = offset;
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, (uint32_t)m, 0, 1};
        c.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
        regions.push_back(c);
        offset += (VkDeviceSize)w * h * 4;
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
    }
    vkCmdCopyBufferToImage(cmd, src, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, (uint32_t)regions.size(), regions.data());
    b = image_barrier(t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, (uint32_t)t.mips);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
    t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void VkRenderer::set_bezel(const uint32_t* argb, int w, int h) {
    if (!device_ || !argb || w <= 0 || h <= 0) return;
    vkDeviceWaitIdle(device_);
    destroy_texture(tex_bezel_);
    std::vector<std::pair<int, int>> sizes;
    const std::vector<uint32_t> px = make_mips(argb, w, h, sizes);
    Buffer staging;
    if (!create_texture(tex_bezel_, w, h, (int)sizes.size()) ||
        !create_buffer(staging, px.size() * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
        destroy_texture(tex_bezel_);
        destroy_buffer(staging);
        std::fprintf(stderr, "vulkan: cannot create the bezel texture\n");
        return;
    }
    std::memcpy(staging.ptr, px.data(), px.size() * 4);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool_;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device_, &ai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    upload(cmd, tex_bezel_, staging.buf, 0);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue_);
    vkFreeCommandBuffers(device_, pool_, 1, &cmd);
    destroy_buffer(staging);
}

// ---------------------------------------------------------------------------------------------------------------
// frames
// ---------------------------------------------------------------------------------------------------------------

void VkRenderer::draw(const FrameDesc& f, const VideoSettings& vs) {
    frame_pending_ = false;
    capture_frame_ = -1;
    if (!device_) return;

    int ww = 0, wh = 0;
    output_size(ww, wh);
    if (need_recreate_ || !swapchain_ || (uint32_t)ww != extent_.width || (uint32_t)wh != extent_.height) {
        if (ww <= 0 || wh <= 0) return;   // minimised
        if (!create_swapchain()) return;
    }

    Frame& fr = frames_[cur_];
    vkWaitForFences(device_, 1, &fr.fence, VK_TRUE, UINT64_MAX);
    VkResult r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, fr.image_ready, VK_NULL_HANDLE, &image_index_);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        need_recreate_ = true;
        return;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return;
    if (r == VK_SUBOPTIMAL_KHR) need_recreate_ = true;

    // textures with the size of this frame's pictures (sizes normally never change)
    auto fit = [&](Texture& t, int w, int h) {
        if (t.image && t.w == w && t.h == h) return true;
        vkDeviceWaitIdle(device_);
        destroy_texture(t);
        return create_texture(t, w, h, 1);
    };
    const bool game_ok = f.game && f.game_w > 0 && f.game_h > 0 && fit(tex_game_, f.game_w, f.game_h);
    const bool overlay_ok = f.overlay && f.overlay_w > 0 && f.overlay_h > 0 && fit(tex_overlay_, f.overlay_w, f.overlay_h);

    // this frame's pictures into its staging buffer
    const VkDeviceSize game_bytes = game_ok ? (VkDeviceSize)f.game_w * f.game_h * 4 : 0;
    const VkDeviceSize overlay_bytes = overlay_ok ? (VkDeviceSize)f.overlay_w * f.overlay_h * 4 : 0;
    if (fr.staging.size < game_bytes + overlay_bytes) {
        destroy_buffer(fr.staging);
        if (!create_buffer(fr.staging, game_bytes + overlay_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) return;
    }
    if (game_ok) std::memcpy(fr.staging.ptr, afterglow_.apply(f.game, f.game_w, f.game_h, vs.persistence), (size_t)game_bytes);
    if (overlay_ok) std::memcpy((uint8_t*)fr.staging.ptr + game_bytes, f.overlay, (size_t)overlay_bytes);

    vkResetFences(device_, 1, &fr.fence);
    VkCommandBuffer cmd = fr.cmd;
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    if (game_ok) upload(cmd, tex_game_, fr.staging.buf, 0);
    if (overlay_ok) upload(cmd, tex_overlay_, fr.staging.buf, game_bytes);

    VkClearValue clear{};
    clear.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = render_pass_;
    rbi.framebuffer = framebuffers_[image_index_];
    rbi.renderArea = {{0, 0}, extent_};
    rbi.clearValueCount = 1;
    rbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    const VkRect2D scissor{{0, 0}, extent_};
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    auto quad = [&](VkPipeline pipe, const Texture& t, const SDL_Rect& rc) {
        if (rc.w <= 0 || rc.h <= 0) return;
        const VkViewport vp{(float)rc.x, (float)rc.y, (float)rc.w, (float)rc.h, 0.0f, 1.0f};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout_, 0, 1, &t.set, 0, nullptr);
        vkCmdDraw(cmd, 4, 1, 0, 0);
    };
    const bool bezel = f.bezel_dst && tex_bezel_.image;
    if (bezel && !f.bezel_on_top) quad(pipe_blit_, tex_bezel_, *f.bezel_dst);   // a plain background picture goes first
    if (game_ok) {
        CrtParams p{};
        p.src_size[0] = (float)f.game_w;
        p.src_size[1] = (float)f.game_h;
        p.out_size[0] = (float)f.dst.w;
        p.out_size[1] = (float)f.dst.h;
        p.scan = vs.scanlines / 100.f;
        p.mask = vs.mask / 100.f;
        p.curv = vs.curvature / 100.f;
        p.glow = vs.glow / 100.f;
        p.vig = vs.vignette / 100.f;
        p.bright = vs.brightness / 100.f;
        p.sat = vs.saturation / 100.f;
        p.filter = vs.filter;
        vkCmdPushConstants(cmd, pipe_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        quad(pipe_crt_, tex_game_, f.dst);
    }
    if (bezel && f.bezel_on_top) quad(pipe_blit_, tex_bezel_, *f.bezel_dst);
    if (overlay_ok) quad(pipe_blit_, tex_overlay_, f.dst);
    vkCmdEndRenderPass(cmd);

    // screenshot: copy the finished picture into a buffer the CPU can read
    bool capture = false;
    if (f.capture && can_capture_) {
        const VkDeviceSize bytes = (VkDeviceSize)extent_.width * extent_.height * 4;
        if (capture_.size < bytes) {
            vkDeviceWaitIdle(device_);
            destroy_buffer(capture_);
            create_buffer(capture_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        }
        if (capture_.buf) {
            const VkImage img = images_[image_index_];
            VkImageMemoryBarrier b = image_barrier(img, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                                 nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy c{};
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.imageExtent = {extent_.width, extent_.height, 1};
            vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capture_.buf, 1, &c);
            b = image_barrier(img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                              VK_ACCESS_TRANSFER_READ_BIT, 0);
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr,
                                 0, nullptr, 1, &b);
            VkBufferMemoryBarrier hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            hb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            hb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            hb.buffer = capture_.buf;
            hb.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hb,
                                 0, nullptr);
            capture = true;
        }
    }
    vkEndCommandBuffer(cmd);

    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &fr.image_ready;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &render_done_[image_index_];
    if (vkQueueSubmit(queue_, 1, &si, fr.fence) != VK_SUCCESS) {
        std::fprintf(stderr, "vulkan: vkQueueSubmit failed\n");
        return;
    }
    frame_pending_ = true;
    if (capture) {
        capture_frame_ = cur_;
        capture_w_ = (int)extent_.width;
        capture_h_ = (int)extent_.height;
    }
}

bool VkRenderer::read_pixels(std::vector<uint32_t>& out, int& w, int& h) {
    if (capture_frame_ < 0) return false;
    vkWaitForFences(device_, 1, &frames_[capture_frame_].fence, VK_TRUE, UINT64_MAX);
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = capture_.mem;
    range.size = VK_WHOLE_SIZE;
    vkInvalidateMappedMemoryRanges(device_, 1, &range);   // needed for non-coherent (cached) memory
    w = capture_w_;
    h = capture_h_;
    out.resize((size_t)w * h);
    const uint32_t* src = static_cast<const uint32_t*>(capture_.ptr);
    const bool rgba = format_ == VK_FORMAT_R8G8B8A8_UNORM || format_ == VK_FORMAT_R8G8B8A8_SRGB;
    for (size_t i = 0; i < out.size(); i++) {
        uint32_t p = src[i];
        if (rgba) p = (p & 0xFF00FF00u) | ((p >> 16) & 0xFFu) | ((p & 0xFFu) << 16);
        out[i] = p | 0xFF000000u;
    }
    return true;
}

void VkRenderer::present() {
    if (!frame_pending_) return;
    frame_pending_ = false;
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &render_done_[image_index_];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &image_index_;
    const VkResult r = vkQueuePresentKHR(queue_, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) need_recreate_ = true;
    cur_ = (cur_ + 1) % kFrames;
}

void VkRenderer::shutdown() {
    if (device_) {
        vkDeviceWaitIdle(device_);
        destroy_texture(tex_game_);
        destroy_texture(tex_overlay_);
        destroy_texture(tex_bezel_);
        destroy_buffer(capture_);
        for (Frame& f : frames_) {
            destroy_buffer(f.staging);
            if (f.fence) vkDestroyFence(device_, f.fence, nullptr);
            if (f.image_ready) vkDestroySemaphore(device_, f.image_ready, nullptr);
            f = Frame();   // the command buffers go with the pool
        }
        destroy_swapchain_parts();
        if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
        if (pipe_crt_) vkDestroyPipeline(device_, pipe_crt_, nullptr);
        if (pipe_blit_) vkDestroyPipeline(device_, pipe_blit_, nullptr);
        if (pipe_layout_) vkDestroyPipelineLayout(device_, pipe_layout_, nullptr);
        if (desc_pool_) vkDestroyDescriptorPool(device_, desc_pool_, nullptr);
        if (set_layout_) vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
        if (sampler_) vkDestroySampler(device_, sampler_, nullptr);
        if (render_pass_) vkDestroyRenderPass(device_, render_pass_, nullptr);
        if (pool_) vkDestroyCommandPool(device_, pool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (instance_) {
        if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
        vkDestroyInstance(instance_, nullptr);
    }
    swapchain_ = VK_NULL_HANDLE;
    pipe_crt_ = pipe_blit_ = VK_NULL_HANDLE;
    pipe_layout_ = VK_NULL_HANDLE;
    desc_pool_ = VK_NULL_HANDLE;
    set_layout_ = VK_NULL_HANDLE;
    sampler_ = VK_NULL_HANDLE;
    render_pass_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
    device_ = VK_NULL_HANDLE;
    surface_ = VK_NULL_HANDLE;
    instance_ = VK_NULL_HANDLE;
    gpu_ = VK_NULL_HANDLE;
    frame_pending_ = false;
    capture_frame_ = -1;
}
