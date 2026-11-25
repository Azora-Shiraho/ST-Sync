add_library(stsync_protocol STATIC
    src/bootstrap.cpp
    src/confirmation.cpp
    src/frame.cpp
    src/json.cpp
    src/limits.cpp
    src/messages.cpp
    src/paired_sync.cpp
    src/paired_file.cpp
    src/paired_whole.cpp)

add_library(stsync::protocol ALIAS stsync_protocol)

target_include_directories(stsync_protocol
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

target_link_libraries(stsync_protocol PUBLIC stsync::core)

set_target_properties(stsync_protocol PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
