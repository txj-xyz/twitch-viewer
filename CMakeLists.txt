cmake_minimum_required(VERSION 3.16)
project(twitch-viewer VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET
  glfw3 mpv libcurl libwebp libwebpdemux openssl freetype2 fontconfig)
set(OpenGL_GL_PREFERENCE GLVND)
find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)

add_executable(twitch-viewer
  src/main.cpp
  src/app.cpp
  src/chat_view.cpp
  src/video_view.cpp
  src/irc.cpp
  src/hls_proxy.cpp
  src/twitch.cpp
  src/http.cpp
  src/images.cpp
  src/emoji.cpp
  src/player.cpp
  src/config.cpp
  src/util.cpp
  src/gl.cpp
  src/stb_impl.cpp
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/imgui_demo.cpp
  ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
  ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
  ${IMGUI_DIR}/misc/freetype/imgui_freetype.cpp
)

target_include_directories(twitch-viewer PRIVATE
  ${CMAKE_SOURCE_DIR}/src
  ${IMGUI_DIR}
  ${IMGUI_DIR}/backends
  ${IMGUI_DIR}/misc/freetype
  ${CMAKE_SOURCE_DIR}/third_party
)

target_compile_definitions(twitch-viewer PRIVATE
  IMGUI_ENABLE_FREETYPE
  IMGUI_USE_WCHAR32
  IMGUI_DISABLE_DEMO_WINDOWS
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  IMGUI_DEFINE_MATH_OPERATORS
)

target_link_libraries(twitch-viewer PRIVATE
  PkgConfig::DEPS OpenGL::GL Threads::Threads ${CMAKE_DL_LIBS})

install(TARGETS twitch-viewer RUNTIME DESTINATION bin)

target_compile_definitions(twitch-viewer PRIVATE TV_VERSION="${PROJECT_VERSION}")

include(GNUInstallDirs)
install(TARGETS twitch-viewer RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/twitch-viewer.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES packaging/twitch-viewer.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES packaging/twitch-viewer.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)
