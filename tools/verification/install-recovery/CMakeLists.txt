cmake_minimum_required(VERSION 3.24)
project(stsync_install_recovery_verification LANGUAGES CXX)
# Focused verification: recompile the complete install path from this checkout,
# reusing only unchanged core/protocol archives from an identified baseline.
get_filename_component(STSYNC_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(NOT STSYNC_BASELINE_BUILD)
    message(FATAL_ERROR "Provide STSYNC_BASELINE_BUILD with unchanged core/protocol archives")
endif()
find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Network Widgets Svg)
add_executable(install_recovery_tests
    "${STSYNC_ROOT}/apps/desktop/src/engine/profile.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/engine/scope_names.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/engine/toolchain.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/engine/install_plan.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/runtime/task_controller.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/runtime/task_controller.hpp"
    "${STSYNC_ROOT}/apps/desktop/src/runtime/install_controller.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/runtime/install_controller.hpp"
    "${STSYNC_ROOT}/apps/desktop/tests/install_recovery_tests.cpp"
    "${STSYNC_ROOT}/apps/desktop/tests/desktop_test_main.cpp")
set_target_properties(install_recovery_tests PROPERTIES AUTOMOC ON)
target_compile_definitions(install_recovery_tests PRIVATE STSYNC_INSTALL_RECOVERY_TESTS)
target_link_libraries(install_recovery_tests PRIVATE
    "${STSYNC_BASELINE_BUILD}/protocol/stsync_protocol.lib"
    "${STSYNC_BASELINE_BUILD}/core/stsync_core.lib"
    Qt6::Core Qt6::Gui Qt6::Network ws2_32 shell32)
# Compile changed UI translation units without a full application link/build.
add_library(install_recovery_ui_compile OBJECT
    "${STSYNC_ROOT}/apps/desktop/src/pages/install_page.cpp"
    "${STSYNC_ROOT}/apps/desktop/src/main_window.cpp")
target_link_libraries(install_recovery_ui_compile PRIVATE Qt6::Widgets Qt6::Svg Qt6::Network)
foreach(target install_recovery_tests install_recovery_ui_compile)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS STSYNC_DESKTOP_VERSION="0.1.1")
    target_compile_options(${target} PRIVATE /utf-8 /W4 /WX /EHsc)
    target_include_directories(${target} PRIVATE
        "${STSYNC_ROOT}/apps/desktop/src" "${STSYNC_ROOT}/tests/unit"
        "${STSYNC_ROOT}/core/include" "${STSYNC_ROOT}/protocol/include"
        "${STSYNC_ROOT}/material/include")
endforeach()
