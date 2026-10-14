# ST-Sync desktop application: Qt 6 Widgets, C++20, code-built interface.
#
# The repository root adds this directory when STSYNC_BUILD_DESKTOP is ON, so the
# Qt SDK is resolved here and only here. No .ui files and no QML are used: every
# widget is constructed in code and every design value comes from the token set
# in src/app/tokens.hpp.

find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Widgets Svg)

set(STSYNC_DESKTOP_SOURCES
    src/main.cpp

    src/app/tokens.hpp
    src/app/theme.hpp
    src/app/theme.cpp
    src/app/spring.hpp
    src/app/spring.cpp
    src/app/settings.hpp
    src/app/settings.cpp
    src/app/icons.hpp
    src/app/icons.cpp
    src/app/self_check.hpp
    src/app/self_check.cpp

    src/widgets/primitives.hpp
    src/widgets/primitives.cpp
    src/widgets/nav_sidebar.hpp
    src/widgets/nav_sidebar.cpp
    src/widgets/context_toolbar.hpp
    src/widgets/context_toolbar.cpp
    src/widgets/task_center.hpp
    src/widgets/task_center.cpp

    src/pages/page.hpp
    src/pages/page.cpp
    src/pages/tavern_page.hpp
    src/pages/tavern_page.cpp
    src/pages/install_page.hpp
    src/pages/install_page.cpp
    src/pages/sync_page.hpp
    src/pages/sync_page.cpp
    src/pages/settings_page.hpp
    src/pages/settings_page.cpp
    src/pages/logs_page.hpp
    src/pages/logs_page.cpp

    src/sync/diff_model.hpp
    src/sync/diff_model.cpp
    src/sync/demo_data.hpp
    src/sync/demo_data.cpp
    src/sync/sync_detail_panel.hpp
    src/sync/sync_detail_panel.cpp

    src/onboarding/setup_dialog.hpp
    src/onboarding/setup_dialog.cpp

    src/main_window.hpp
    src/main_window.cpp)

qt_add_executable(stsync_desktop WIN32 ${STSYNC_DESKTOP_SOURCES})

target_include_directories(stsync_desktop PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_link_libraries(stsync_desktop
    PRIVATE
        Qt6::Widgets
        Qt6::Svg
        stsync::core)

# The shared core is Qt independent, so the desktop target only consumes it.
target_compile_definitions(stsync_desktop PRIVATE
    STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}")

set_target_properties(stsync_desktop PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    AUTOMOC ON
    AUTORCC ON
    AUTOUIC OFF
    WIN32_EXECUTABLE TRUE)

qt_finalize_executable(stsync_desktop)