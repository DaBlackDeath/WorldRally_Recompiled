// Common interface of the GPU renderers (Vulkan and OpenGL). Both draw the 256x224 game picture with the CRT
// shader into a rectangle of the window (aspect ratio and integer scaling are decided by the caller), the
// optional bezel picture and the menu overlay on top. If no GPU renderer works, the program falls back to the
// plain SDL renderer (no CRT effects).
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "video_settings.h"

// What one frame consists of.
struct FrameDesc {
    const uint32_t* game = nullptr;      // 0xAARRGGBB, top row first
    int game_w = 0, game_h = 0;
    SDL_Rect dst{0, 0, 0, 0};            // where the game picture goes (window pixels, top-left origin)
    const uint32_t* overlay = nullptr;   // menu overlay (straight alpha), stretched over `dst`; may be null
    int overlay_w = 0, overlay_h = 0;
    const SDL_Rect* bezel_dst = nullptr; // where the bezel picture goes; null = no bezel
    bool bezel_on_top = true;            // false: the bezel is a background picture behind the game
    bool capture = false;                // read_pixels() will be called for this frame
};

class Renderer {
public:
    virtual ~Renderer() = default;

    // The window must have been created with the flag returned by window_flag().
    virtual bool init(SDL_Window* window, bool vsync, std::string& error) = 0;
    virtual const char* name() const = 0;           // "Vulkan" / "OpenGL"
    virtual const std::string& info() const = 0;    // device and driver

    // The bezel picture (straight-alpha 0xAARRGGBB); call once after init().
    virtual void set_bezel(const uint32_t* argb, int w, int h) = 0;
    // Size of the drawable area in pixels.
    virtual void output_size(int& w, int& h) = 0;
    // Builds a complete frame (not shown yet).
    virtual void draw(const FrameDesc& f, const VideoSettings& vs) = 0;
    // Reads the frame drawn last (draw() with capture = true, before present()) as 0xAARRGGBB, top row first.
    virtual bool read_pixels(std::vector<uint32_t>& out, int& w, int& h) = 0;
    virtual void present() = 0;
    virtual void set_vsync(bool on) = 0;
};

// Window flag a backend needs (SDL_WINDOW_VULKAN / SDL_WINDOW_OPENGL); 0 for the plain SDL renderer.
SDL_WindowFlags renderer_window_flag(int backend);
// Creates the renderer object of a backend (VideoSettings::kBackendVulkan / kBackendOpenGL); null if not built in.
std::unique_ptr<Renderer> make_renderer(int backend);
// true when the Vulkan renderer is part of this build
bool vulkan_built_in();

// Phosphor afterglow, shared by the renderers: mixes the fading previous picture into `game` (on the CPU, in
// linear light) and returns the result (or `game` itself when the effect is off).
class Afterglow {
public:
    const uint32_t* apply(const uint32_t* game, int w, int h, int persistence);

private:
    std::vector<float> lin_;      // afterglow per channel, linear light
    std::vector<uint32_t> px_;    // picture with afterglow
};
