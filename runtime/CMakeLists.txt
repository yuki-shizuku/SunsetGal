add_executable(run
    src/main.cpp
    src/crash_handler.cpp
)

if(MSVC)
    # main.cpp contains UTF-8 CJK string literals for the demo scene.
    target_compile_options(run PRIVATE /utf-8)
endif()

# main.cpp #includes <Python.h>. In a Debug build _DEBUG is defined, which
# makes CPython's pyconfig.h emit `#pragma comment(lib, "python310_d.lib")`
# (the *debug* import lib). We only ship the release import lib, so suppress
# that pragma and rely on the explicit python310.lib link instead.
target_compile_definitions(run PRIVATE Py_NO_LINK_LIB)

target_link_libraries(run
    PRIVATE
        sg_engine
        dbghelp
)

# Make the embedded Python DLL discoverable at runtime (Phase 3).
if(Python3_FOUND)
    get_filename_component(SG_PY_DIR "${Python3_EXECUTABLE}" DIRECTORY)
    string(REPLACE "\\" "\\\\" SG_PY_DIR_ESC "${SG_PY_DIR}")
    target_compile_definitions(run PRIVATE SG_PYTHON_DLL_DIR="${SG_PY_DIR_ESC}")
endif()

if(WIN32)
    set_target_properties(run PROPERTIES OUTPUT_NAME "run")
endif()
