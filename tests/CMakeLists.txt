cmake_minimum_required(VERSION 3.24)

set(STSYNC_FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

add_executable(stsync_core_tests
    unit/core_tests.cpp
    unit/test_main.cpp)
target_link_libraries(stsync_core_tests PRIVATE stsync::protocol)
target_include_directories(stsync_core_tests PRIVATE unit)
target_compile_definitions(stsync_core_tests PRIVATE
    STSYNC_FIXTURE_DIR="${STSYNC_FIXTURE_DIR}")
set_target_properties(stsync_core_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_executable(stsync_protocol_tests
    unit/protocol_tests.cpp
    unit/test_main.cpp)
target_link_libraries(stsync_protocol_tests PRIVATE stsync::protocol)
target_include_directories(stsync_protocol_tests PRIVATE unit)
target_compile_definitions(stsync_protocol_tests PRIVATE
    STSYNC_FIXTURE_DIR="${STSYNC_FIXTURE_DIR}")
set_target_properties(stsync_protocol_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_executable(stsync_integration_tests
    integration/integration_tests.cpp
    unit/test_main.cpp)
target_link_libraries(stsync_integration_tests PRIVATE stsync::protocol)
target_include_directories(stsync_integration_tests PRIVATE unit)
target_compile_definitions(stsync_integration_tests PRIVATE
    STSYNC_INTEGRATION_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/tmp")
set_target_properties(stsync_integration_tests PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON)

add_test(NAME core COMMAND stsync_core_tests)
add_test(NAME protocol COMMAND stsync_protocol_tests)
add_test(NAME integration COMMAND stsync_integration_tests)

# Repeatable part of the interface acceptance check: the desktop application
# drives a real window, exercises the interactions and writes a report. The
# desktop target is added after this directory, so the registration is deferred
# to the end of the root directory, where the target exists. A failing item makes
# the test fail through the process exit code.
function(stsync_register_desktop_self_check report_path)
    if(NOT TARGET stsync_desktop)
        return()
    endif()

    # The application needs the Qt runtime next to it on PATH, and a real
    # platform plugin. The Qt runtime directory is derived from the Qt location
    # recorded at configure time, and is passed through cmake -E env so a PATH
    # value cannot be split by list separators.
    set(_desktop_runtime_path "$ENV{PATH}")
    if(DEFINED Qt6_DIR AND EXISTS "${Qt6_DIR}")
        get_filename_component(_qt_prefix "${Qt6_DIR}/../../.." ABSOLUTE)
        if(EXISTS "${_qt_prefix}/bin")
            set(_desktop_runtime_path "${_qt_prefix}/bin;$ENV{PATH}")
        endif()
    endif()

    add_test(NAME desktop_self_check
        COMMAND "${CMAKE_COMMAND}" -E env
            "QT_QPA_PLATFORM=windows"
            "PATH=${_desktop_runtime_path}"
            "$<TARGET_FILE:stsync_desktop>"
            --no-onboarding
            --demo
            --motion on
            --self-check "${report_path}")
    set_tests_properties(desktop_self_check PROPERTIES
        TIMEOUT 240
        LABELS desktop)
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL stsync_register_desktop_self_check
    "${CMAKE_CURRENT_BINARY_DIR}/desktop-self-check.txt")