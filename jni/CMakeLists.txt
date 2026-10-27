# JNI bridge for the shared ST-Sync core and protocol libraries.
#
# Desktop (JVM verification on Windows/Linux/macOS):
#   cmake -S . -B build -DSTSYNC_BUILD_JNI=ON -DSTSYNC_JAVA_HOME=<JDK>
#   The library imports the JVM (jvm.lib / libjvm) so the JVM verification
#   program under tests/jni can load it with System.load.
#
# Android (built from apps/android/app/src/main/cpp/CMakeLists.txt with the NDK
# toolchain): jni.h comes from the NDK sysroot and no JVM import library is
# linked. The same sources and the same Java/Kotlin native method names apply.
#
# This file is always included with add_subdirectory, so it declares no minimum
# CMake version of its own: the desktop repository root requires 3.24 and the
# Android entry point requires 3.22, which is the NDK default.

add_library(stsync_jni SHARED
    src/stsync_jni.cpp)

add_library(stsync::jni ALIAS stsync_jni)

target_include_directories(stsync_jni
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

target_link_libraries(stsync_jni
    PRIVATE
        stsync::protocol
        stsync::material)

set_target_properties(stsync_jni PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON
    OUTPUT_NAME stsync_jni)

if(ANDROID)
    # The NDK sysroot provides jni.h and jni_md.h; Android has no JVM to import.
    message(STATUS "stsync_jni: Android target, using the NDK JNI headers")
else()
    set(STSYNC_JAVA_HOME "" CACHE PATH
        "JDK used for jni.h and the JVM import library of the desktop JNI bridge")

    if(NOT STSYNC_JAVA_HOME AND DEFINED ENV{JAVA_HOME})
        set(STSYNC_JAVA_HOME "$ENV{JAVA_HOME}")
    endif()

    set(_stsync_jni_headers "")
    set(_stsync_jni_jvm "")

    if(STSYNC_JAVA_HOME AND EXISTS "${STSYNC_JAVA_HOME}/include/jni.h")
        set(_stsync_jni_headers "${STSYNC_JAVA_HOME}/include")
        if(WIN32)
            list(APPEND _stsync_jni_headers "${STSYNC_JAVA_HOME}/include/win32")
            set(_stsync_jni_jvm "${STSYNC_JAVA_HOME}/lib/jvm.lib")
        elseif(APPLE)
            list(APPEND _stsync_jni_headers "${STSYNC_JAVA_HOME}/include/darwin")
            set(_stsync_jni_jvm "${STSYNC_JAVA_HOME}/lib/server/libjvm.dylib")
        else()
            list(APPEND _stsync_jni_headers "${STSYNC_JAVA_HOME}/include/linux")
            set(_stsync_jni_jvm "${STSYNC_JAVA_HOME}/lib/server/libjvm.so")
        endif()
    endif()

    if(NOT _stsync_jni_jvm OR NOT EXISTS "${_stsync_jni_jvm}")
        find_package(JNI QUIET)
        if(JNI_FOUND)
            set(_stsync_jni_headers ${JNI_INCLUDE_DIRS})
            set(_stsync_jni_jvm ${JNI_LIBRARIES})
        endif()
    endif()

    if(NOT _stsync_jni_headers OR NOT _stsync_jni_jvm)
        message(FATAL_ERROR
            "STSYNC_BUILD_JNI requires a JDK with JNI headers and a JVM import library.\n"
            "Pass -DSTSYNC_JAVA_HOME=<jdk directory> or set JAVA_HOME.")
    endif()

    target_include_directories(stsync_jni PRIVATE ${_stsync_jni_headers})
    target_link_libraries(stsync_jni PRIVATE ${_stsync_jni_jvm})
    message(STATUS "stsync_jni: JVM import ${_stsync_jni_jvm}")
endif()
