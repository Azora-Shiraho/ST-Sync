cmake_minimum_required(VERSION 3.24)

project(STSync
    VERSION 0.1.1
    DESCRIPTION "ST-Sync desktop and Android tavern manager"
    LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(stsync_helpers)
# Includes the header dependency check; the module runs it while being read.
include(stsync_header_dependencies)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(STSYNC_BUILD_DESKTOP "Build the Qt Widgets desktop application" ON)
option(STSYNC_BUILD_TESTS "Build unit and fixture tests" ON)
option(STSYNC_ISOLATED_PAIRED_WHOLE_CANDIDATE "Enable paired whole-instance sync for an isolated development build" OFF)
option(STSYNC_PAIRED_WHOLE_BETA "Build the Windows paired-sync Beta" OFF)
set(STSYNC_DESKTOP_DISPLAY_VERSION "${PROJECT_VERSION}")
if(STSYNC_PAIRED_WHOLE_BETA)
    if(STSYNC_ISOLATED_PAIRED_WHOLE_CANDIDATE)
        message(FATAL_ERROR "The Beta and isolated development options must not be combined")
    endif()
    set(STSYNC_DESKTOP_DISPLAY_VERSION "0.1.2-beta.1")
endif()
option(STSYNC_BUILD_JNI "Build the JNI bridge library for the Android application" OFF)
option(STSYNC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
include(stsync_windows_stamp_candidate)
include(stsync_windows_flat_candidate)

if(MSVC)
    add_compile_options(/utf-8 /permissive- /W4 /EHsc)
    if(STSYNC_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
    endif()
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
    if(STSYNC_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()
endif()

add_library(stsync_platform_flags INTERFACE)
target_compile_features(stsync_platform_flags INTERFACE cxx_std_20)

add_subdirectory(core)
add_subdirectory(protocol)
add_subdirectory(material)

if(STSYNC_BUILD_JNI)
    add_subdirectory(jni)
endif()

if(STSYNC_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    add_subdirectory(tools)
endif()

if(STSYNC_BUILD_DESKTOP)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/CMakeLists.txt")
        # The desktop directory requires Qt itself; this lookup exists only so the
        # summary below reports the version that was found instead of "not found".
        stsync_find_qt(_stsync_qt_found)
        add_subdirectory(apps/desktop)
    else()
        message(WARNING "STSYNC_BUILD_DESKTOP is ON but apps/desktop is not present")
    endif()
endif()

sts_print_build_summary()
