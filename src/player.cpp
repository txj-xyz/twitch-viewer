#include "player.hpp"

#include <algorithm>

#include "util.hpp"

#include <cstdio>

#include "gl.hpp"

#if !defined(_WIN32) && !defined(__APPLE__)
#define TV_LINUX_DISPLAY 1
#define GLFW_EXPOSE_NATIVE_X11
#define GLFW_EXPOSE_NATIVE_WAYLAND
#include <GLFW/glfw3native.h>
#endif

#include <mpv/client.h>
#include <mpv/render_gl.h>

namespace {
void* get_proc(void*, const char* name) { return reinterpret_cast<void*>(glfwGetProcAddress(name)); }

enum : uint64_t { OBS_PAUSED_FOR_CACHE = 1, OBS_PAUSE = 2 };
}  // namespace

bool Player::init(GLFWwindow*, const std::string& hwdec, std::string& err) {
    mpv_ = mpv_create();
    if (!mpv_) {
        err = "mpv_create failed";
        return false;
    }
    mpv_set_option_string(mpv_, "vo", "libmpv");
    mpv_set_option_string(mpv_, "hwdec", hwdec.c_str());
    mpv_set_option_string(mpv_, "terminal", "yes");
    mpv_set_option_string(mpv_, "msg-level", "all=warn");
    mpv_set_option_string(mpv_, "idle", "yes");
    mpv_set_option_string(mpv_, "keep-open", "no");
    mpv_set_option_string(mpv_, "input-default-bindings", "no");
    mpv_set_option_string(mpv_, "ytdl", "no");
    mpv_set_option_string(mpv_, "audio-client-name", "twitch-viewer");
    // Keep the demuxer cache modest; this is live content.
    mpv_set_option_string(mpv_, "demuxer-max-bytes", "48MiB");
    mpv_set_option_string(mpv_, "demuxer-max-back-bytes", "8MiB");
    mpv_set_option_string(mpv_, "user-agent",
                          "Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0");

    if (mpv_initialize(mpv_) < 0) {
        err = "mpv_initialize failed";
        return false;
    }

    mpv_opengl_init_params gl_init{get_proc, nullptr};
    mpv_render_param params[4] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char*>(MPV_RENDER_API_TYPE_OPENGL)},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &gl_init},
        {MPV_RENDER_PARAM_INVALID, nullptr},  // optionally replaced by the native display below
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
#if TV_LINUX_DISPLAY
    // Give mpv the native display so hardware decoding can use zero-copy interop.
    // (Windows and macOS need nothing extra: mpv finds D3D11/VideoToolbox interop on its own.)
    int platform = glfwGetPlatform();
    if (platform == GLFW_PLATFORM_WAYLAND) {
        params[2] = {MPV_RENDER_PARAM_WL_DISPLAY, glfwGetWaylandDisplay()};
    } else if (platform == GLFW_PLATFORM_X11) {
        params[2] = {MPV_RENDER_PARAM_X11_DISPLAY, glfwGetX11Display()};
    }
#endif

    if (mpv_render_context_create(&rctx_, mpv_, params) < 0) {
        err = "failed to create mpv render context";
        return false;
    }
    mpv_render_context_set_update_callback(
        rctx_,
        [](void* self) {
            static_cast<Player*>(self)->update_ = true;
            glfwPostEmptyEvent();
        },
        this);
    mpv_set_wakeup_callback(mpv_, [](void*) { glfwPostEmptyEvent(); }, nullptr);

    mpv_observe_property(mpv_, OBS_PAUSED_FOR_CACHE, "paused-for-cache", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, OBS_PAUSE, "pause", MPV_FORMAT_FLAG);
    return true;
}

void Player::shutdown() {
    if (rctx_) mpv_render_context_free(rctx_);
    rctx_ = nullptr;
    if (mpv_) mpv_terminate_destroy(mpv_);
    mpv_ = nullptr;
    if (fbo_) gl.DeleteFramebuffers(1, &fbo_);
    if (tex_) glDeleteTextures(1, &tex_);
    fbo_ = tex_ = 0;
}

void Player::load(const std::string& url) {
    if (!mpv_) return;
    const char* cmd[] = {"loadfile", url.c_str(), nullptr};
    mpv_command_async(mpv_, 0, cmd);
    set_paused(false);
    active_ = true;
    has_frame_ = false;
    buffering_ = true;
}

void Player::stop() {
    if (!mpv_) return;
    const char* cmd[] = {"stop", nullptr};
    mpv_command_async(mpv_, 0, cmd);
    active_ = false;
    has_frame_ = false;
    buffering_ = false;
}

void Player::set_volume(int v) {
    if (!mpv_) return;
    double d = v;
    mpv_set_property_async(mpv_, 0, "volume", MPV_FORMAT_DOUBLE, &d);
}

void Player::set_muted(bool m) {
    if (!mpv_) return;
    int f = m;
    mpv_set_property_async(mpv_, 0, "mute", MPV_FORMAT_FLAG, &f);
}

void Player::set_paused(bool p) {
    if (!mpv_) return;
    int f = p;
    paused_ = p;
    mpv_set_property_async(mpv_, 0, "pause", MPV_FORMAT_FLAG, &f);
}

void Player::ensure_target(int w, int h) {
    if (w <= 0 || h <= 0 || (w == tw_ && h == th_ && tex_)) return;
    if (!fbo_) gl.GenFramebuffers(1, &fbo_);
    if (!tex_) glGenTextures(1, &tex_);
    glBindTexture(GL_TEXTURE_2D, tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    gl.BindFramebuffer(GL_FRAMEBUFFER, fbo_);
    gl.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex_, 0);
    if (gl.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        fprintf(stderr, "player: framebuffer incomplete\n");
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    tw_ = w;
    th_ = h;
    dirty_ = true;
}

void Player::process_events() {
    if (!mpv_) return;
    while (true) {
        mpv_event* ev = mpv_wait_event(mpv_, 0);
        if (ev->event_id == MPV_EVENT_NONE) break;
        switch (ev->event_id) {
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto* p = static_cast<mpv_event_property*>(ev->data);
            if (p->format == MPV_FORMAT_FLAG) {
                bool v = *static_cast<int*>(p->data);
                if (ev->reply_userdata == OBS_PAUSED_FOR_CACHE) buffering_ = v;
                if (ev->reply_userdata == OBS_PAUSE) paused_ = v;
            }
            break;
        }
        case MPV_EVENT_PLAYBACK_RESTART:
            buffering_ = false;
            break;
        case MPV_EVENT_END_FILE: {
            auto* e = static_cast<mpv_event_end_file*>(ev->data);
            if (e->reason == MPV_END_FILE_REASON_EOF || e->reason == MPV_END_FILE_REASON_ERROR) {
                active_ = false;
                has_frame_ = false;
                buffering_ = false;
                std::string msg = e->reason == MPV_END_FILE_REASON_ERROR ? mpv_error_string(e->error) : "";
                if (on_ended) on_ended(msg);
            }
            break;
        }
        default:
            break;
        }
    }
}

void Player::render() {
    if (!rctx_ || !fbo_) return;
    if (update_.exchange(false)) {
        if (mpv_render_context_update(rctx_) & MPV_RENDER_UPDATE_FRAME) dirty_ = true;
    }
    if (!dirty_) return;
    dirty_ = false;

    if (!active_) {
        gl.BindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    mpv_opengl_fbo fbo{(int)fbo_, tw_, th_, 0};
    int flip = 0, block = 0;
    mpv_render_param params[] = {
        {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
        {MPV_RENDER_PARAM_FLIP_Y, &flip},
        {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    mpv_render_context_render(rctx_, params);
    gl.BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!buffering_) has_frame_ = true;
}

void Player::report_swap() {
    if (rctx_) mpv_render_context_report_swap(rctx_);
}

std::string Player::apply_options(int buffer_mb, const std::string& extra) {
    if (!mpv_) return {};
    std::string errors;
    mpv_set_option_string(mpv_, "demuxer-max-bytes", (std::to_string(std::max(8, buffer_mb)) + "MiB").c_str());
    for (auto& raw : split(extra, '\n')) {
        std::string line = trim(raw);
        if (line.empty() || line[0] == '#') continue;
        if (line.rfind("--", 0) == 0) line = line.substr(2);
        size_t eq = line.find('=');
        std::string key = trim(line.substr(0, eq)), val = eq == std::string::npos ? "yes" : trim(line.substr(eq + 1));
        int rc = mpv_set_option_string(mpv_, key.c_str(), val.c_str());
        if (rc < 0) errors += key + ": " + mpv_error_string(rc) + "\n";
    }
    return errors;
}
