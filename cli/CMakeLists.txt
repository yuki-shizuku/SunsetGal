add_executable(sunset-gal
    src/main.cpp
    src/commands.cpp
)

if(MSVC)
    # commands.cpp contains em-dashes in help text; keep the compiler in UTF-8.
    target_compile_options(sunset-gal PRIVATE /utf-8)
endif()

target_link_libraries(sunset-gal
    PRIVATE
        sg_engine
)

target_compile_definitions(sunset-gal
    PRIVATE
        SUNSET_TEMPLATES_DIR="${CMAKE_SOURCE_DIR}/templates"
        SUNSET_CLI_VERSION="${PROJECT_VERSION}"
)

if(WIN32)
    set_target_properties(sunset-gal PROPERTIES OUTPUT_NAME "sunset-gal")
endif()
