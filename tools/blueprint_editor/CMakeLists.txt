# ---------------------------------------------------------------------------
# Blueprint editor (issue #69). Two strictly separated layers:
#
#   editor_lib        pure logic over barricade_core — edit buffer, file
#                     format, rebuild. No imgui, no GL, no window. This is
#                     what the [editor] tests link against.
#   blueprint_editor  the imgui/GLFW/GL app shell: a thin renderer over
#                     editor_lib (proposal §4.1).
#
# Whole subtree only exists under BARRICADE_BUILD_TOOLS=ON (root
# CMakeLists), so default/CI/sanitizer builds never touch these deps.
# ---------------------------------------------------------------------------

# ---------------------------------------------------------------------------
# Vendored nlohmann/json v3.11.3 (single header). See third_party/nlohmann/
# VERSION + the imgui MANIFEST.sha256 convention. Header-only consumption;
# included as <nlohmann/json.hpp>, so the include root is third_party/.
# ---------------------------------------------------------------------------
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party
)
target_compile_features(nlohmann_json INTERFACE cxx_std_20)

# ---------------------------------------------------------------------------
# GLFW 3 + OpenGL 3: system packages, not vendored (proposal §3). The
# imgui OpenGL3 backend carries its own dlopen-based loader, so no GL
# library is linked either — libGL is resolved at runtime.
#
# Found before the imgui target because imgui's GLFW backend needs
# GLFW's headers; source-built prefixes export plain `glfw` without the
# namespaced alias, so provide the alias ourselves.
#
# OPTIONAL, not REQUIRED: the app shell (imgui + GLFW + nfd) needs these,
# but editor_lib and the [editor] tests do not — they are pure logic over
# barricade_core. Probing (QUIET) and gating the GUI on the result keeps a
# headless box (CI, sanitizer, a Wayland-only dev machine without the dev
# headers) able to build and test editor_lib, while a GLFW-equipped box
# builds the app exactly as before. See BARRICADE_EDITOR_HAS_GUI below.
# ---------------------------------------------------------------------------
find_package(glfw3 3.3 QUIET)
if(NOT TARGET glfw3::glfw AND TARGET glfw)
  add_library(glfw3::glfw ALIAS glfw)
endif()
if(glfw3_FOUND OR TARGET glfw OR TARGET glfw3::glfw)
  set(BARRICADE_EDITOR_HAS_GUI ON)
else()
  set(BARRICADE_EDITOR_HAS_GUI OFF)
  message(STATUS
    "GLFW 3.3 not found — the blueprint_editor app shell (imgui/GLFW/GL + "
    "nfd) will NOT be built. editor_lib and the [editor] tests still build "
    "and run (they are pure logic over barricade_core). Install libglfw3-dev "
    "(Debian/Ubuntu) to build the GUI.")
endif()

if(BARRICADE_EDITOR_HAS_GUI)

# ---------------------------------------------------------------------------
# Vendored dear imgui, docking branch, pinned commit. See
# third_party/imgui/VERSION + MANIFEST.sha256. Docking is a branch, not a
# master-branch flag. Compiled as a static lib; third-party warnings are
# muted so -Wall -Wextra stays meaningful for our code.
# ---------------------------------------------------------------------------
add_library(imgui STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/imgui.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/imgui_draw.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/imgui_tables.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/imgui_widgets.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/backends/imgui_impl_glfw.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/backends/imgui_impl_opengl3.cpp
)
target_include_directories(imgui PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/imgui/backends
)
target_link_libraries(imgui PUBLIC glfw3::glfw)
target_compile_features(imgui PUBLIC cxx_std_20)
target_compile_options(imgui PRIVATE -w)
# The GLFW backend includes <GLFW/glfw3.h> without GLFW_INCLUDE_NONE, which
# on Linux drags in the system GL headers (GL/gl.h, GL/glext.h) — headers we
# never link against and that may be absent on a Wayland-only box. The
# OpenGL3 backend uses its own embedded loader, so nothing here needs the
# system GL headers either. Define it for the whole imgui target.
target_compile_definitions(imgui PRIVATE GLFW_INCLUDE_NONE)

# imgui's GLFW backend has an X11 code path that references the
# glfwGetX11* symbols; those only exist when GLFW itself was built with
# X11. Detect that and opt out through the backend's own supported
# IMGUI_IMPL_GLFW_DISABLE_X11 macro (no source modification) when the
# linked GLFW lacks them — e.g. a Wayland-only source build. The failure
# mode is safe: floating-window polish under X11, never a broken build.
#
# The Wayland check feeds nfd's GLFW glue header the same way (dialog
# window parenting under Wayland); an absent platform degrades to an
# unparented dialog, never a broken build.
include(CheckCXXSourceCompiles)
set(_saved_required_libs "${CMAKE_REQUIRED_LIBRARIES}")
# try_compile cannot forward ALIAS targets, and the namespaced glfw3::glfw
# above may be an alias to the plain `glfw` target (Debian's config exports
# only the plain one). Run the checks against whichever target is real.
set(_glfw_check_target glfw3::glfw)
if(TARGET glfw3::glfw)
  get_target_property(_glfw_aliased_target glfw3::glfw ALIASED_TARGET)
  if(_glfw_aliased_target)
    set(_glfw_check_target "${_glfw_aliased_target}")
  endif()
endif()
set(CMAKE_REQUIRED_LIBRARIES "${_glfw_check_target}")
check_cxx_source_compiles("
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
int main() { return glfwGetX11Display() == nullptr; }
" BARRICADE_GlfwExportsX11)
check_cxx_source_compiles("
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WAYLAND
#include <GLFW/glfw3native.h>
int main() { return glfwGetWaylandWindow(nullptr) == nullptr; }
" BARRICADE_GlfwExportsWayland)
set(CMAKE_REQUIRED_LIBRARIES "${_saved_required_libs}")
if(NOT BARRICADE_GlfwExportsX11)
  target_compile_definitions(imgui PRIVATE IMGUI_IMPL_GLFW_DISABLE_X11)
endif()

# ---------------------------------------------------------------------------
# Vendored nativefiledialog-extended (NFDe): the native open/save dialogs
# behind File > Open / File > Save. See third_party/nfd/VERSION +
# MANIFEST.sha256. nfd's own CMake selects the platform backend (Win32 on
# Windows, Cocoa on macOS); its tests and install targets are kept off.
#
# Linux backend selection: nfd needs gtk+-3.0 for its GTK backend or
# dbus-1 for the xdg-desktop-portal backend. This repo was developed
# against Wayland-only boxes, which may have neither GTK dev headers nor
# a preference for one backend — so probe both and pick whichever exists
# (GTK preferred; the portal backend is the Wayland-native fallback). An
# explicit -DNFD_PORTAL=ON/OFF always wins over the probe.
# ---------------------------------------------------------------------------
if(UNIX AND NOT APPLE AND NOT WIN32)
  find_package(PkgConfig QUIET)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(_barricade_nfd_gtk QUIET gtk+-3.0)
    pkg_check_modules(_barricade_nfd_dbus QUIET dbus-1)
    # Which backend to use:
    # - the recorded NFD_PORTAL (an explicit -D, or an earlier probe) when
    #   its backend is actually available;
    # - otherwise whichever backend is available (GTK preferred), so a
    #   stale cache entry or a missing dev package can't wedge the build —
    #   nfd's own option() caches an OFF default before its GTK check, so
    #   a failed configure leaves exactly that trap behind;
    # - otherwise fail with install hints.
    if((DEFINED NFD_PORTAL AND NFD_PORTAL AND _barricade_nfd_dbus_FOUND) OR
       (DEFINED NFD_PORTAL AND NOT NFD_PORTAL AND _barricade_nfd_gtk_FOUND))
      # Recorded choice is satisfiable; leave it alone.
    elseif(_barricade_nfd_gtk_FOUND)
      message(STATUS "nfd backend: GTK (gtk+-3.0)")
      set(NFD_PORTAL OFF CACHE BOOL
          "nfd Linux backend: ON = xdg-desktop-portal, OFF = GTK" FORCE)
    elseif(_barricade_nfd_dbus_FOUND)
      message(STATUS
        "gtk+-3.0 not available — building nfd with the xdg-desktop-portal "
        "backend (dbus-1)")
      set(NFD_PORTAL ON CACHE BOOL
          "nfd Linux backend: ON = xdg-desktop-portal, OFF = GTK" FORCE)
    else()
      message(FATAL_ERROR
        "nfd needs a file-dialog backend on Linux, and neither gtk+-3.0 "
        "nor dbus-1 was found. Install one of:\n"
        "  - gtk+-3.0 dev headers (libgtk-3-dev on Debian/Ubuntu) for the "
        "GTK backend, or\n"
        "  - dbus-1 dev headers (libdbus-1-dev) for the xdg-desktop-portal "
        "backend.\n"
        "wayland-client + wayland-scanner (libwayland-dev) are also "
        "required for Wayland window parenting either way.")
    endif()
  endif()
endif()
# Cache entries, not normal variables: nfd declares
# cmake_minimum_required(3.10), which unsets CMP0077 in its scope — and
# under an unset CMP0077, option() warns whenever a normal variable of
# the same name is in scope. Pre-seeded cache entries keep nfd's option()
# calls quiet (and authoritative).
set(NFD_BUILD_TESTS OFF CACHE BOOL "Build tests for nfd" FORCE)
set(NFD_INSTALL OFF CACHE BOOL "Generate install target for nfd" FORCE)
add_subdirectory(
  ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/nfd
  ${CMAKE_CURRENT_BINARY_DIR}/nfd)

endif() # BARRICADE_EDITOR_HAS_GUI — imgui + nfd (the app shell's deps)

# ---------------------------------------------------------------------------
# editor_lib: the testable core of the tool. Built unconditionally: pure
# logic over barricade_core + nlohmann, no imgui/GLFW/GL. The [editor]
# tests link this and run even where the GUI cannot build.
# ---------------------------------------------------------------------------
add_library(editor_lib STATIC
  src/editor_buffer.cpp
  src/editor_file.cpp
  src/editor_geometry.cpp
  src/path_tool.cpp
  src/rebuild.cpp
  src/sim_session.cpp
)
target_include_directories(editor_lib PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(editor_lib PUBLIC barricade_core nlohmann_json)
target_compile_features(editor_lib PUBLIC cxx_std_20)

if(BARRICADE_EDITOR_HAS_GUI)

# ---------------------------------------------------------------------------
# blueprint_editor: the app shell (imgui docking + GLFW + OpenGL3).
# ---------------------------------------------------------------------------
add_executable(blueprint_editor
  src/main.cpp
  src/app.cpp
  src/viewport.cpp
)
target_link_libraries(blueprint_editor PRIVATE
  editor_lib
  imgui
  glfw3::glfw
  nfd::nfd
)
# Tell app.cpp which native platforms the linked GLFW exposes, so the
# nfd GLFW glue header only references symbols that exist (see the
# configure-time checks above).
foreach(_glfw_platform X11 Wayland)
  if(BARRICADE_GlfwExports${_glfw_platform})
    target_compile_definitions(blueprint_editor PRIVATE
      BARRICADE_GlfwExports${_glfw_platform})
  endif()
endforeach()

# The GLFW shared library usually lives outside the default loader path
# (e.g. a source-built prefix under ~/.local); bake its directory into the
# binary's runtime search path so --check and the GUI both start without
# LD_LIBRARY_PATH.
if(TARGET glfw3::glfw)
  get_target_property(_glfw_location glfw3::glfw LOCATION)
elseif(TARGET glfw)
  get_target_property(_glfw_location glfw LOCATION)
endif()
if(_glfw_location)
  get_filename_component(_glfw_dir "${_glfw_location}" DIRECTORY)
  set_target_properties(blueprint_editor PROPERTIES BUILD_RPATH "${_glfw_dir}")
endif()

# Convenience: `cmake --build . --target check_fixtures` runs --check over
# every fixture (the CI smoke test, acceptance criterion 6).
add_custom_target(check_fixtures
  COMMAND ${CMAKE_COMMAND}
          -DBINARY=$<TARGET_FILE:blueprint_editor>
          -DFIXTURE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../../tests/fixtures/blueprints
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_fixtures.cmake
  DEPENDS blueprint_editor
  WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)

endif() # BARRICADE_EDITOR_HAS_GUI — the app shell + its fixture smoke test