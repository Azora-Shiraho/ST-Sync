cmake_minimum_required(VERSION 3.22)

# Android entry point of the native side.
#
# The desktop build uses the repository root CMakeLists.txt together with the
# desktop options and the Qt application. Android needs neither, so this entry
# point builds the same core, protocol and JNI subdirectories directly and
# repeats the small platform configuration that the JNI subdirectory relies on
# (stsync_platform_flags and PROJECT_VERSION). The desktop root defines the
# identical interface target; keep the two in step.
#
# The resulting library is libstsync_jni.so, which stsync.bridge.StsyncBridge
# loads with System.loadLibrary("stsync_jni").

project(stsync_android_native VERSION 0.1.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(stsync_platform_flags INTERFACE)
target_compile_features(stsync_platform_flags INTERFACE cxx_std_20)

# apps/android/app/src/main/cpp -> repository root (ST-Sync).
get_filename_component(STSYNC_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../.." ABSOLUTE)
if(NOT EXISTS "${STSYNC_REPO_ROOT}/core/CMakeLists.txt" OR NOT EXISTS "${STSYNC_REPO_ROOT}/jni/CMakeLists.txt")
    message(FATAL_ERROR
        "ST-Sync repository root not found from ${CMAKE_CURRENT_SOURCE_DIR} "
        "(resolved to ${STSYNC_REPO_ROOT})")
endif()

add_subdirectory("${STSYNC_REPO_ROOT}/core" "${CMAKE_CURRENT_BINARY_DIR}/stsync-core")
add_subdirectory("${STSYNC_REPO_ROOT}/protocol" "${CMAKE_CURRENT_BINARY_DIR}/stsync-protocol")
add_subdirectory("${STSYNC_REPO_ROOT}/material" "${CMAKE_CURRENT_BINARY_DIR}/stsync-material")
add_subdirectory("${STSYNC_REPO_ROOT}/jni" "${CMAKE_CURRENT_BINARY_DIR}/stsync-jni")

set(STSYNC_NODE_ROOT "${STSYNC_REPO_ROOT}/build/components/node24")
if(NOT EXISTS "${STSYNC_NODE_ROOT}/bin/${ANDROID_ABI}/libnode.so")
    message(FATAL_ERROR "Pinned Android runtime missing. Run tools/android/prepare-embedded-runtime.ps1 first.")
else()
    add_library(stsync_node SHARED IMPORTED)
    set_target_properties(stsync_node PROPERTIES IMPORTED_LOCATION "${STSYNC_NODE_ROOT}/bin/${ANDROID_ABI}/libnode.so")
    add_library(stsync_node_host SHARED node_host.cpp)
    target_include_directories(stsync_node_host PRIVATE "${STSYNC_NODE_ROOT}/include/node")
    target_link_libraries(stsync_node_host PRIVATE stsync_node log)
endif()
