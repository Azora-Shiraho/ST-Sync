cmake_minimum_required(VERSION 3.24)
project(STSyncBootstrapProfileChecks LANGUAGES CXX)
find_package(Threads REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
enable_testing()
add_executable(bootstrap_profile_header_test profile_header_test.cpp)
target_compile_features(bootstrap_profile_header_test PRIVATE cxx_std_20)
target_compile_definitions(bootstrap_profile_header_test PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
target_link_libraries(bootstrap_profile_header_test PRIVATE Threads::Threads)
if(MSVC)
    target_compile_options(bootstrap_profile_header_test PRIVATE /W4 /WX /utf-8)
else()
    target_compile_options(bootstrap_profile_header_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
add_test(NAME bootstrap_profile_counter_and_json
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_profile_tools.py"
        --header-test "$<TARGET_FILE:bootstrap_profile_header_test>"
        --cmake "${CMAKE_COMMAND}" --compiler "${CMAKE_CXX_COMPILER}")
