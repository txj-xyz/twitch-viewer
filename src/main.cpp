#include <algorithm>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <string>
#include <vector>

#include <GLFW/glfw3.h>
#include <fontconfig/fontconfig.h>

#include "imgui.h"
#include "imgui_freetype.h"
#include "imgui_impl_glfw.h"
#include "imgui_impl_opengl3.h"
#include "imgui_internal.h"

#include "app.hpp"
#include "config.hpp"
#include "gl.hpp"
#include "http.hpp"
#include "util.hpp"

namespace {

struct FontFile {
    std::string path;
    int index = 0;
};

FontFile fc_match(const char* pattern) {
    FontFile out;
    FcPattern* p = FcNameParse(reinterpret_cast<const FcChar8*>(pattern));
    if (!p) return out;
    FcConfigSubstitute(nullptr, p, FcMatchPattern);
    FcDefaultSubstitute(p);
    FcResult r;
    if (FcPattern* m = FcFontMatch(nullptr, p, &r)) {
        FcChar8* file = nullptr;
        int idx = 0;
        if (FcPatternGetString(m, FC_FILE, 0, &file) == FcResultMatch) out.path = reinterpret_cast<char*>(file);
        if (FcPatternGetInteger(m, FC_INDEX, 0, &idx) == FcResultMatch) out.index = idx;
        FcPatternDestroy(m);
    }
    FcPatternDestroy(p);
    // ImGui's FreeType loader handles TTF/OTF/TTC; skip bitmap formats.
    auto ends = [&](const char* ext) {
        size_t n = strlen(ext);
        return out.path.size() > n && strcasecmp(out.path.c_str() + out.path.size() - n, ext) == 0;
    };
    if (!(ends(".ttf") || ends(".otf") || ends(".ttc") || ends(".otc"))) out.path.clear();
    return out;
}

void setup_fonts() {
    ImGuiIO& io = ImGui::GetIO();
    FcInit();
    // Main UI font + fallbacks for symbols and CJK. Glyphs are rasterized on demand.
    std::vector<FontFile> files;
    for (const char* pat : {"sans-serif", "DejaVu Sans", "sans-serif:lang=ja", "sans-serif:lang=ko"}) {
        FontFile f = fc_match(pat);
        if (f.path.empty()) continue;
        bool dup = false;
        for (auto& e : files) dup |= (e.path == f.path && e.index == f.index);
        if (!dup) files.push_back(f);
    }
    bool first = true;
    for (auto& f : files) {
        ImFontConfig cfg;
        cfg.MergeMode = !first;
        cfg.FontNo = (ImU32)f.index;
        if (io.Fonts->AddFontFromFileTTF(f.path.c_str(), 16.0f, &cfg)) first = false;
    }
    if (first) io.Fonts->AddFontDefault();
    ImGui::GetStyle().FontSizeBase = 16.0f;
}

void setup_theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 6;
    st.ChildRounding = 4;
    st.FrameRounding = 4;
    st.PopupRounding = 4;
    st.GrabRounding = 4;
    st.ScrollbarRounding = 6;
    st.ScrollbarSize = 10;
    st.FramePadding = ImVec2(8, 4);
    st.ItemSpacing = ImVec2(6, 5);
    ImVec4* c = st.Colors;
    const ImVec4 accent(0.57f, 0.27f, 1.00f, 1.00f);
    c[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.055f, 0.063f, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.09f, 0.09f, 0.10f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.17f, 0.17f, 0.20f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.12f, 0.12f, 0.14f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.17f, 0.17f, 0.20f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.20f, 0.18f, 0.26f, 1);
    c[ImGuiCol_TitleBg] = ImVec4(0.09f, 0.09f, 0.10f, 1);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.14f, 0.11f, 0.22f, 1);
    c[ImGuiCol_Button] = ImVec4(0.17f, 0.17f, 0.20f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.36f, 0.20f, 0.66f, 1);
    c[ImGuiCol_ButtonActive] = accent;
    c[ImGuiCol_Header] = ImVec4(0.30f, 0.17f, 0.55f, 0.65f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.20f, 0.20f, 0.24f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.36f, 0.20f, 0.66f, 1);
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.68f, 0.45f, 1.0f, 1);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_Separator] = ImVec4(0.17f, 0.17f, 0.20f, 1);
    c[ImGuiCol_SeparatorHovered] = accent;
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableBorderLight] = ImVec4(0.17f, 0.17f, 0.20f, 1);
    c[ImGuiCol_TableBorderStrong] = ImVec4(0.17f, 0.17f, 0.20f, 1);
    c[ImGuiCol_TextLink] = ImVec4(0.68f, 0.52f, 1.0f, 1);
    c[ImGuiCol_NavCursor] = accent;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && (std::string(argv[1]) == "--version" || std::string(argv[1]) == "-v")) {
        printf("twitch-viewer %s\n", TV_VERSION);
        return 0;
    }
    if (argc > 1 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) {
        printf("usage: twitch-viewer [channel...]\n\nOpens the given channels (or your last session).\n");
        return 0;
    }
    http_global_init();
    Config cfg;
    cfg.load();

    glfwSetErrorCallback([](int code, const char* desc) { fprintf(stderr, "glfw %d: %s\n", code, desc); });
    if (!glfwInit()) return 1;
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "twitch-viewer");
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "twitch-viewer");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "twitch-viewer");
    GLFWwindow* win = glfwCreateWindow(cfg.window_w, cfg.window_h, "Twitch Viewer", nullptr, nullptr);
    if (!win) {
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(win);
    glfwSwapInterval(1);
    if (!gl.load()) {
        fprintf(stderr, "OpenGL framebuffer functions unavailable\n");
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    static std::string ini = config_dir() + "/imgui.ini";
    io.IniFilename = ini.c_str();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    setup_theme();
    setup_fonts();
    ImGui_ImplGlfw_InitForOpenGL(win, true);
    ImGui_ImplOpenGL3_Init("#version 330");

    {
        App app(win, cfg);
        bool debug_media = getenv("TV_DEBUG_MEDIA") || getenv("TV_DEBUG_HLS");
        for (int i = 1; i < argc; i++) i == 1 ? app.open_channel(argv[i]) : app.open_channel_new(argv[i]);
        if (argc == 1 && !debug_media) app.restore_session();
        if (const char* m = getenv("TV_DEBUG_MEDIA"))  // comma-separated: one view per file
            for (auto& f : split(m, ',')) app.debug_play(f);
        if (const char* t = getenv("TV_DEBUG_TYPE")) app.debug_type(t);
        if (const char* m = getenv("TV_DEBUG_HLS")) app.debug_play_hls(m);
        if (const char* fi = getenv("TV_DEBUG_FOCUS")) app.debug_focus(atoi(fi));
        if (getenv("TV_DEBUG_CHAT")) app.debug_chat();
        if (const char* f = getenv("TV_DEBUG_IRC")) app.debug_irc(f);
        if (getenv("TV_DEBUG_WINDOWS")) app.debug_windows();
        if (const char* t = getenv("TV_DEBUG_SETTINGS")) app.debug_settings(atoi(t));
        // TV_DEBUG_DUMP=shot%d.ppm TV_DEBUG_DUMP_AFTER=6,12: save the window at those times, then quit.
        const char* dump_path = getenv("TV_DEBUG_DUMP");
        std::vector<double> dump_times;
        for (auto& t : split(getenv("TV_DEBUG_DUMP_AFTER") ? getenv("TV_DEBUG_DUMP_AFTER") : "6", ','))
            dump_times.push_back(atof(t.c_str()));
        size_t dump_idx = 0;
        // TV_DEBUG_MOUSE=x,y holds the mouse there; TV_DEBUG_CLICK_AT=t clicks once at t seconds.
        std::vector<std::string> dbg_mouse = split(getenv("TV_DEBUG_MOUSE") ? getenv("TV_DEBUG_MOUSE") : "", ',');
        double dbg_click_at = getenv("TV_DEBUG_CLICK_AT") ? atof(getenv("TV_DEBUG_CLICK_AT")) : -1;
        int dbg_click_phase = 0;
        // TV_DEBUG_DRAG=t,x1,y1,x2,y2: press at (x1,y1) at t seconds, move to (x2,y2) over 0.5s, release.
        std::vector<std::string> dbg_drag = split(getenv("TV_DEBUG_DRAG") ? getenv("TV_DEBUG_DRAG") : "", ',');
        int dbg_drag_phase = 0;
        // TV_DEBUG_KEYS=6:Enter,8:Tab presses keys at those times (Enter, Tab, Up, Down, Escape).
        struct DbgKey { double t; ImGuiKey key; int phase; };
        std::vector<DbgKey> dbg_keys;
        for (auto& k : split(getenv("TV_DEBUG_KEYS") ? getenv("TV_DEBUG_KEYS") : "", ',')) {
            size_t c = k.find(':');
            if (c == std::string::npos) continue;
            std::string n = k.substr(c + 1);
            ImGuiKey key = n == "Enter" ? ImGuiKey_Enter : n == "Tab" ? ImGuiKey_Tab : n == "Up" ? ImGuiKey_UpArrow
                         : n == "Down" ? ImGuiKey_DownArrow : n == "Escape" ? ImGuiKey_Escape : ImGuiKey_None;
            if (key != ImGuiKey_None) dbg_keys.push_back({atof(k.c_str()), key, 0});
        }
        int extra_frames = 2;
        while (!glfwWindowShouldClose(win)) {
            if (extra_frames > 0) {
                glfwPollEvents();
                extra_frames--;
            } else {
                glfwWaitEventsTimeout(app.wait_timeout());
            }
            // ImGui needs a frame or two after input to settle (hover states, popups).
            if (GImGui->InputEventsQueue.Size > 0) extra_frames = 2;

            int fbw, fbh;
            glfwGetFramebufferSize(win, &fbw, &fbh);
            app.update();
            if (fbw <= 0 || fbh <= 0) continue;  // minimized

            ImGui_ImplOpenGL3_NewFrame();
            ImGui_ImplGlfw_NewFrame();
            if (dbg_mouse.size() == 2) {
                io.AddMousePosEvent((float)atof(dbg_mouse[0].c_str()), (float)atof(dbg_mouse[1].c_str()));
                if (dbg_click_at >= 0 && now_seconds() > dbg_click_at && dbg_click_phase < 2)
                    io.AddMouseButtonEvent(0, dbg_click_phase++ == 0);
            }
            if (dbg_drag.size() == 5 && dbg_drag_phase < 3) {
                double t0 = atof(dbg_drag[0].c_str()), now = now_seconds();
                float x1 = atof(dbg_drag[1].c_str()), y1 = atof(dbg_drag[2].c_str());
                float x2 = atof(dbg_drag[3].c_str()), y2 = atof(dbg_drag[4].c_str());
                if (now > t0) {
                    float k = std::min(1.0, (now - t0 - 0.1) / 0.5);
                    if (dbg_drag_phase == 0) {
                        io.AddMousePosEvent(x1, y1);
                        io.AddMouseButtonEvent(0, true);
                        dbg_drag_phase = 1;
                    } else if (k < 1) {
                        io.AddMousePosEvent(x1 + (x2 - x1) * std::max(0.f, k), y1 + (y2 - y1) * std::max(0.f, k));
                    } else if (dbg_drag_phase == 1) {
                        io.AddMousePosEvent(x2, y2);
                        dbg_drag_phase = 2;
                    } else {
                        io.AddMouseButtonEvent(0, false);
                        dbg_drag_phase = 3;
                    }
                    glfwPostEmptyEvent();
                }
            }
            for (auto& k : dbg_keys)
                if (k.phase < 2 && now_seconds() > k.t) {
                    io.AddKeyEvent(k.key, k.phase++ == 0);
                    fprintf(stderr, "DBG key %s %s\n", ImGui::GetKeyName(k.key), k.phase == 1 ? "down" : "up");
                    break;  // one event per frame
                }
            ImGui::NewFrame();
            app.draw();
            ImGui::Render();

            app.render_video();
            glViewport(0, 0, fbw, fbh);
            glClearColor(0.055f, 0.055f, 0.063f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            if (dump_path && dump_idx < dump_times.size() && now_seconds() > dump_times[dump_idx]) {
                std::vector<unsigned char> px((size_t)fbw * fbh * 3);
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, fbw, fbh, GL_RGB, GL_UNSIGNED_BYTE, px.data());
                char name[512];
                snprintf(name, sizeof name, dump_path, (int)dump_idx);
                if (FILE* f = fopen(name, "wb")) {
                    fprintf(f, "P6\n%d %d\n255\n", fbw, fbh);
                    for (int y = fbh - 1; y >= 0; y--) fwrite(&px[(size_t)y * fbw * 3], 1, (size_t)fbw * 3, f);
                    fclose(f);
                }
                if (++dump_idx == dump_times.size()) glfwSetWindowShouldClose(win, 1);
            }
            glfwSwapBuffers(win);
            app.after_swap();
        }
        if (!glfwGetWindowMonitor(win)) glfwGetWindowSize(win, &cfg.window_w, &cfg.window_h);
        app.shutdown();
    }

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(win);
    glfwTerminate();
    return 0;
}
