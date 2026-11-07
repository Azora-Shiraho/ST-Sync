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
    unit/bootstrap_tests.cpp
    unit/protocol_tests.cpp
    unit/test_main.cpp)
target_link_libraries(stsync_protocol_tests PRIVATE stsync::protocol)
target_include_directories(stsync_protocol_tests PRIVATE unit)
target_compile_definitions(stsync_protocol_tests PRIVATE
    STSYNC_FIXTURE_DIR="${STSYNC_FIXTURE_DIR}")
set_target_properties(stsync_protocol_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_executable(stsync_material_tests
    unit/material_tests.cpp
    unit/test_main.cpp)
target_link_libraries(stsync_material_tests PRIVATE stsync::material)
target_include_directories(stsync_material_tests PRIVATE unit)
target_compile_definitions(stsync_material_tests PRIVATE
    STSYNC_FIXTURE_DIR="${STSYNC_FIXTURE_DIR}")
set_target_properties(stsync_material_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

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
add_test(NAME material COMMAND stsync_material_tests)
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

    # The desktop binaries need the Qt runtime on PATH; the Qt runtime directory
    # is derived from the Qt location recorded at configure time and is passed
    # through cmake -E env so a PATH value cannot be split by list separators.
    set(_desktop_runtime_path "$ENV{PATH}")
    if(DEFINED Qt6_DIR AND EXISTS "${Qt6_DIR}")
        get_filename_component(_qt_prefix "${Qt6_DIR}/../../.." ABSOLUTE)
        if(EXISTS "${_qt_prefix}/bin")
            set(_desktop_runtime_path "${_qt_prefix}/bin;$ENV{PATH}")
        endif()
    endif()

    # Engine and runtime cases of the desktop layer: no window, no Qt widgets, so
    # they run wherever the desktop preset configured (DG1/DG2 rules).
    if(TARGET stsync_desktop_tests)
        add_test(NAME desktop_engine
            COMMAND "${CMAKE_COMMAND}" -E env
                "PATH=${_desktop_runtime_path}"
                "$<TARGET_FILE:stsync_desktop_tests>")
        set_tests_properties(desktop_engine PROPERTIES
            TIMEOUT 300
            LABELS desktop)
    endif()

    add_test(NAME desktop_self_check
        COMMAND "${CMAKE_COMMAND}" -E env
            "QT_QPA_PLATFORM=windows"
            "PATH=${_desktop_runtime_path}"
            "$<TARGET_FILE:stsync_desktop>"
            --no-onboarding
            --demo
            --motion on
            --offline-self-check-root "${CMAKE_BINARY_DIR}/offline-self-check"
            --self-check "${report_path}")
    set_tests_properties(desktop_self_check PROPERTIES
        TIMEOUT 240
        LABELS desktop)
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL stsync_register_desktop_self_check
    "${CMAKE_CURRENT_BINARY_DIR}/desktop-self-check.txt")

# File-derived UI labels are intentionally testable without Qt or user data.
add_executable(stsync_tavern_display_tests
    unit/tavern_display_tests.cpp
    unit/test_main.cpp
    ../apps/desktop/src/engine/tavern_content.cpp)
target_include_directories(stsync_tavern_display_tests PRIVATE
    unit ../apps/desktop/src)
target_link_libraries(stsync_tavern_display_tests PRIVATE stsync::core)
add_test(NAME tavern_display COMMAND stsync_tavern_display_tests)

add_executable(stsync_tavern_summary_tests
    unit/tavern_summary_tests.cpp
    unit/test_main.cpp
    ../apps/desktop/src/engine/tavern_content.cpp
    ../apps/desktop/src/engine/tavern_summary.cpp)
target_include_directories(stsync_tavern_summary_tests PRIVATE unit ../apps/desktop/src)
target_compile_definitions(stsync_tavern_summary_tests PRIVATE STSYNC_FIXTURE_DIR="${STSYNC_FIXTURE_DIR}")
target_link_libraries(stsync_tavern_summary_tests PRIVATE stsync::protocol)
add_test(NAME tavern_summary COMMAND stsync_tavern_summary_tests)

# The receive-window synchronization primitive also runs without a Qt SDK.
find_package(Threads REQUIRED)
add_executable(stsync_native_receive_hash_gate_tests
    ../apps/desktop/tests/native_receive_hash_gate_tests.cpp)
target_compile_definitions(stsync_native_receive_hash_gate_tests PRIVATE STSYNC_NATIVE_RECEIVE_TEST_GATE=1)
target_link_libraries(stsync_native_receive_hash_gate_tests PRIVATE Threads::Threads)
add_test(NAME native_receive_hash_gate COMMAND stsync_native_receive_hash_gate_tests)
set_tests_properties(native_receive_hash_gate PROPERTIES TIMEOUT 30 LABELS "desktop;synthetic")

# Preview planning is Qt-free: isolate its CPU cost from disk and GUI timing.
add_executable(stsync_preview_engine_tests
    ../apps/desktop/tests/sync_preview_engine_tests.cpp
    unit/test_main.cpp
    ../apps/desktop/src/engine/sync_session.cpp
    ../apps/desktop/src/engine/manifest.cpp
    ../apps/desktop/src/engine/toolchain.cpp)
target_include_directories(stsync_preview_engine_tests PRIVATE unit ../apps/desktop/src)
target_link_libraries(stsync_preview_engine_tests PRIVATE stsync::core)
if(MSVC)
    target_compile_definitions(stsync_preview_engine_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_test(NAME preview_engine COMMAND stsync_preview_engine_tests)
set_tests_properties(preview_engine PROPERTIES TIMEOUT 30 LABELS "desktop;synthetic")

# The exact storage-probe policy used by the Qt copy worker, with fake devices.
add_executable(stsync_bootstrap_storage_probe_tests
    ../apps/desktop/tests/bootstrap_storage_probe_tests.cpp
    unit/test_main.cpp)
target_include_directories(stsync_bootstrap_storage_probe_tests PRIVATE unit ../apps/desktop/src)
target_link_libraries(stsync_bootstrap_storage_probe_tests PRIVATE stsync::core)
add_test(NAME bootstrap_storage_probe COMMAND stsync_bootstrap_storage_probe_tests)
set_tests_properties(bootstrap_storage_probe PROPERTIES TIMEOUT 30 LABELS "desktop;bootstrap;synthetic")

# Bounded key caching shares the exact comparison/merge selection with Qt code.
add_executable(stsync_bootstrap_sort_record_tests
    ../apps/desktop/tests/bootstrap_sort_record_tests.cpp
    unit/test_main.cpp)
target_include_directories(stsync_bootstrap_sort_record_tests PRIVATE unit ../apps/desktop/src)
target_link_libraries(stsync_bootstrap_sort_record_tests PRIVATE stsync::protocol)
add_test(NAME bootstrap_sort_record COMMAND stsync_bootstrap_sort_record_tests)
set_tests_properties(bootstrap_sort_record PROPERTIES TIMEOUT 120 LABELS "desktop;bootstrap;synthetic")

# Test-only actual pinned-reader integration, also buildable without Qt.
# This target has no production issuer, snapshot or publication entry point.
add_executable(stsync_bootstrap_source_session_tests
    ../apps/desktop/tests/bootstrap_source_session.cpp
    ../apps/desktop/tests/bootstrap_source_session_tests.cpp
    ../apps/desktop/tests/bootstrap_source_reader.cpp
    unit/test_main.cpp)
target_include_directories(stsync_bootstrap_source_session_tests PRIVATE unit ../apps/desktop/tests)
target_compile_definitions(stsync_bootstrap_source_session_tests PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
target_link_libraries(stsync_bootstrap_source_session_tests PRIVATE stsync::protocol Threads::Threads)
add_test(NAME bootstrap_source_session COMMAND stsync_bootstrap_source_session_tests)
set_tests_properties(bootstrap_source_session PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;synthetic")

# Linux kernel-sealed anonymous content, isolated from production and durable storage.
add_executable(stsync_bootstrap_private_content_tests
    ../apps/desktop/tests/bootstrap_private_content.cpp
    ../apps/desktop/tests/bootstrap_private_content_tests.cpp
    ../apps/desktop/tests/bootstrap_source_session.cpp
    ../apps/desktop/tests/bootstrap_source_reader.cpp
    unit/test_main.cpp)
target_include_directories(stsync_bootstrap_private_content_tests PRIVATE unit ../apps/desktop/tests)
target_compile_definitions(stsync_bootstrap_private_content_tests PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
target_link_libraries(stsync_bootstrap_private_content_tests PRIVATE stsync::protocol Threads::Threads)
add_test(NAME bootstrap_private_content COMMAND stsync_bootstrap_private_content_tests)
set_tests_properties(bootstrap_private_content PROPERTIES TIMEOUT 90 LABELS "desktop;bootstrap;synthetic")

# Production-source VSS completion policy; no Qt, COM calls or fake provider.
add_executable(stsync_vss_async_completion_tests
    ../apps/desktop/src/engine/vss_async_completion.cpp
    ../apps/desktop/tests/vss_async_completion_tests.cpp
    unit/test_main.cpp)
target_include_directories(stsync_vss_async_completion_tests PRIVATE unit ../apps/desktop/src)
target_compile_definitions(stsync_vss_async_completion_tests PRIVATE STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1)
set_target_properties(stsync_vss_async_completion_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
add_test(NAME vss_async_completion COMMAND stsync_vss_async_completion_tests)
set_tests_properties(vss_async_completion PROPERTIES TIMEOUT 30 LABELS "desktop;bootstrap;synthetic")

# Standalone Windows private-stamp tests: native adapter on Windows, portable
# lifecycle/race policy elsewhere. Fixture integration is separately opt-in.
add_executable(stsync_windows_stamp_reader_tests
    ../apps/desktop/tests/windows_stamp_reader.cpp
    ../apps/desktop/tests/windows_source_inspection.cpp
    ../apps/desktop/tests/windows_stamp_reader_tests.cpp
    unit/test_main.cpp)
target_include_directories(stsync_windows_stamp_reader_tests PRIVATE unit ../apps/desktop/tests)
target_compile_definitions(stsync_windows_stamp_reader_tests PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
set_target_properties(stsync_windows_stamp_reader_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
add_test(NAME windows_stamp_reader COMMAND stsync_windows_stamp_reader_tests)
set_tests_properties(windows_stamp_reader PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;synthetic")

# Explicit acceptance only: native symlink fixtures require suitable privileges
# or Developer Mode. Never make that an implicit requirement of normal CTest.
option(STSYNC_BUILD_WINDOWS_STAMP_NATIVE_PROBE "Build the disconnected native stamp-reader acceptance probe" OFF)
if(STSYNC_BUILD_WINDOWS_STAMP_NATIVE_PROBE)
    if(NOT WIN32)
        message(FATAL_ERROR "The native Windows stamp probe requires Windows and its SDK")
    endif()
    add_executable(stsync_windows_stamp_native_probe
        ../apps/desktop/tests/windows_stamp_reader.cpp
        ../apps/desktop/tests/windows_source_inspection.cpp
        ../apps/desktop/tests/windows_stamp_reader_tests.cpp
        unit/test_main.cpp)
    target_include_directories(stsync_windows_stamp_native_probe PRIVATE unit ../apps/desktop/tests)
    target_compile_definitions(stsync_windows_stamp_native_probe PRIVATE
        STSYNC_BOOTSTRAP_TEST_BUILD=1 STSYNC_WINDOWS_STAMP_NATIVE_PROBE=1)
    set_target_properties(stsync_windows_stamp_native_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME windows_stamp_native COMMAND stsync_windows_stamp_native_probe windows_stamp_native_)
    set_tests_properties(windows_stamp_native PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;native")
endif()

# Explicit synthetic QFile comparison, independently usable with desktop OFF.
# It cannot accept a user-data root and never enables the copier candidate.
if(STSYNC_BUILD_WINDOWS_STAMP_QT_PROBE)
    find_package(Qt6 6.11 REQUIRED COMPONENTS Core)
    add_executable(stsync_windows_stamp_qt_probe
        ../apps/desktop/tests/windows_stamp_qt_probe.cpp
        ../apps/desktop/tests/windows_stamp_reader.cpp
        ../apps/desktop/tests/windows_source_inspection.cpp)
    target_include_directories(stsync_windows_stamp_qt_probe PRIVATE ../apps/desktop/tests)
    target_compile_definitions(stsync_windows_stamp_qt_probe PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
    target_link_libraries(stsync_windows_stamp_qt_probe PRIVATE Qt6::Core)
    set_target_properties(stsync_windows_stamp_qt_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endif()

# Independent flat-source policy/parser target. The explicit copier candidate
# has a separate configure gate; production never links this target.
add_executable(stsync_windows_flat_source_tests
    ../apps/desktop/tests/windows_flat_source.cpp
    ../apps/desktop/tests/windows_flat_source_native.cpp
    ../apps/desktop/tests/windows_source_inspection.cpp
    ../apps/desktop/tests/windows_flat_source_tests.cpp
    ../apps/desktop/tests/windows_flat_records_tests.cpp
    unit/test_main.cpp)
target_include_directories(stsync_windows_flat_source_tests PRIVATE unit ../apps/desktop/tests)
target_compile_definitions(stsync_windows_flat_source_tests PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
set_target_properties(stsync_windows_flat_source_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
add_test(NAME windows_flat_source COMMAND stsync_windows_flat_source_tests)
set_tests_properties(windows_flat_source PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;synthetic")

option(STSYNC_BUILD_WINDOWS_FLAT_SOURCE_NATIVE_PROBE "Build the disconnected native flat-source acceptance probe" OFF)
if(STSYNC_BUILD_WINDOWS_FLAT_SOURCE_NATIVE_PROBE)
    if(NOT WIN32)
        message(FATAL_ERROR "The native flat source probe requires Windows and its SDK")
    endif()
    if(NOT CMAKE_BINARY_DIR MATCHES "flat-source-native")
        message(FATAL_ERROR "Use a separate flat-source-native binary directory")
    endif()
    add_executable(stsync_windows_flat_source_native_probe
        ../apps/desktop/tests/windows_flat_source.cpp
        ../apps/desktop/tests/windows_flat_source_native.cpp
        ../apps/desktop/tests/windows_source_inspection.cpp
        ../apps/desktop/tests/windows_flat_source_tests.cpp
        ../apps/desktop/tests/windows_flat_records_tests.cpp
        unit/test_main.cpp)
    target_include_directories(stsync_windows_flat_source_native_probe PRIVATE unit ../apps/desktop/tests)
    target_compile_definitions(stsync_windows_flat_source_native_probe PRIVATE
        STSYNC_BOOTSTRAP_TEST_BUILD=1 STSYNC_WINDOWS_FLAT_NATIVE_PROBE=1)
    set_target_properties(stsync_windows_flat_source_native_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME windows_flat_source_native COMMAND stsync_windows_flat_source_native_probe windows_flat_native_)
    set_tests_properties(windows_flat_source_native PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;native")
endif()

# Optional tooling checks do not add Python as a dependency of core tests.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME windows_flat_copy_boundary
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/apps/desktop/tests/check_windows_flat_candidate.py"
            --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_CXX_COMPILER}")
    add_test(NAME windows_flat_copy_report_tools
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/apps/desktop/tests/windows_flat_copy_probe_tools_tests.py")
    set_tests_properties(windows_flat_copy_boundary windows_flat_copy_report_tools PROPERTIES TIMEOUT 180 LABELS "bootstrap;tooling")
else()
    message(STATUS "Python3 unavailable: flat-copy tooling checks are not registered; native probe is separate")
endif()
