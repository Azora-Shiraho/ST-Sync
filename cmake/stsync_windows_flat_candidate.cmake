# A separately configured, explicitly called fixture path. Production and the
# existing fixture entry point never select this candidate implicitly.
option(STSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE "Build the explicit Windows flat fixture-copy candidate and synthetic probe" OFF)
if(STSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE)
    if(NOT WIN32 OR NOT STSYNC_BUILD_TESTS OR NOT STSYNC_BUILD_DESKTOP)
        message(FATAL_ERROR "The Windows flat copy candidate requires Windows, desktop and tests")
    endif()
    if(NOT CMAKE_BINARY_DIR MATCHES "flat-copy-candidate")
        message(FATAL_ERROR "Use a separate flat-copy-candidate binary directory")
    endif()
    if(STSYNC_ENABLE_WINDOWS_STAMP_COPY_CANDIDATE)
        message(FATAL_ERROR "The flat copy comparison requires the private-stamp candidate OFF")
    endif()
endif()

function(stsync_attach_windows_flat_candidate target)
    if(NOT STSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE)
        return()
    endif()
    if(NOT target STREQUAL "stsync_desktop_test_support" OR NOT TARGET ${target})
        message(FATAL_ERROR "Refusing flat candidate on a non-fixture target")
    endif()
    get_target_property(fixture ${target} INTERFACE_STSYNC_FIXTURE_COPY_BUILD)
    if(NOT fixture)
        message(FATAL_ERROR "Flat candidate target lacks the fixture boundary")
    endif()
    target_sources(${target} PRIVATE
        "${PROJECT_SOURCE_DIR}/apps/desktop/tests/windows_flat_source.cpp"
        "${PROJECT_SOURCE_DIR}/apps/desktop/tests/windows_flat_source_native.cpp"
        "${PROJECT_SOURCE_DIR}/apps/desktop/tests/windows_source_inspection.cpp")
    target_include_directories(${target} PUBLIC "${PROJECT_SOURCE_DIR}/apps/desktop/tests")
    # All fixture consumers must see the same private class/access declarations.
    # The production library/application do not link this support variant.
    target_compile_definitions(${target} PUBLIC STSYNC_WINDOWS_FLAT_COPY_CANDIDATE=1)
endfunction()
