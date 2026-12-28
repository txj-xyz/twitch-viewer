cmake_minimum_required(VERSION 3.16)
project(twitch-viewer VERSION 0.3.0 LANGUAGES C CXX)
if(WIN32)
  enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(PkgConfig REQUIRED)
set(TV_PKG_DEPS glfw3 mpv libwebp libwebpdemux freetype2)
if(NOT WIN32 AND NOT APPLE)
  list(APPEND TV_PKG_DEPS fontconfig)  # font lookup; Windows and macOS use fixed system font paths
endif()
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET ${TV_PKG_DEPS})
# MSYS2's pkg-config reports some folders MSYS-style (/ucrt64/include), which the native CMake can't use;
# those are the compiler's default folders anyway, so keep only the ones that exist.
get_target_property(_tv_inc PkgConfig::DEPS INTERFACE_INCLUDE_DIRECTORIES)
if(_tv_inc)
  set(_tv_keep)
  foreach(_d IN LISTS _tv_inc)
    if(EXISTS "${_d}")
      list(APPEND _tv_keep "${_d}")
    endif()
  endforeach()
  set_target_properties(PkgConfig::DEPS PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${_tv_keep}")
endif()
find_package(CURL REQUIRED)     # on macOS: the system libcurl, which uses the system's certificates
find_package(OpenSSL REQUIRED)  # chat (IRC over TLS)
set(OpenGL_GL_PREFERENCE GLVND)
find_package(OpenGL REQUIRED)
find_package(Threads REQUIRED)

set(IMGUI_DIR ${CMAKE_SOURCE_DIR}/third_party/imgui)

# The Twitch app that "Sign in with Twitch" uses (Client IDs are public, so it's fine to ship one).
# Register it at https://dev.twitch.tv/console/apps with Client Type "Public" and the OAuth Redirect URL
# http://localhost:17563 (see oauth::kPort). Users can override it with "oauth_client_id" in config.json.
# Build with -DTV_TWITCH_CLIENT_ID=... to use another one.
if(NOT TV_TWITCH_CLIENT_ID)
  set(TV_TWITCH_CLIENT_ID "5qvu2i33jv5bla9n3wcy5swe8gjwtx")
endif()

add_executable(twitch-viewer WIN32 MACOSX_BUNDLE
  src/main.cpp
  src/net.cpp
  src/app.cpp
  src/chat_view.cpp
  src/video_view.cpp
  src/interact_view.cpp
  src/irc.cpp
  src/tls.cpp
  src/events.cpp
  src/hls_proxy.cpp
  src/oauth.cpp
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
  TV_TWITCH_CLIENT_ID="${TV_TWITCH_CLIENT_ID}"
)

target_link_libraries(twitch-viewer PRIVATE
  PkgConfig::DEPS CURL::libcurl OpenSSL::SSL OpenSSL::Crypto OpenGL::GL Threads::Threads ${CMAKE_DL_LIBS})

if(WIN32)
  # WIN32 above: a GUI program, no console window. Icon and version info come from the resource file.
  configure_file(packaging/windows/twitch-viewer.rc.in ${CMAKE_BINARY_DIR}/twitch-viewer.rc @ONLY)
  target_sources(twitch-viewer PRIVATE ${CMAKE_BINARY_DIR}/twitch-viewer.rc)
  target_compile_definitions(twitch-viewer PRIVATE _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
  target_link_libraries(twitch-viewer PRIVATE ws2_32 crypt32 shell32)
endif()

if(APPLE)
  # Room in the program's header for the longer library paths the bundling step writes.
  target_link_options(twitch-viewer PRIVATE -Wl,-headerpad_max_install_names)
  set(TV_ICNS ${CMAKE_SOURCE_DIR}/packaging/macos/twitch-viewer.icns)
  target_sources(twitch-viewer PRIVATE ${TV_ICNS})
  set_source_files_properties(${TV_ICNS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
  set_target_properties(twitch-viewer PROPERTIES
    OUTPUT_NAME "Twitch Viewer"
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/packaging/macos/Info.plist.in
    MACOSX_BUNDLE_BUNDLE_NAME "Twitch Viewer"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.txj-xyz.twitch-viewer"
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
    MACOSX_BUNDLE_ICON_FILE twitch-viewer.icns)
endif()

target_compile_definitions(twitch-viewer PRIVATE TV_VERSION="${PROJECT_VERSION}")

include(GNUInstallDirs)
install(TARGETS twitch-viewer RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} BUNDLE DESTINATION .)
if(NOT WIN32 AND NOT APPLE)
  install(FILES packaging/twitch-viewer.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES packaging/twitch-viewer.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
  install(FILES packaging/twitch-viewer.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)
endif()
