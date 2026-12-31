cmake_minimum_required(VERSION 3.20)
project(lpt2d VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LPT2D_BUILD_PYTHON "Build Python bindings" ON)
option(LPT2D_CPPCHECK_INCONCLUSIVE "Enable inconclusive cppcheck diagnostics" OFF)

# ── Shader embedding ──────────────────────────────────────────────
include(cmake/embed_shaders.cmake)
include(cmake/static_analysis.cmake)

set(SHADER_DIR ${PROJECT_SOURCE_DIR}/src/shaders)
set(SHADER_FILES
    ${SHADER_DIR}/trace.comp
    ${SHADER_DIR}/fill.vert
    ${SHADER_DIR}/fill.frag
    ${SHADER_DIR}/neon.vert
    ${SHADER_DIR}/neon.frag
    ${SHADER_DIR}/postprocess.vert
    ${SHADER_DIR}/postprocess.frag
    ${SHADER_DIR}/aces2.glsl
    ${SHADER_DIR}/glow.frag
    ${SHADER_DIR}/measure.comp
    ${SHADER_DIR}/linespace_slots.glsl
    ${SHADER_DIR}/linespace_deposit.comp
    ${SHADER_DIR}/linespace_gather.comp
    ${SHADER_DIR}/linespace_resolve.frag
)
set(GENERATED_SHADER_HEADER ${PROJECT_BINARY_DIR}/generated/shaders.h)

embed_shaders(
    OUTPUT ${GENERATED_SHADER_HEADER}
    SOURCES ${SHADER_FILES}
)

# ── Dependencies ──────────────────────────────────────────────────
find_package(OpenGL REQUIRED)
find_package(GLEW REQUIRED)
find_library(EGL_LIBRARY EGL REQUIRED)

# ── Core library ──────────────────────────────────────────────────
add_library(lpt2d-core STATIC
    src/core/scene.cpp
    src/core/validation.cpp
    src/core/geometry.cpp
    src/core/outline.cpp
    src/core/tube.cpp
    src/core/contacts.cpp
    src/core/scenes.cpp
    src/core/gpu_scene.cpp
    src/core/ray_index.cpp
    src/core/renderer.cpp
    src/core/spectrum.cpp
    src/core/glass.cpp
    src/core/lamp.cpp
    src/core/color.cpp
    src/core/export.cpp
    src/core/staged_file.cpp
    src/core/serialize_json.cpp
    src/core/headless.cpp
    src/core/session.cpp
    src/core/measure.cpp
    src/core/gl_shader_utils.cpp
    src/core/linespace.cpp
    src/core/glow.cpp
    src/core/neon.cpp
)

target_include_directories(lpt2d-core PUBLIC
    ${PROJECT_SOURCE_DIR}/src/core
    ${PROJECT_BINARY_DIR}/generated
)
target_include_directories(lpt2d-core SYSTEM PUBLIC
    ${PROJECT_SOURCE_DIR}/external/nlohmann/single_include
)
target_include_directories(lpt2d-core SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/external/stb
)
target_link_libraries(lpt2d-core PUBLIC
    OpenGL::GL
    GLEW::GLEW
    ${EGL_LIBRARY}
)
target_compile_definitions(lpt2d-core PUBLIC
    LPT2D_SCENES_DIR="${PROJECT_SOURCE_DIR}/scenes"
)
# stb supplies a portable compressor when libdeflate is unavailable.
option(LPT2D_USE_LIBDEFLATE "Use system libdeflate for PNG export when available" ON)
if(LPT2D_USE_LIBDEFLATE)
    find_path(LIBDEFLATE_INCLUDE_DIR libdeflate.h)
    find_library(LIBDEFLATE_LIBRARY deflate)
    if(LIBDEFLATE_INCLUDE_DIR AND LIBDEFLATE_LIBRARY)
        target_include_directories(lpt2d-core SYSTEM PRIVATE ${LIBDEFLATE_INCLUDE_DIR})
        target_link_libraries(lpt2d-core PRIVATE ${LIBDEFLATE_LIBRARY})
        target_compile_definitions(lpt2d-core PRIVATE LPT2D_HAS_LIBDEFLATE)
    endif()
endif()

lpt2d_enable_build_options(lpt2d-core)
lpt2d_enable_warnings(lpt2d-core)
set_property(TARGET lpt2d-core PROPERTY POSITION_INDEPENDENT_CODE ON)

add_dependencies(lpt2d-core generate_shaders)
lpt2d_register_analysis_sources(lpt2d-core IWYU)

# ── Editor library: the GUI's logic, without a window ─────────────
add_library(lpt2d-editor STATIC
    src/editor/document.cpp
    src/editor/versions.cpp
    src/editor/thumbnails.cpp
    src/editor/objects.cpp
    src/editor/manipulate.cpp
    src/editor/picture.cpp
    src/editor/scene_ops.cpp
    src/editor/sources.cpp
    src/editor/preview.cpp
    src/editor/looks.cpp
)
target_include_directories(lpt2d-editor PUBLIC
    ${PROJECT_SOURCE_DIR}/src/editor
)
target_link_libraries(lpt2d-editor PUBLIC lpt2d-core)
target_compile_definitions(lpt2d-editor PRIVATE
    LPT2D_LOOKS_DIR="${PROJECT_SOURCE_DIR}/looks"
)
lpt2d_enable_build_options(lpt2d-editor)
lpt2d_enable_warnings(lpt2d-editor)
lpt2d_register_analysis_sources(lpt2d-editor IWYU)

# ── Interactive GUI executable ────────────────────────────────────
find_package(glfw3 REQUIRED)

set(IMGUI_DIR ${PROJECT_SOURCE_DIR}/external/imgui)
set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    ${IMGUI_DIR}/misc/cpp/imgui_stdlib.cpp
)

add_library(lpt2d-imgui STATIC
    ${IMGUI_SOURCES}
)

target_include_directories(lpt2d-imgui SYSTEM PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${IMGUI_DIR}/misc/cpp
)
target_link_libraries(lpt2d-imgui PUBLIC
    glfw
)
lpt2d_enable_build_options(lpt2d-imgui)

add_library(lpt2d-app STATIC
    src/app/browser.cpp
    src/app/strip.cpp
    src/app/app.cpp
    src/app/commands.cpp
    src/app/viewport.cpp
    src/app/overlay.cpp
    src/app/panels.cpp
    src/app/properties.cpp
    src/app/widgets.cpp
)

target_include_directories(lpt2d-app PUBLIC
    ${PROJECT_SOURCE_DIR}/src/app
)
target_link_libraries(lpt2d-app PUBLIC
    lpt2d-editor
    lpt2d-imgui
    glfw
)
target_compile_definitions(lpt2d-app PRIVATE
    LPT2D_FONT_PATH="${PROJECT_SOURCE_DIR}/external/imgui/misc/fonts/Roboto-Medium.ttf"
)
lpt2d_enable_build_options(lpt2d-app)
lpt2d_enable_warnings(lpt2d-app)
lpt2d_register_analysis_sources(lpt2d-app IWYU)

add_executable(lpt2d src/app/main.cpp)
target_link_libraries(lpt2d PRIVATE lpt2d-app)
lpt2d_enable_build_options(lpt2d)
lpt2d_enable_warnings(lpt2d)
lpt2d_register_analysis_sources(lpt2d IWYU)

# ── The editor driven from a script (tools/drive) ─────────────────
# The editor on a window of our own, for one without a screen. ImGui is compiled again with the
# hooks that say where its widgets are; the program itself is linked as it is in `lpt2d`.
add_executable(lpt2d-drive EXCLUDE_FROM_ALL
    src/app/main.cpp
    tools/drive/window.cpp
    ${IMGUI_SOURCES}
)
target_compile_definitions(lpt2d-drive PRIVATE IMGUI_ENABLE_TEST_ENGINE)
target_link_libraries(lpt2d-drive PRIVATE lpt2d-app)
lpt2d_enable_build_options(lpt2d-drive)

# ── Headless CLI executable ───────────────────────────────────────
add_executable(lpt2d-cli
    src/cli/main.cpp
)

target_link_libraries(lpt2d-cli PRIVATE
    lpt2d-core
)
lpt2d_enable_build_options(lpt2d-cli)
lpt2d_enable_warnings(lpt2d-cli)
lpt2d_register_analysis_sources(lpt2d-cli IWYU)

# ── Python extension module (nanobind) ───────────────────────────
if(LPT2D_BUILD_PYTHON)
    find_package(Python3 COMPONENTS Interpreter Development.Module)
    if(Python3_FOUND)
        # nanobind uses find_package(Python), not find_package(Python3).
        # Bridge the variables so nanobind finds the same Python.
        set(Python_EXECUTABLE ${Python3_EXECUTABLE})
        set(Python_INCLUDE_DIRS ${Python3_INCLUDE_DIRS})
        set(Python_LIBRARIES ${Python3_LIBRARIES})
        set(Python_FOUND TRUE)

        add_subdirectory(${PROJECT_SOURCE_DIR}/external/nanobind)
        nanobind_add_module(_lpt2d
            src/bindings/lpt2d_bindings.cpp
            src/bindings/model.cpp
            src/bindings/session.cpp
            src/bindings/measures.cpp
        )
        target_link_libraries(_lpt2d PRIVATE lpt2d-core)
        lpt2d_enable_build_options(_lpt2d)
        lpt2d_enable_warnings(_lpt2d)
        lpt2d_register_analysis_sources(_lpt2d)
        install(TARGETS _lpt2d LIBRARY DESTINATION .)
        install(FILES _lpt2d.pyi DESTINATION .) # its types, written by hand
    else()
        message(STATUS "Python3 development components not found; skipping _lpt2d module")
    endif()
endif()

# ── Native tests ─────────────────────────────────────────────────
option(LPT2D_BUILD_TESTS "Build native C++ tests" ON)
if(LPT2D_BUILD_TESTS)
    enable_testing()
    # Apart, so that what needs no graphics runs where there is none.
    function(lpt2d_add_tests name library label)
        add_executable(${name} tests/cpp/test_main.cpp ${ARGN})
        target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/tests/cpp)
        target_link_libraries(${name} PRIVATE ${library})
        lpt2d_enable_build_options(${name})
        lpt2d_enable_warnings(${name})
        add_test(NAME ${name} COMMAND ${name})
        set_tests_properties(${name} PROPERTIES LABELS ${label})
    endfunction()
    lpt2d_add_tests(lpt2d-core-tests lpt2d-editor cpu
        tests/cpp/test_geometry.cpp
        tests/cpp/test_gpu_scene.cpp
        tests/cpp/test_scene.cpp
        tests/cpp/test_color.cpp
        tests/cpp/test_editor.cpp
    )
    lpt2d_add_tests(lpt2d-gl-tests lpt2d-app gpu
        tests/cpp/test_linespace.cpp
        tests/cpp/test_preview.cpp
        tests/cpp/test_app.cpp
    )
endif()

lpt2d_add_static_analysis_targets()
