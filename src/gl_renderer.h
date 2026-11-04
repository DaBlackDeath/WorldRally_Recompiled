// OpenGL 2.1 renderer with the CRT shader (see renderer.h).
#pragma once

#include "renderer.h"

class GlRenderer final : public Renderer {
public:
    ~GlRenderer() override { shutdown(); }

    bool init(SDL_Window* window, bool vsync, std::string& error) override;
    const char* name() const override { return "OpenGL"; }
    const std::string& info() const override { return info_; }
    void set_bezel(const uint32_t* argb, int w, int h) override;
    void output_size(int& w, int& h) override;
    void draw(const FrameDesc& f, const VideoSettings& vs) override;
    bool read_pixels(std::vector<uint32_t>& out, int& w, int& h) override;
    void present() override;
    void set_vsync(bool on) override;

private:
    void shutdown();
    bool compile(std::string& error);

    SDL_Window* window_ = nullptr;
    SDL_GLContext context_ = nullptr;
    std::string info_;
    unsigned prog_ = 0;
    unsigned tex_game_ = 0, tex_overlay_ = 0, tex_bezel_ = 0;
    int game_w_ = 0, game_h_ = 0, overlay_w_ = 0, overlay_h_ = 0;
    Afterglow afterglow_;
    struct Uniforms { int tex, src_size, out_size, scan, mask, curv, glow, vig, bright, sat, filter; } u_{};
};
