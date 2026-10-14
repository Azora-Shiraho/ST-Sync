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
    unit/protocol_tests.cpp
    unit/test_main.cpp)
target_link_libraries(stsync_protocol_tests PRIVATE stsync::protocol)
target_include_directories(stsync_protocol_tests PRIVATE unit)
target_compile_definitions(stsync_protocol_tests PRIVATE
    STSYNC_FIXTURE_DIR="${STSYNC_FIXTURE_DIR}")
set_target_properties(stsync_protocol_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_test(NAME core COMMAND stsync_core_tests)
add_test(NAME protocol COMMAND stsync_protocol_tests)