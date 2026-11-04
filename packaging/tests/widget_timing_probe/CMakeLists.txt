cmake_minimum_required(VERSION 3.24)
set(CMAKE_TRY_COMPILE_CONFIGURATION Release)
project(widget_timing_probe LANGUAGES CXX)
set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 20)
find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Widgets Svg)
get_filename_component(REPO "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(SRC "${REPO}/apps/desktop/src")
add_executable(widget_timing_probe probe.cpp
 "${SRC}/widgets/primitives.cpp" "${SRC}/widgets/primitives.hpp"
 "${SRC}/app/spring.cpp" "${SRC}/app/spring.hpp"
 "${SRC}/app/theme.cpp" "${SRC}/app/theme.hpp"
 "${SRC}/app/settings.cpp" "${SRC}/app/settings.hpp"
 "${SRC}/app/icons.cpp" "${SRC}/app/icons.hpp")
target_include_directories(widget_timing_probe PRIVATE "${SRC}")
target_compile_definitions(widget_timing_probe PRIVATE STSYNC_TEST_BUILD_ROOT="${REPO}/build")
target_compile_options(widget_timing_probe PRIVATE /utf-8)
target_link_libraries(widget_timing_probe PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg advapi32 user32)
