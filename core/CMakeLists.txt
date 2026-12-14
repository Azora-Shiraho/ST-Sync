add_library(stsync_core STATIC
    src/consensus.cpp
    src/content.cpp
    src/judgement.cpp
    src/plan.cpp
    src/relative_path.cpp
    src/sha256.cpp
    src/sync_mapping.cpp
    src/sync_scope.cpp
    src/tavern_layout.cpp
    src/update_manifest.cpp
    src/utf8.cpp
    third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.c)

add_library(stsync::core ALIAS stsync_core)

target_include_directories(stsync_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/monocypher)

if(MSVC)
    set_source_files_properties(
        third_party/monocypher/monocypher.c
        third_party/monocypher/monocypher-ed25519.c
        PROPERTIES COMPILE_OPTIONS "/W0")
else()
    set_source_files_properties(
        third_party/monocypher/monocypher.c
        third_party/monocypher/monocypher-ed25519.c
        PROPERTIES COMPILE_OPTIONS "-w")
endif()

target_link_libraries(stsync_core PUBLIC stsync_platform_flags)

# The core stays independent of Qt, Android and any runtime host: it is linked
# by the desktop application, by the tests and by the JNI bridge.
target_compile_definitions(stsync_core PUBLIC STSYNC_CORE_VERSION="${PROJECT_VERSION}")

set_target_properties(stsync_core PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)