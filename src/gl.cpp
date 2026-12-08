#include "gl.hpp"

#include <GLFW/glfw3.h>

GLFuncs gl;

bool GLFuncs::load() {
#define LOAD(name) name = reinterpret_cast<decltype(name)>(glfwGetProcAddress("gl" #name))
    LOAD(GenFramebuffers);
    LOAD(DeleteFramebuffers);
    LOAD(BindFramebuffer);
    LOAD(FramebufferTexture2D);
    LOAD(CheckFramebufferStatus);
#undef LOAD
    return GenFramebuffers && DeleteFramebuffers && BindFramebuffer && FramebufferTexture2D && CheckFramebufferStatus;
}
