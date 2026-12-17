cmake_minimum_required(VERSION 3.24)
project(moon_factory VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(MOON_FACTORY_BUILD_TESTS "Build host-side unit tests" ON)
option(MOON_FACTORY_WITH_LAUNCHER "Use the recomp-ui Dear ImGui launcher" ON)

find_package(SDL3 CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_package(Python3 COMPONENTS Interpreter REQUIRED)

set(RECOMP_UI_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/recomp-ui" CACHE PATH
    "recomp-ui submodule (launcher + vendored Dear ImGui)")
if(NOT EXISTS "${RECOMP_UI_ROOT}/src/recomp_launcher.h")
    message(FATAL_ERROR
        "recomp-ui is missing. Run: git submodule update --init --recursive")
endif()

# recomp-ui's reusable launcher integration. It brings Dear ImGui,
# imgui_impl_sdl3, imgui_impl_opengl3, the launcher model and the shared
# runtime-UI model. The host deliberately reuses that single ImGui copy.
set(RECOMP_UI_SDL3 TRUE CACHE BOOL "" FORCE)
include("${RECOMP_UI_ROOT}/recomp_ui.cmake")

# ---------------------------------------------------------------------------
# Hook catalog codegen
# ---------------------------------------------------------------------------
set(MOON_HOOKS_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/hooks")
set(MOON_HOOK_CATALOG "${CMAKE_CURRENT_SOURCE_DIR}/records/hooks/catalog.jsonl")
set(MOON_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/config/rf3/manifest.json")
set(MOON_HOOK_HEADER "${MOON_HOOKS_GEN_DIR}/hook_catalog.generated.h")
set(MOON_HOOK_SOURCE "${MOON_HOOKS_GEN_DIR}/hook_catalog.generated.cpp")

add_custom_command(
    OUTPUT "${MOON_HOOK_HEADER}" "${MOON_HOOK_SOURCE}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${MOON_HOOKS_GEN_DIR}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/hooks.py"
            --repo "${CMAKE_CURRENT_SOURCE_DIR}"
            --out-dir "${MOON_HOOKS_GEN_DIR}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/hooks.py"
        "${MOON_HOOK_CATALOG}"
        "${MOON_MANIFEST}"
        "${CMAKE_CURRENT_SOURCE_DIR}/config/rf3/game.toml"
    COMMENT "Generating moon-factory hook catalog"
    VERBATIM)

# ---------------------------------------------------------------------------
# Host application
# ---------------------------------------------------------------------------
add_executable(moon-factory
    src/main.cpp
    src/app.cpp
    src/geometry.cpp
    src/core/mock_core.cpp
    src/core/tcp_core.cpp
    src/heal/heal_recorder.cpp
    src/hooks/hook_registry.cpp
    src/render/gl_renderer.cpp
    src/ui/dashboard.cpp
    src/util/json_lite.cpp
    src/util/process.cpp
    "${RECOMP_UI_ROOT}/src/third_party/gl_core_3_1.c"
    "${MOON_HOOK_SOURCE}"
)

target_include_directories(moon-factory PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_BINARY_DIR}/generated/hooks"
    "${RECOMP_UI_ROOT}/src/third_party"
    "${RECOMP_UI_ROOT}/src"
    "${RECOMP_UI_ROOT}/src/common"
)

target_compile_definitions(moon-factory PRIVATE
    SDL_MAIN_HANDLED
    MOON_FACTORY_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(moon-factory PRIVATE
    SDL3::SDL3
    Threads::Threads
)

if(MOON_FACTORY_WITH_LAUNCHER)
    # recomp_target_launcher_ui() compiles Dear ImGui + the SDL3/OpenGL3
    # backends into the target and stages recomp-ui's NDS assets next to it.
    # CONSOLE nds selects the Nintendo DS profile and asset manifest.
    target_compile_definitions(moon-factory PRIVATE MOON_FACTORY_WITH_LAUNCHER=1)
    recomp_target_launcher_ui(moon-factory CONSOLE nds)
else()
    message(STATUS "moon-factory: launcher disabled; compiling ImGui directly")
    target_sources(moon-factory PRIVATE
        "${RECOMP_UI_ROOT}/src/third_party/imgui/imgui.cpp"
        "${RECOMP_UI_ROOT}/src/third_party/imgui/imgui_draw.cpp"
        "${RECOMP_UI_ROOT}/src/third_party/imgui/imgui_tables.cpp"
        "${RECOMP_UI_ROOT}/src/third_party/imgui/imgui_widgets.cpp"
        "${RECOMP_UI_ROOT}/src/third_party/imgui/backends/imgui_impl_sdl3.cpp"
        "${RECOMP_UI_ROOT}/src/third_party/imgui/backends/imgui_impl_opengl3.cpp"
    )
    target_include_directories(moon-factory PRIVATE
        "${RECOMP_UI_ROOT}/src/third_party/imgui"
        "${RECOMP_UI_ROOT}/src/third_party/imgui/backends"
    )
    find_package(OpenGL REQUIRED)
    target_link_libraries(moon-factory PRIVATE OpenGL::GL ${CMAKE_DL_LIBS})
endif()

# Hook codegen must exist before the target compiles hook_registry.cpp.
add_custom_target(moon-hooks-gen DEPENDS "${MOON_HOOK_SOURCE}" "${MOON_HOOK_HEADER}")
add_dependencies(moon-factory moon-hooks-gen)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(MOON_FACTORY_BUILD_TESTS)
    enable_testing()

    add_executable(moon-geometry-test
        tests/cpp/test_geometry.cpp
        src/geometry.cpp)
    target_include_directories(moon-geometry-test PRIVATE include)
    add_test(NAME moon-geometry COMMAND moon-geometry-test)

    add_executable(moon-jsonlite-test
        tests/cpp/test_jsonlite.cpp
        src/util/json_lite.cpp)
    target_include_directories(moon-jsonlite-test PRIVATE include src)
    add_test(NAME moon-jsonlite COMMAND moon-jsonlite-test)

    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(
        NAME moon-python-tests
        COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s tests/python -v
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
