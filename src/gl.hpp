#pragma once
// OpenGL 1.1 comes from the platform header (via GLFW, which sets up the Windows macros it needs);
// the few newer entry points and constants we use are declared here and loaded at runtime.
#if defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#endif
#include <GLFW/glfw3.h>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_RGBA8
#define GL_RGBA8 0x8058
#endif
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#endif
#ifndef GL_COLOR_ATTACHMENT0
#define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif

#if defined(_WIN32)
#define TV_GLAPI __stdcall
#else
#define TV_GLAPI
#endif

struct GLFuncs {
    void(TV_GLAPI* GenFramebuffers)(GLsizei, GLuint*) = nullptr;
    void(TV_GLAPI* DeleteFramebuffers)(GLsizei, const GLuint*) = nullptr;
    void(TV_GLAPI* BindFramebuffer)(GLenum, GLuint) = nullptr;
    void(TV_GLAPI* FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
    GLenum(TV_GLAPI* CheckFramebufferStatus)(GLenum) = nullptr;
    bool load();
};
extern GLFuncs gl;
