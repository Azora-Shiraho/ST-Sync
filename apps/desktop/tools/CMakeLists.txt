# DG1 acceptance tools.
#
# Two ways to configure this directory:
#
#   standalone (its own project):
#     cmake -S apps/desktop/tools -B build/dg1-tools -G Ninja -DSTSYNC_DG1_STANDALONE=ON
#     cmake --build build/dg1-tools
#
#   as a child of the desktop build (apps/desktop/CMakeLists.txt adds this
#   directory when it exists): STSYNC_DG1_STANDALONE stays OFF, so the already
#   defined stsync::core, stsync::protocol and stsync_desktop_support targets are
#   reused and the shared sources are not compiled twice.
#
# The switch defaults to ON only when this directory is configured as its own top
# level project, so both callers work without extra arguments and a wrong guess
# cannot duplicate the core targets.

cmake_minimum_required(VERSION 3.24)

set(STSYNC_DG1_STANDALONE_DEFAULT OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(STSYNC_DG1_STANDALONE_DEFAULT ON)
endif()
option(STSYNC_DG1_STANDALONE "Build the DG1 tools as their own project"
       ${STSYNC_DG1_STANDALONE_DEFAULT})

set(STSYNC_DG1_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(STSYNC_DG1_DESKTOP_SRC "${STSYNC_DG1_REPO_ROOT}/apps/desktop/src")

if(STSYNC_DG1_STANDALONE)
    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        project(STSyncDg1Tools LANGUAGES CXX)
    endif()
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    if(MSVC)
        add_compile_options(/utf-8 /permissive- /W4 /EHsc)
    else()
        add_compile_options(-Wall -Wextra -Wpedantic)
    endif()

    # The shared core and protocol are compiled from their sources here, because
    # in this mode nothing else defines them.
    add_library(stsync_dg1_core STATIC
        "${STSYNC_DG1_REPO_ROOT}/core/src/consensus.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/content.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/judgement.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/plan.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/relative_path.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/sha256.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/sync_mapping.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/sync_scope.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/tavern_layout.cpp"
        "${STSYNC_DG1_REPO_ROOT}/core/src/utf8.cpp")
    target_include_directories(stsync_dg1_core PUBLIC "${STSYNC_DG1_REPO_ROOT}/core/include")
    set_target_properties(stsync_dg1_core PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        POSITION_INDEPENDENT_CODE ON)

    add_library(stsync_dg1_protocol STATIC
        "${STSYNC_DG1_REPO_ROOT}/protocol/src/frame.cpp"
        "${STSYNC_DG1_REPO_ROOT}/protocol/src/json.cpp"
        "${STSYNC_DG1_REPO_ROOT}/protocol/src/limits.cpp"
        "${STSYNC_DG1_REPO_ROOT}/protocol/src/messages.cpp")
    target_include_directories(stsync_dg1_protocol PUBLIC
        "${STSYNC_DG1_REPO_ROOT}/protocol/include")
    target_link_libraries(stsync_dg1_protocol PUBLIC stsync_dg1_core)
    set_target_properties(stsync_dg1_protocol PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        POSITION_INDEPENDENT_CODE ON)

    set(STSYNC_DG1_CORE_LIB stsync_dg1_core)
    set(STSYNC_DG1_PROTOCOL_LIB stsync_dg1_protocol)
else()
    # Child of the desktop build: reuse what the parent already defined.
    set(STSYNC_DG1_CORE_LIB stsync::core)
    set(STSYNC_DG1_PROTOCOL_LIB stsync::protocol)
endif()

# The engine layer the tools call: profile, profile store, scan and toolchain.
# It needs no Qt, so the tools build without the widget stack.
set(STSYNC_DG1_ENGINE_SOURCES
    "${STSYNC_DG1_DESKTOP_SRC}/engine/toolchain.cpp"
    "${STSYNC_DG1_DESKTOP_SRC}/engine/scope_names.cpp"
    "${STSYNC_DG1_DESKTOP_SRC}/engine/profile.cpp"
    "${STSYNC_DG1_DESKTOP_SRC}/engine/profile_store.cpp"
    "${STSYNC_DG1_DESKTOP_SRC}/engine/directory_scan.cpp")

if(TARGET stsync_desktop_support)
    set(STSYNC_DG1_ENGINE_LIB stsync_desktop_support)
else()
    add_library(stsync_dg1_engine STATIC ${STSYNC_DG1_ENGINE_SOURCES})
    target_include_directories(stsync_dg1_engine PUBLIC "${STSYNC_DG1_DESKTOP_SRC}")
    target_link_libraries(stsync_dg1_engine
        PUBLIC ${STSYNC_DG1_CORE_LIB} ${STSYNC_DG1_PROTOCOL_LIB})
    target_compile_definitions(stsync_dg1_engine PRIVATE _CRT_SECURE_NO_WARNINGS)
    set_target_properties(stsync_dg1_engine PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        POSITION_INDEPENDENT_CODE ON)
    set(STSYNC_DG1_ENGINE_LIB stsync_dg1_engine)
endif()

# The two tools are declared one by one on purpose: an earlier revision shared
# them through a helper function whose definition and call used different name
# prefixes, which made CMake report the call as an unknown command. Repeating
# four settings per target keeps the names trivially verifiable.
add_executable(stsync_dg1_fixture make_dg1_fixture.cpp)
target_link_libraries(stsync_dg1_fixture PRIVATE ${STSYNC_DG1_ENGINE_LIB})
set_target_properties(stsync_dg1_fixture PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON)

add_executable(stsync_dg1_acceptance dg1_acceptance.cpp)
target_link_libraries(stsync_dg1_acceptance PRIVATE ${STSYNC_DG1_ENGINE_LIB})
set_target_properties(stsync_dg1_acceptance PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON)
