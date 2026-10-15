# Header dependency tracking check for MSVC with the Ninja generator.
#
# Ninja learns the header dependencies of an object file from the /showIncludes
# output of cl.exe and strips those lines with the prefix CMake stored in
# CMakeFiles/rules.ninja. cl.exe writes that prefix in the console output code
# page, while CMake decodes it with a fixed code page: when the two disagree the
# prefix lands in rules.ninja mis-decoded, Ninja matches nothing, and every
# object file ends up recorded with zero header dependencies. Editing a header
# then recompiles nothing and the binary mixes object files built against
# different header versions, which shows up as heap corruption or access
# violations at run time.
#
# The probe below reproduces CMake's own prefix detection and stops the
# configure step with instructions when the prefix cannot be read, so a broken
# dependency graph never reaches a build. The root CMakeLists includes this
# module after project(), and the probe runs while the module is read.

if(MSVC AND CMAKE_GENERATOR STREQUAL "Ninja")
    set(_stsync_dep_probe_dir "${CMAKE_BINARY_DIR}/stsync-dep-probe")
    file(MAKE_DIRECTORY "${_stsync_dep_probe_dir}")
    file(WRITE "${_stsync_dep_probe_dir}/probe_header.hpp"
        "#pragma once\nstruct stsync_dep_probe { int value; };\n")
    file(WRITE "${_stsync_dep_probe_dir}/probe_source.cpp"
        "#include \"probe_header.hpp\"\nint stsync_dep_probe_value() { return 1; }\n")

    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /c
            "${_stsync_dep_probe_dir}/probe_source.cpp"
            "/Fo${_stsync_dep_probe_dir}/probe_source.obj"
        WORKING_DIRECTORY "${_stsync_dep_probe_dir}"
        OUTPUT_VARIABLE _stsync_dep_probe_output
        ERROR_VARIABLE _stsync_dep_probe_error
        RESULT_VARIABLE _stsync_dep_probe_result)

    if(NOT _stsync_dep_probe_result EQUAL 0)
        string(SUBSTRING "${_stsync_dep_probe_output}\n${_stsync_dep_probe_error}" 0 400 _stsync_dep_probe_excerpt)
        message(WARNING
            "header dependency probe could not compile; skipping the check "
            "(compiler exited with ${_stsync_dep_probe_result})\n${_stsync_dep_probe_excerpt}")
    else()
        set(_stsync_dep_probe_text "${_stsync_dep_probe_output}\n${_stsync_dep_probe_error}")
        if(_stsync_dep_probe_text MATCHES "including file" OR _stsync_dep_probe_text MATCHES "包含文件")
            message(STATUS "header dependency tracking: MSVC /showIncludes prefix is readable")
        else()
            message(FATAL_ERROR
                "Ninja cannot read the MSVC /showIncludes prefix, so no header dependency "
                "would be recorded and an incremental build would mix object files built "
                "against different headers.\n"
                "Build with tools/scripts/build-windows.ps1, which runs the toolchain with the "
                "UTF-8 console code page, or run chcp 65001 before configuring and building "
                "with the same console code page.")
        endif()
    endif()
endif()
