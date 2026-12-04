# NopeView - Windows build root.
#
# Artefacts:
#   nopeview_kernel (SHARED) - C ABI kernel, no UI dependency
#   nopeview_ui     (SHARED) - Win32 + Direct2D shell, consumes the kernel
#   nopeview        (exe)    - host, command line, lifecycle
#   nopeview_tests  (exe)    - GoogleTest suite
#
# Dependency direction is one-way: exe -> ui -> kernel. The host also talks to the
# kernel directly for version and lifecycle queries, which never points back at the UI.
#
# Only Win32 is supported; macOS, Linux, Android and iOS stay empty placeholders.

cmake_minimum_required(VERSION 4.4.4)

project(nopeview VERSION 0.0.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "NopeView targets Win32 only. This tree contains no portable code path.")
endif()

if(NOT MSVC)
    message(FATAL_ERROR "NopeView requires the MSVC toolchain.")
endif()

if(MSVC_VERSION LESS 1950)
    message(FATAL_ERROR "NopeView requires MSVC 14.50 or newer (found ${MSVC_VERSION}).")
endif()

set(NOPEVIEW_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(NOPEVIEW_INCLUDE_DIR "${NOPEVIEW_ROOT}/include")
set(NOPEVIEW_BIN_DIR "${CMAKE_BINARY_DIR}/bin")
set(NOPEVIEW_LIB_DIR "${CMAKE_BINARY_DIR}/lib")

list(APPEND CMAKE_MODULE_PATH "${NOPEVIEW_ROOT}/cmake")
include(nopeview_compiler)
include(nopeview_output)
include(nopeview_testing)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NOPEVIEW_WARNINGS_AS_ERRORS "Treat warnings in NopeView-owned code as errors (/WX)." ON)
option(NOPEVIEW_BUILD_TESTS "Build the unit test suite." ON)

enable_testing()

# Shared definitions for our own targets: Unicode entry points and lean headers.
set(NOPEVIEW_COMMON_DEFINITIONS
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

# -----------------------------------------------------------------------------
# Kernel: the C ABI layer. It never links against user32 or the UI shell.
# -----------------------------------------------------------------------------
add_library(nopeview_kernel SHARED
    "${NOPEVIEW_ROOT}/src/kernel/catalog.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/decode.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/document.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/error.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/event.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/log.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/runtime.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/task.cpp"
    "${NOPEVIEW_ROOT}/src/kernel/view.cpp"
)
add_library(nopeview::kernel ALIAS nopeview_kernel)

target_include_directories(nopeview_kernel
    PUBLIC "${NOPEVIEW_INCLUDE_DIR}"
    PRIVATE "${NOPEVIEW_ROOT}/src/kernel"
)
target_compile_definitions(nopeview_kernel PRIVATE ${NOPEVIEW_COMMON_DEFINITIONS} NOPEVIEW_BUILD_SHARED)

# windowscodecs: WIC decoding. ole32: COM initialisation. user32: the single
# PostMessageW the event queue uses to wake the shell.
target_link_libraries(nopeview_kernel PRIVATE windowscodecs ole32 user32 shell32)

nopeview_apply_own_warnings(nopeview_kernel)
nopeview_set_output_dirs(nopeview_kernel)

# -----------------------------------------------------------------------------
# UI shell: Win32 window, message loop, later Direct2D composition and input.
# -----------------------------------------------------------------------------
add_library(nopeview_ui SHARED
    "${NOPEVIEW_ROOT}/src/ui/ui_renderer.cpp"
    "${NOPEVIEW_ROOT}/src/ui/ui_renderer.h"
    "${NOPEVIEW_ROOT}/src/ui/ui_shell.cpp"
    "${NOPEVIEW_ROOT}/src/ui/ui_shell.h"
)
add_library(nopeview::ui ALIAS nopeview_ui)

target_include_directories(nopeview_ui
    PUBLIC "${NOPEVIEW_INCLUDE_DIR}"
    PRIVATE "${NOPEVIEW_ROOT}/src/ui"
)
target_compile_definitions(nopeview_ui PRIVATE ${NOPEVIEW_COMMON_DEFINITIONS} NOPEVIEW_UI_BUILD_SHARED)
target_link_libraries(nopeview_ui PRIVATE nopeview_kernel d2d1 dwrite shell32 comdlg32 user32 gdi32)

nopeview_apply_own_warnings(nopeview_ui)
nopeview_set_output_dirs(nopeview_ui)

# -----------------------------------------------------------------------------
# Host executable: startup, command line, single instance, lifecycle.
# -----------------------------------------------------------------------------
add_executable(nopeview WIN32 "${NOPEVIEW_ROOT}/src/app/app_main.cpp")

target_include_directories(nopeview PRIVATE "${NOPEVIEW_INCLUDE_DIR}" "${NOPEVIEW_ROOT}/src/ui")
target_compile_definitions(nopeview PRIVATE ${NOPEVIEW_COMMON_DEFINITIONS})
target_link_libraries(nopeview PRIVATE nopeview_ui nopeview_kernel shell32 user32)

nopeview_apply_own_warnings(nopeview)
nopeview_set_output_dirs(nopeview)

# -----------------------------------------------------------------------------
# Tests.
# -----------------------------------------------------------------------------
if(NOPEVIEW_BUILD_TESTS)
    nopeview_acquire_gtest()

    add_executable(nopeview_tests
        "${NOPEVIEW_ROOT}/tests/abi_smoke_test.cpp"
        "${NOPEVIEW_ROOT}/tests/async_test.cpp"
        "${NOPEVIEW_ROOT}/tests/decode_test.cpp"
        "${NOPEVIEW_ROOT}/tests/document_test.cpp"
        "${NOPEVIEW_ROOT}/tests/log_test.cpp"
        "${NOPEVIEW_ROOT}/tests/view_test.cpp"
        # White box tests compile the internal modules directly: they are not exported from the DLL.
        "${NOPEVIEW_ROOT}/src/kernel/decode.cpp"
        "${NOPEVIEW_ROOT}/src/kernel/document.cpp"
        "${NOPEVIEW_ROOT}/src/kernel/error.cpp"
        "${NOPEVIEW_ROOT}/src/kernel/event.cpp"
        "${NOPEVIEW_ROOT}/src/kernel/log.cpp"
        "${NOPEVIEW_ROOT}/src/kernel/task.cpp"
        "${NOPEVIEW_ROOT}/src/kernel/view.cpp"
    )

    target_include_directories(nopeview_tests
        PRIVATE "${NOPEVIEW_INCLUDE_DIR}" "${NOPEVIEW_ROOT}/src/kernel"
    )
    # NOPEVIEW_BUILD_SHARED keeps the white box definitions consistent with the
    # dllimport declarations in the public headers (C4273 otherwise).
    target_compile_definitions(nopeview_tests PRIVATE ${NOPEVIEW_COMMON_DEFINITIONS} NOPEVIEW_BUILD_SHARED)
    target_link_libraries(nopeview_tests PRIVATE nopeview_kernel nopeview::gtest_main windowscodecs ole32 user32 shell32)

    # The vendored GoogleTest archives reference the PDB of their original build.
    target_link_options(nopeview_tests PRIVATE /IGNORE:4099)

    nopeview_apply_own_warnings(nopeview_tests)
    nopeview_set_output_dirs(nopeview_tests)

    include(GoogleTest)
    gtest_discover_tests(nopeview_tests DISCOVERY_MODE PRE_TEST)
endif()

# -----------------------------------------------------------------------------
# Summary.
# -----------------------------------------------------------------------------
message(STATUS "NopeView ${PROJECT_VERSION}, ABI 0, ${CMAKE_BUILD_TYPE} build")
message(STATUS "  runtime output: ${NOPEVIEW_BIN_DIR}")
message(STATUS "  import library: ${NOPEVIEW_LIB_DIR}")
message(STATUS "  tests:          ${NOPEVIEW_BUILD_TESTS}")
