#pragma once
#include <atomic>
#include <functional>
#include <string>

#include "imgui.h"

struct GLFWwindow;
struct mpv_handle;
struct mpv_render_context;

// libmpv rendering into an OpenGL texture that ImGui can draw.
class Player {
public:
    bool init(GLFWwindow* win, const std::string& hwdec, std::string& err);
    void shutdown();

    void load(const std::string& url);
    void stop();
    void set_volume(int v);
    void set_muted(bool m);
    void set_paused(bool p);
    // Cache size and user mpv options ("key=value" per line). Returns a description of any rejected lines.
    std::string apply_options(int buffer_mb, const std::string& extra);

    // Call while building the UI; (re)creates the render target if the size changed.
    void ensure_target(int w, int h);
    ImTextureID texture() const { return (ImTextureID)tex_; }

    // Call once per frame on the GL thread, outside ImGui rendering.
    void process_events();
    void render();
    void report_swap();

    bool active() const { return active_; }        // a file is loaded / loading
    bool has_frame() const { return has_frame_; }  // at least one frame rendered for the current file
    bool buffering() const { return buffering_; }
    bool paused() const { return paused_; }

    // Called when playback ends on its own (error or EOF). Argument: error text, empty for EOF.
    std::function<void(const std::string&)> on_ended;

private:
    mpv_handle* mpv_ = nullptr;
    mpv_render_context* rctx_ = nullptr;
    unsigned fbo_ = 0, tex_ = 0;
    int tw_ = 0, th_ = 0;
    std::atomic<bool> update_{false};
    bool dirty_ = false;
    bool active_ = false, has_frame_ = false, buffering_ = false, paused_ = false;
};
