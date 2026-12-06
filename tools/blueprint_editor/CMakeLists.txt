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
# ---------------------------------------------------------------------------
find_package(glfw3 3.3 REQUIRED)
if(NOT TARGET glfw3::glfw AND TARGET glfw)
  add_library(glfw3::glfw ALIAS glfw)
endif()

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
include(CheckCXXSourceCompiles)
set(_saved_required_libs "${CMAKE_REQUIRED_LIBRARIES}")
set(CMAKE_REQUIRED_LIBRARIES glfw3::glfw)
check_cxx_source_compiles("
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_X11
#include <GLFW/glfw3native.h>
int main() { return glfwGetX11Display() == nullptr; }
" BARRICADE_GlfwExportsX11)
set(CMAKE_REQUIRED_LIBRARIES "${_saved_required_libs}")
if(NOT BARRICADE_GlfwExportsX11)
  target_compile_definitions(imgui PRIVATE IMGUI_IMPL_GLFW_DISABLE_X11)
endif()

# ---------------------------------------------------------------------------
# editor_lib: the testable core of the tool.
# ---------------------------------------------------------------------------
add_library(editor_lib STATIC
  src/editor_buffer.cpp
  src/editor_file.cpp
  src/editor_geometry.cpp
  src/rebuild.cpp
)
target_include_directories(editor_lib PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(editor_lib PUBLIC barricade_core nlohmann_json)
target_compile_features(editor_lib PUBLIC cxx_std_20)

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
)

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