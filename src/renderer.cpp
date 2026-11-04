#include "renderer.h"

#include <algorithm>
#include <cmath>

#include "gl_renderer.h"
#ifdef WRALLY_HAVE_VULKAN
#include "vk_renderer.h"
#endif

SDL_WindowFlags renderer_window_flag(int backend) {
    switch (backend) {
    case VideoSettings::kBackendVulkan: return SDL_WINDOW_VULKAN;
    case VideoSettings::kBackendOpenGL: return SDL_WINDOW_OPENGL;
    default: return 0;
    }
}

std::unique_ptr<Renderer> make_renderer(int backend) {
    switch (backend) {
#ifdef WRALLY_HAVE_VULKAN
    case VideoSettings::kBackendVulkan: return std::make_unique<VkRenderer>();
#endif
    case VideoSettings::kBackendOpenGL: return std::make_unique<GlRenderer>();
    default: return nullptr;
    }
}

bool vulkan_built_in() {
#ifdef WRALLY_HAVE_VULKAN
    return true;
#else
    return false;
#endif
}

// Each phosphor dot keeps glowing after the beam has passed: per channel the shown light is the new picture or the
// faded previous light, whichever is brighter. Done in linear light on the 256x224 picture, so it is cheap on the CPU.
const uint32_t* Afterglow::apply(const uint32_t* game, int w, int h, int persistence) {
    const size_t n = (size_t)w * h;
    if (persistence <= 0) {
        lin_.clear();
        return game;
    }
    static float to_lin[256];
    static uint8_t to_srgb[4096];
    static bool tables = false;
    if (!tables) {
        for (int i = 0; i < 256; i++) to_lin[i] = std::pow(i / 255.f, 2.2f);
        for (int i = 0; i < 4096; i++) to_srgb[i] = (uint8_t)(std::pow(i / 4095.f, 1.f / 2.2f) * 255.f + 0.5f);
        tables = true;
    }
    // fraction of the light left after one frame (60 Hz): 100% -> about 0.85, a trail of roughly half a second
    const float decay = 0.85f * std::pow(persistence / 100.f, 0.5f);
    if (lin_.size() != n * 3) lin_.assign(n * 3, 0.f);
    px_.resize(n);
    float* g = lin_.data();
    for (size_t i = 0; i < n; i++, g += 3) {
        const uint32_t p = game[i];
        uint32_t out = 0xFF000000u;
        for (int c = 0; c < 3; c++) {
            const int shift = 16 - 8 * c;
            const float v = std::max(to_lin[(p >> shift) & 0xFF], g[c] * decay);
            g[c] = v;
            out |= (uint32_t)to_srgb[(int)(v * 4095.f + 0.5f)] << shift;
        }
        px_[i] = out;
    }
    return px_.data();
}
