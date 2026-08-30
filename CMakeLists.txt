cmake_minimum_required(VERSION 3.25)

project(SunsetGal
    VERSION 0.2.0
    DESCRIPTION "Windows-native 2D Visual Novel engine"
    LANGUAGES CXX
)

# ----------------------------------------------------------------------------
# Global compile settings
# ----------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ----------------------------------------------------------------------------
# Options
# ----------------------------------------------------------------------------
option(SG_BUILD_ENGINE  "Build the engine static library"     ON)
option(SG_BUILD_CLI     "Build the sunset-gal CLI tool"       ON)
option(SG_BUILD_RUNTIME "Build the runtime host (run.exe)"     ON)
option(SG_WARNINGS_AS_ERRORS "Treat warnings as errors"        OFF)

# ----------------------------------------------------------------------------
# Platform-specific
# ----------------------------------------------------------------------------
if(MSVC)
    add_compile_options(/W4 /permissive- /Zc:__cplusplus)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX UNICODE _UNICODE)
    if(SG_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(SG_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()
endif()

# ----------------------------------------------------------------------------
# Sub-projects
# ----------------------------------------------------------------------------
if(SG_BUILD_ENGINE)
    add_subdirectory(engine)
endif()

if(SG_BUILD_CLI)
    add_subdirectory(cli)
endif()

if(SG_BUILD_RUNTIME)
    add_subdirectory(runtime)
endif()

message(STATUS "")
message(STATUS "SunsetGal ${PROJECT_VERSION} configured")
message(STATUS "  Build engine : ${SG_BUILD_ENGINE}")
message(STATUS "  Build CLI    : ${SG_BUILD_CLI}")
message(STATUS "  Build runtime: ${SG_BUILD_RUNTIME}")
message(STATUS "")
