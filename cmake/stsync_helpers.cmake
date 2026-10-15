# Shared helpers for ST-Sync builds.

set(STSYNC_QT_MIN_VERSION "6.11" CACHE STRING "Minimum accepted Qt 6 version")

# Locate Qt 6 without failing the whole configure when it is missing.
function(stsync_find_qt out_found)
    set(_found FALSE)
    find_package(Qt6 ${STSYNC_QT_MIN_VERSION} QUIET
        COMPONENTS Core Gui Widgets Network Concurrent Sql Svg Test)
    if(Qt6_FOUND)
        set(_found TRUE)
    endif()
    set(${out_found} ${_found} PARENT_SCOPE)
endfunction()

function(sts_print_build_summary)
    message(STATUS "ST-Sync ${PROJECT_VERSION}")
    message(STATUS "  generator        : ${CMAKE_GENERATOR}")
    message(STATUS "  build type       : ${CMAKE_BUILD_TYPE}")
    message(STATUS "  compiler         : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
    message(STATUS "  desktop app      : ${STSYNC_BUILD_DESKTOP}")
    message(STATUS "  tests            : ${STSYNC_BUILD_TESTS}")
    message(STATUS "  jni bridge       : ${STSYNC_BUILD_JNI}")
    if(Qt6_VERSION)
        message(STATUS "  qt6              : ${Qt6_VERSION}")
    else()
        message(STATUS "  qt6              : not found")
    endif()
endfunction()