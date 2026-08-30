# ----------------------------------------------------------------------------
# Dependencies: fmt + spdlog
# Resolution order: vcpkg / find_package -> FetchContent fallback (needs
# internet on first configure, then cached under build/_deps).
# ----------------------------------------------------------------------------
include(FetchContent)

set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
set(FMT_DOC     OFF CACHE BOOL "" FORCE)
set(FMT_TEST    OFF CACHE BOOL "" FORCE)

# Tell spdlog to use the external fmt (not its bundled copy). Without this,
# spdlog's bundled spdlog/fmt/bundled/format.h conflicts with the externally-
# fetched fmt when both headers appear in the same translation unit
# (e.g. cli/src/commands.cpp includes <fmt/core.h> then <spdlog/spdlog.h>;
# the two fmt copies have different namespace versions and macro guards,
# producing errors like "code_point_length_impl not found", "int128_opt
# undeclared", etc.).
set(SPDLOG_FMT_EXTERNAL ON CACHE BOOL "" FORCE)

find_package(fmt    QUIET CONFIG)
find_package(spdlog QUIET CONFIG)

if(NOT fmt_FOUND)
    message(STATUS "[sg_engine] fmt not found via find_package; using FetchContent")
    FetchContent_Declare(
        fmt
        GIT_REPOSITORY https://github.com/fmtlib/fmt.git
        GIT_TAG        10.2.1
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(fmt)
endif()

if(NOT spdlog_FOUND)
    message(STATUS "[sg_engine] spdlog not found via find_package; using FetchContent")
    FetchContent_Declare(
        spdlog
        GIT_REPOSITORY https://github.com/gabime/spdlog.git
        GIT_TAG        v1.13.0
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(spdlog)
endif()

# ----------------------------------------------------------------------------
# sg_engine — static library
# ----------------------------------------------------------------------------
add_library(sg_engine STATIC
    src/core/application.cpp
    src/core/window.cpp
    src/render/renderer.cpp
    src/audio/audio_engine.cpp
    src/audio/mf_decoder.cpp
    src/font/font_renderer.cpp
    src/script/script_host.cpp
    src/script/template_io.cpp
    src/resource/vpk.cpp
    src/persist.cpp
    src/style.cpp
    src/video/video_player.cpp
)

target_include_directories(sg_engine
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(MSVC)
    # UTF-8 source charset silences C4819 (non-CP936 comment chars) and is
    # required for any UTF-8 string literals (e.g. HLSL is ASCII, fine).
    target_compile_options(sg_engine PRIVATE /utf-8)
endif()

target_link_libraries(sg_engine
    PUBLIC
        fmt::fmt
        spdlog::spdlog
)

# ---- Phase 3: embedded Python ---------------------------------------------
find_package(Python3 COMPONENTS Development QUIET)
if(Python3_FOUND)
    target_link_libraries(sg_engine PUBLIC Python3::Python)
    message(STATUS "[sg_engine] embedded Python: ${Python3_EXECUTABLE}")
else()
    message(WARNING "[sg_engine] Python3 development files not found; "
                    "scripting host will build but fail at runtime")
endif()

if(WIN32)
    # For MinGW, point the linker at the Windows SDK lib directory.
    set(_SDK_LIB_DIR "D:/Windows Kits/10/Lib/10.0.26100.0/um/x64")
    target_link_directories(sg_engine PUBLIC "${_SDK_LIB_DIR}")
    target_link_libraries(sg_engine
        PUBLIC
            d3d12
            dxgi
            dxguid
            dwrite
            d3dcompiler
            windowscodecs
            xaudio2
            mfplat
            mfreadwrite
            mfuuid
            ole32
            oleaut32
            uuid
            shlwapi
    )
    target_compile_definitions(sg_engine PUBLIC SUNSET_PLATFORM_WINDOWS=1)
endif()
