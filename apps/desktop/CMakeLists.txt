# ST-Sync desktop application: Qt 6 Widgets, C++20, code-built interface.
#
# The repository root adds this directory when STSYNC_BUILD_DESKTOP is ON, so the
# Qt SDK is resolved here and only here. No .ui files and no QML are used: every
# widget is constructed in code and every design value comes from the token set
# in src/app/tokens.hpp.
#
# Two source layers:
#   engine   profile, scanning, scope and mapping rules; Qt free on purpose
#   runtime  processes, run intent and task control; needs Qt Core only
# Production shares one static library. Fixture tests compile a separate variant
# without a window. Runtime headers are public, so Qt Core is a public dependency.

find_package(Qt6 6.11 REQUIRED COMPONENTS Core Gui Widgets Svg Network)

option(STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED "Enable stopped directory bootstrap" ON)
option(STSYNC_ISOLATED_CONTINUITY_CANDIDATE "Enable complete continuation in an isolated Windows acceptance build" OFF)
if(STSYNC_ISOLATED_CONTINUITY_CANDIDATE AND NOT WIN32)
    message(FATAL_ERROR "The isolated continuity candidate requires the Windows capture helper")
endif()

# The boundary test reuses actual target compiler arguments, not a guessed set.
if(STSYNC_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_GENERATOR STREQUAL "Ninja" AND NOT MSVC)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()


set(STSYNC_DESKTOP_ENGINE_SOURCES
    src/engine/profile.hpp
    src/engine/profile.cpp
    src/engine/archive_package.cpp
    src/engine/profile_store.hpp
    src/engine/profile_store.cpp
    src/engine/scope_names.hpp
    src/engine/scope_names.cpp
    src/engine/directory_scan.hpp
    src/engine/directory_scan.cpp
    src/engine/toolchain.hpp
    src/engine/toolchain.cpp
    src/engine/vss_intent_journal.hpp
    src/engine/vss_intent_admission.hpp
    src/engine/vss_snapshot_identity.hpp
    src/engine/vss_async_completion.hpp
    src/engine/vss_async_completion.cpp
    src/engine/run_state.hpp
    src/engine/run_state.cpp
    src/engine/macos_process_identity.hpp
    src/engine/macos_process_identity.cpp
    src/engine/install_plan.hpp
    src/engine/install_plan.cpp
    src/engine/manifest.hpp
    src/engine/manifest.cpp
    src/engine/tavern_content.hpp
    src/engine/tavern_summary.hpp
    src/engine/tavern_content.cpp
    src/engine/tavern_summary.cpp
    src/engine/tavern_config.hpp
    src/engine/tavern_config.cpp
    src/engine/sync_session.hpp
    src/engine/sync_session.cpp
    src/engine/transaction.hpp
    src/engine/transaction.cpp
    src/engine/executor.hpp
    src/engine/executor.cpp
    src/engine/baseline_store.hpp
    src/engine/baseline_store.cpp
    src/engine/paired_sync_history.hpp
    src/engine/paired_sync_history.cpp
    src/engine/paired_sync_plan.hpp
    src/engine/paired_sync_plan.cpp)

set(STSYNC_DESKTOP_RUNTIME_SOURCES
    src/runtime/managed_program_guard.hpp
    src/runtime/managed_program_guard.cpp
    src/runtime/verified_managed_candidate.hpp
    src/runtime/verified_managed_candidate.cpp
    src/runtime/run_store.hpp
    src/runtime/run_store.cpp
    src/runtime/process_handle.hpp
    src/runtime/process_handle.cpp
    src/runtime/helper_capture_channel.cpp src/runtime/helper_recovery_custody.cpp src/runtime/owned_helper_process.cpp
    src/runtime/windows_private_pipe.hpp
    src/runtime/windows_private_pipe.cpp
    src/runtime/service_probe.hpp
    src/runtime/service_probe.cpp
    src/runtime/tavern_runner.hpp
    src/runtime/tavern_runner.cpp
    src/runtime/live_source_directory.cpp
    src/runtime/task_controller.hpp
    src/runtime/task_controller.cpp
    src/runtime/managed_live_source_hold.hpp
    src/runtime/managed_live_source_hold.cpp src/runtime/helper_lifecycle_custody.cpp
    src/runtime/managed_source_pause.hpp
    src/runtime/managed_source_pause.cpp
    src/runtime/managed_process_probe.hpp
    src/runtime/managed_process_probe.cpp
    src/runtime/native_bootstrap.hpp
    src/runtime/native_bootstrap.cpp
    src/runtime/component_prepare.hpp
    src/runtime/component_prepare.cpp
    src/runtime/install_controller.hpp
    src/runtime/install_controller.cpp
    src/runtime/sync_controller.hpp
    src/runtime/sync_controller.cpp)

list(APPEND STSYNC_DESKTOP_RUNTIME_SOURCES
    src/runtime/native_identity.hpp
    src/runtime/native_identity.cpp
    src/runtime/native_identity_windows.cpp
    src/runtime/native_session.hpp
    src/runtime/native_receive.hpp
    src/runtime/native_receive.cpp
    src/runtime/native_receive_worker.hpp
    src/runtime/native_receive_worker.cpp
    src/runtime/native_session.cpp
    src/runtime/native_discovery.hpp
    src/runtime/native_discovery.cpp
    src/runtime/legacy_http_client.hpp
    src/runtime/legacy_http_client.cpp
    src/runtime/legacy_receive_task.hpp
    src/runtime/legacy_receive_task.cpp
    # §14 reverse share service and cross-end task query.
    src/runtime/native_share.hpp
    src/runtime/native_share.cpp
    src/runtime/native_task_store.hpp
    src/runtime/native_task_store.cpp
    src/runtime/paired_sync_journal.hpp
    src/runtime/paired_sync_journal.cpp
    src/runtime/paired_sync_outbound.hpp
    src/runtime/paired_sync_outbound.cpp
    src/runtime/paired_sync_incoming.hpp
    src/runtime/paired_sync_incoming.cpp
    src/runtime/paired_sync_run.hpp
    src/runtime/paired_sync_run.cpp
    src/runtime/paired_whole_scan.cpp
    src/runtime/paired_whole_transfer.cpp
    src/runtime/paired_whole_job.cpp
    src/runtime/attached_extras_sync.cpp
    src/runtime/paired_sync_whole_scope.hpp
    src/runtime/paired_sync_whole_scope.cpp)

# DG6: verified staging -> runtime material deployment. The gate is Qt free and
# the controller reuses the transaction journal and the shared consensus.
list(APPEND STSYNC_DESKTOP_ENGINE_SOURCES
    src/engine/deploy_gate.hpp
    src/engine/deploy_gate.cpp)
list(APPEND STSYNC_DESKTOP_RUNTIME_SOURCES
    src/runtime/deployment_controller.hpp
    src/runtime/deployment_controller.cpp
    src/runtime/tavern_card.hpp
    src/runtime/tavern_card.cpp)

# src/runtime/sync_controller.cpp is the P3 sync orchestration: it runs the Qt
# free engine off the window thread and publishes the preview and the run result.

# Production and fixture builds are separate complete libraries. A compile
# definition must never give a test translation unit a different class layout
# from the support library it links.
function(stsync_configure_desktop_support target)
    target_include_directories(${target} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")

    target_link_libraries(${target}
        PUBLIC
            stsync::core
            stsync::protocol
            stsync::material
            # The runtime layer now carries the sync model types the pages consume,
            # and those header-only display helpers use QColor and QIcon; the support
            # library therefore needs Qt Gui as well as Qt Core.
            Qt6::Core
            Qt6::Network
            Qt6::Gui)

    # The tool locator reads PATH, ProgramFiles and the like through std::getenv: the
    # CRT deprecation warning for it is about a risk that does not apply to reading a
    # variable, and the project builds with warnings as errors in the strict run.
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(WIN32)
        target_link_libraries(${target} PRIVATE Crypt32 Ncrypt Advapi32 Bcrypt Shell32 Ole32)
    endif()

    set_target_properties(${target} PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        AUTOMOC ON)

endfunction()

add_library(stsync_desktop_support STATIC
    ${STSYNC_DESKTOP_ENGINE_SOURCES}
    ${STSYNC_DESKTOP_RUNTIME_SOURCES})
stsync_configure_desktop_support(stsync_desktop_support)
if(STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED)
    target_compile_definitions(stsync_desktop_support PRIVATE STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED=1)
endif()
if(STSYNC_ISOLATED_CONTINUITY_CANDIDATE)
    target_compile_definitions(stsync_desktop_support PRIVATE STSYNC_ISOLATED_CONTINUITY_CANDIDATE=1)
endif()
target_compile_definitions(stsync_desktop_support PUBLIC
    STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1 STSYNC_NATIVE_RECEIVE_PRODUCTION_BUILD=1)
set_property(TARGET stsync_desktop_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD FALSE)
set_property(TARGET stsync_desktop_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_FIXTURE_COPY_BUILD)
set_property(TARGET stsync_desktop_support PROPERTY INTERFACE_STSYNC_RECEIVE_HASH_GATE_BUILD FALSE)
set_property(TARGET stsync_desktop_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_RECEIVE_HASH_GATE_BUILD)

# This component belongs only in a dedicated one-shot helper process. It is
# excluded from the GUI source list and from the default build.
set_property(TARGET stsync_desktop_support PROPERTY INTERFACE_STSYNC_VSS_HELPER_PROCESS FALSE)
set_property(TARGET stsync_desktop_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_VSS_HELPER_PROCESS)
add_library(stsync_owned_vss_helper_runtime STATIC EXCLUDE_FROM_ALL
    src/runtime/helper_capture_channel.cpp src/runtime/helper_recovery_custody.cpp src/runtime/windows_private_pipe.cpp
    src/runtime/owned_snapshot_driver.cpp src/runtime/owned_vss_capture.cpp
    src/engine/vss_async_completion.cpp src/engine/vss_snapshot_inspection.cpp
    src/runtime/native_copy_parent.cpp src/runtime/native_private_leaf.cpp
    src/runtime/native_private_leaf_native.cpp src/runtime/pinned_source_origin.cpp
    src/runtime/owned_selected_capture.cpp src/runtime/captured_tree_export.cpp src/runtime/native_owned_journal.cpp src/runtime/native_recovery_admission.cpp)
target_link_libraries(stsync_owned_vss_helper_runtime PUBLIC stsync::core)
target_include_directories(stsync_owned_vss_helper_runtime PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(stsync_owned_vss_helper_runtime PRIVATE
    STSYNC_OWNED_VSS_HELPER_BUILD=1 STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1)
set_target_properties(stsync_owned_vss_helper_runtime PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
set_property(TARGET stsync_owned_vss_helper_runtime PROPERTY INTERFACE_STSYNC_VSS_HELPER_PROCESS TRUE)
set_property(TARGET stsync_owned_vss_helper_runtime APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_VSS_HELPER_PROCESS)
if(WIN32)
    target_compile_definitions(stsync_owned_vss_helper_runtime PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(stsync_owned_vss_helper_runtime PRIVATE VssApi Ole32 Advapi32 Bcrypt)
endif()

# Fixed-image one-shot helper. Capture still requires actual held custody and
# does not authorize source publication. Existing executable name is retained.
option(STSYNC_BUILD_OWNED_HELPER_DIAGNOSTIC "Build isolated owned capture helper" ON)
if(STSYNC_BUILD_OWNED_HELPER_DIAGNOSTIC AND WIN32)
    enable_language(RC)
    configure_file(resources/owned_helper_version.rc.in
        "${CMAKE_CURRENT_BINARY_DIR}/owned_helper_version.rc" @ONLY)
    add_executable(stsync_owned_helper_diagnostic EXCLUDE_FROM_ALL
        src/runtime/owned_helper_main.cpp src/runtime/owned_helper_process.cpp src/runtime/helper_lifecycle_custody.cpp
        "${CMAKE_CURRENT_BINARY_DIR}/owned_helper_version.rc")
    target_include_directories(stsync_owned_helper_diagnostic PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(stsync_owned_helper_diagnostic PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(stsync_owned_helper_diagnostic PRIVATE stsync_owned_vss_helper_runtime Advapi32 Bcrypt Ole32 Shell32)
    set_target_properties(stsync_owned_helper_diagnostic PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_executable(stsync_recovery_custody_native_probe EXCLUDE_FROM_ALL
        tests/recovery_custody_native_probe.cpp src/runtime/owned_helper_process.cpp src/runtime/helper_lifecycle_custody.cpp
        src/runtime/helper_capture_channel.cpp src/runtime/helper_recovery_custody.cpp src/runtime/windows_private_pipe.cpp)
    target_include_directories(stsync_recovery_custody_native_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(stsync_recovery_custody_native_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(stsync_recovery_custody_native_probe PRIVATE Advapi32 Bcrypt Shell32 Ole32)
    set_target_properties(stsync_recovery_custody_native_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_dependencies(stsync_recovery_custody_native_probe stsync_owned_helper_diagnostic)
endif()

qt_add_resources(STSYNC_APPLICATION_ICON_RESOURCES resources/application_icon.qrc resources/managed_candidate.qrc)

set(STSYNC_DESKTOP_SOURCES
    ${STSYNC_APPLICATION_ICON_RESOURCES}
    src/main.cpp
    src/app/native_connection_coordinator.hpp
    src/app/native_connection_coordinator.cpp
    src/runtime/paired_sync_save_guard.hpp
    src/runtime/paired_sync_save_guard.cpp
    src/runtime/paired_sync_local_apply.hpp
    src/runtime/paired_sync_local_apply.cpp
    src/app/single_instance.hpp
    src/app/single_instance.cpp
    src/app/desktop_lifecycle.hpp
    src/app/desktop_lifecycle.cpp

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
    src/app/run_verification.hpp
    src/app/run_verification.cpp
    src/app/install_verification.hpp
    src/app/install_verification.cpp

    src/widgets/primitives.hpp
    src/widgets/primitives.cpp
    src/widgets/modal_sheet.hpp
    src/widgets/modal_sheet.cpp
    src/widgets/nav_sidebar.hpp
    src/widgets/nav_sidebar.cpp
    src/widgets/context_toolbar.hpp
    src/widgets/context_toolbar.cpp
    src/widgets/task_center.hpp
    src/widgets/task_center.cpp
    src/widgets/toast_host.hpp
    src/widgets/toast_host.cpp

    src/pages/page.hpp
    src/pages/page.cpp
    src/pages/tavern_page.hpp
    src/pages/tavern_page.cpp
    src/pages/install_page.hpp
    src/pages/install_page.cpp
    src/pages/sync_page.hpp
    src/pages/sync_page.cpp
    src/pages/legacy_receive_dialog.hpp
    src/pages/legacy_receive_dialog.cpp
    src/pages/native_connection_dialog.hpp
    src/pages/native_connection_dialog.cpp
    src/pages/native_deployment_dialog.hpp
    src/pages/native_deployment_dialog.cpp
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

# Auto-sync desktop icon header from single source of truth design/icons/icons.json before build.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
    set(STSYNC_ICON_MANIFEST "${CMAKE_SOURCE_DIR}/design/icons/icons.json")
    set(STSYNC_ICON_GEN_SCRIPT "${CMAKE_SOURCE_DIR}/tools/scripts/gen_icons.py")
    set(STSYNC_ICON_GENERATED "${CMAKE_CURRENT_SOURCE_DIR}/src/app/generated_icon_paths.hpp")
    add_custom_target(stsync_generate_icons
        COMMAND "${Python3_EXECUTABLE}" "${STSYNC_ICON_GEN_SCRIPT}" --desktop
        BYPRODUCTS "${STSYNC_ICON_GENERATED}"
        DEPENDS "${STSYNC_ICON_MANIFEST}" "${STSYNC_ICON_GEN_SCRIPT}"
        COMMENT "Syncing Desktop icons from design/icons/icons.json"
        VERBATIM)
    set(STSYNC_THEME_MANIFEST "${CMAKE_SOURCE_DIR}/design/themes/presets.json")
    set(STSYNC_THEME_GEN_SCRIPT "${CMAKE_SOURCE_DIR}/tools/scripts/gen_themes.py")
    set(STSYNC_THEME_GENERATED "${CMAKE_CURRENT_SOURCE_DIR}/src/app/generated_color_presets.hpp")
    add_custom_command(
        OUTPUT "${STSYNC_THEME_GENERATED}"
        COMMAND "${Python3_EXECUTABLE}" "${STSYNC_THEME_GEN_SCRIPT}" --desktop
        DEPENDS "${STSYNC_THEME_MANIFEST}" "${STSYNC_THEME_GEN_SCRIPT}"
        COMMENT "Syncing Desktop color presets from design/themes/presets.json"
        VERBATIM)
    add_custom_target(stsync_generate_themes
        DEPENDS "${STSYNC_THEME_GENERATED}")
endif()

# MANUAL_FINALIZATION: the finalization call at the end of this file is the only
# one, which avoids the double finalization warning from qt_add_executable.
qt_add_executable(stsync_desktop WIN32 MANUAL_FINALIZATION ${STSYNC_DESKTOP_SOURCES})
if(TARGET stsync_generate_icons)
    add_dependencies(stsync_desktop stsync_generate_icons)
endif()
if(TARGET stsync_generate_themes)
    add_dependencies(stsync_desktop stsync_generate_themes)
endif()
if(WIN32)
    enable_language(RC)
    target_sources(stsync_desktop PRIVATE resources/application_icon.rc)
    set_source_files_properties(resources/application_icon.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/icons/stsync.ico")
    target_include_directories(stsync_desktop PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/resources")
endif()

target_include_directories(stsync_desktop PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(STSYNC_PAIRED_WHOLE_BETA OR STSYNC_ISOLATED_PAIRED_WHOLE_CANDIDATE)
    target_compile_definitions(stsync_desktop PRIVATE STSYNC_ENABLE_PAIRED_WHOLE=1)
endif()
target_link_libraries(stsync_desktop
    PRIVATE
        stsync_desktop_support
        Qt6::Widgets
        Qt6::Svg
        Qt6::Network
        stsync::core)

# The shared core is Qt independent, so the desktop target only consumes it.
if(STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED)
    target_compile_definitions(stsync_desktop PRIVATE STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED=1)
endif()
if(STSYNC_ISOLATED_CONTINUITY_CANDIDATE)
    target_compile_definitions(stsync_desktop PRIVATE STSYNC_ISOLATED_CONTINUITY_CANDIDATE=1)
endif()
target_compile_definitions(stsync_desktop PRIVATE
    STSYNC_DESKTOP_VERSION="${STSYNC_DESKTOP_DISPLAY_VERSION}")

set_target_properties(stsync_desktop PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    AUTOMOC ON
    AUTORCC ON
    AUTOUIC OFF
    WIN32_EXECUTABLE TRUE)

qt_finalize_executable(stsync_desktop)

if(STSYNC_BUILD_TESTS)
    # Independent injected-policy binary: never link its variant into the
    # production helper library or desktop support.
    add_executable(stsync_private_copy_policy_tests EXCLUDE_FROM_ALL
        src/runtime/native_copy_parent.cpp src/runtime/native_private_leaf.cpp
        src/runtime/native_private_leaf_native.cpp
        tests/native_private_leaf_tests.cpp tests/native_copy_parent_tests.cpp
        "${CMAKE_SOURCE_DIR}/tests/unit/test_main.cpp")
    target_include_directories(stsync_private_copy_policy_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime"
        "${CMAKE_SOURCE_DIR}/tests/unit")
    target_compile_definitions(stsync_private_copy_policy_tests PRIVATE
        STSYNC_OWNED_VSS_HELPER_BUILD=1 STSYNC_OWNED_COPY_TEST_BUILD=1)
    target_link_libraries(stsync_private_copy_policy_tests PRIVATE stsync::core)
    set_target_properties(stsync_private_copy_policy_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(WIN32)
        target_link_libraries(stsync_private_copy_policy_tests PRIVATE Ole32 Advapi32)
    endif()
    add_test(NAME desktop_private_copy_policy COMMAND stsync_private_copy_policy_tests)
    set_tests_properties(desktop_private_copy_policy PROPERTIES TIMEOUT 30 LABELS "desktop;helper;synthetic")
    # Optional real transient-file probe, explicitly built/run; never CTest.
    add_executable(stsync_source_mapper_policy_tests EXCLUDE_FROM_ALL
        src/runtime/captured_tree_export.cpp src/runtime/helper_capture_channel.cpp src/runtime/windows_private_pipe.cpp
        src/runtime/pinned_source_origin.cpp src/runtime/native_copy_parent.cpp
        src/runtime/native_private_leaf.cpp src/runtime/native_private_leaf_native.cpp
        src/runtime/owned_selected_capture.cpp src/runtime/native_owned_journal.cpp src/runtime/native_recovery_admission.cpp src/runtime/helper_recovery_custody.cpp src/runtime/owned_snapshot_driver.cpp
        src/runtime/owned_vss_capture.cpp src/engine/vss_async_completion.cpp src/engine/vss_snapshot_inspection.cpp
        tests/pinned_source_copy_tests.cpp tests/selected_capture_tests.cpp tests/snapshot_directory_entries_tests.cpp tests/native_owned_journal_tests.cpp tests/native_recovery_admission_tests.cpp "${CMAKE_SOURCE_DIR}/tests/unit/test_main.cpp")
    target_include_directories(stsync_source_mapper_policy_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_compile_definitions(stsync_source_mapper_policy_tests PRIVATE
        STSYNC_OWNED_VSS_HELPER_BUILD=1 STSYNC_OWNED_COPY_TEST_BUILD=1)
    target_link_libraries(stsync_source_mapper_policy_tests PRIVATE stsync::core)
    set_target_properties(stsync_source_mapper_policy_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(WIN32)
        target_link_libraries(stsync_source_mapper_policy_tests PRIVATE VssApi Ole32 Advapi32)
    endif()
    add_test(NAME desktop_source_mapper_policy COMMAND stsync_source_mapper_policy_tests)
    set_tests_properties(desktop_source_mapper_policy PROPERTIES TIMEOUT 30 LABELS "desktop;helper;synthetic")

    # Explicit fresh-temp source identity probe; no VSS execution or automatic CTest.
    add_executable(stsync_native_source_identity_probe EXCLUDE_FROM_ALL
        tests/native_source_identity_probe.cpp src/runtime/live_source_directory.cpp)
    target_include_directories(stsync_native_source_identity_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_native_source_identity_probe PRIVATE stsync_owned_vss_helper_runtime)
    set_target_properties(stsync_native_source_identity_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

    add_executable(stsync_private_copy_native_probe EXCLUDE_FROM_ALL tests/native_private_copy_probe.cpp)
    target_include_directories(stsync_private_copy_native_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime")
    target_link_libraries(stsync_private_copy_native_probe PRIVATE stsync_owned_vss_helper_runtime)
    set_target_properties(stsync_private_copy_native_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    # Synthetic pipe implementation is linked only into this isolated policy target.
    add_executable(stsync_helper_capture_channel_tests EXCLUDE_FROM_ALL
        src/runtime/helper_capture_channel.cpp src/runtime/helper_recovery_custody.cpp tests/helper_capture_channel_policy_tests.cpp tests/recovery_custody_policy_tests.cpp
        "${CMAKE_SOURCE_DIR}/tests/unit/test_main.cpp")
    target_include_directories(stsync_helper_capture_channel_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
    set_target_properties(stsync_helper_capture_channel_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(WIN32)
        target_link_libraries(stsync_helper_capture_channel_tests PRIVATE Advapi32)
    endif()
    add_test(NAME desktop_helper_capture_channel_policy COMMAND stsync_helper_capture_channel_tests)
    set_tests_properties(desktop_helper_capture_channel_policy PROPERTIES TIMEOUT 30 LABELS "desktop;helper;synthetic")
    add_executable(stsync_owned_vss_helper_tests EXCLUDE_FROM_ALL
        tests/owned_snapshot_driver_tests.cpp tests/capture_revocation_tests.cpp
        "${CMAKE_SOURCE_DIR}/tests/unit/test_main.cpp")
    target_include_directories(stsync_owned_vss_helper_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src/runtime" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_owned_vss_helper_tests PRIVATE stsync_owned_vss_helper_runtime)
    set_target_properties(stsync_owned_vss_helper_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME desktop_owned_vss_helper_policy COMMAND stsync_owned_vss_helper_tests)
    set_tests_properties(desktop_owned_vss_helper_policy PROPERTIES TIMEOUT 30 LABELS "desktop;helper;synthetic")
    add_library(stsync_desktop_test_support STATIC
        ${STSYNC_DESKTOP_ENGINE_SOURCES}
        ${STSYNC_DESKTOP_RUNTIME_SOURCES})
    stsync_configure_desktop_support(stsync_desktop_test_support)
    target_compile_definitions(stsync_desktop_test_support PUBLIC
        STSYNC_BOOTSTRAP_TEST_BUILD=1 STSYNC_NATIVE_RECEIVE_PRODUCTION_BUILD=1)
    set_property(TARGET stsync_desktop_test_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD TRUE)
    set_property(TARGET stsync_desktop_test_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_FIXTURE_COPY_BUILD)
    set_property(TARGET stsync_desktop_test_support PROPERTY INTERFACE_STSYNC_RECEIVE_HASH_GATE_BUILD FALSE)
    set_property(TARGET stsync_desktop_test_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_RECEIVE_HASH_GATE_BUILD)
    stsync_attach_windows_stamp_candidate(stsync_desktop_test_support)
    stsync_attach_windows_flat_candidate(stsync_desktop_test_support)
    if(STSYNC_ENABLE_WINDOWS_FLAT_COPY_CANDIDATE)
        add_executable(stsync_windows_flat_copy_probe tests/windows_flat_copy_probe.cpp)
        target_include_directories(stsync_windows_flat_copy_probe PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
        target_link_libraries(stsync_windows_flat_copy_probe PRIVATE stsync_desktop_test_support Qt6::Core)
        set_target_properties(stsync_windows_flat_copy_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        # Deliberately no default CTest entry: the runner persists results and
        # enforces per-case deadlines, including cancelled/failed cleanup.
    endif()

    # Handle-bound source I/O prototype: no source, macro or symbols in production.
    # Isolated full fixed-host/browser diagnostic, never a source issuer.
    add_executable(stsync_private_live_host_probe EXCLUDE_FROM_ALL tests/private_live_host_probe.cpp)
    target_link_libraries(stsync_private_live_host_probe PRIVATE stsync_desktop_support Qt6::Core Qt6::Network)
    target_include_directories(stsync_private_live_host_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    set_target_properties(stsync_private_live_host_probe PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

    add_executable(stsync_bootstrap_source_reader_tests
        tests/bootstrap_source_reader.hpp tests/bootstrap_source_reader.cpp
        tests/bootstrap_source_reader_tests.cpp
        tests/windows_source_inspection.hpp tests/windows_source_inspection.cpp
        tests/windows_source_inspection_tests.cpp tests/desktop_test_main.cpp)
    target_include_directories(stsync_bootstrap_source_reader_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_compile_definitions(stsync_bootstrap_source_reader_tests PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
    target_link_libraries(stsync_bootstrap_source_reader_tests PRIVATE stsync::core)
    set_target_properties(stsync_bootstrap_source_reader_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME desktop_bootstrap_source_reader COMMAND stsync_bootstrap_source_reader_tests)
    set_tests_properties(desktop_bootstrap_source_reader PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;synthetic")

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(stsync_tree_resource_stream_tests tests/tree_resource_stream_tests.cpp tests/resource_block_codec_tests.cpp ../../tests/unit/test_main.cpp)
        target_include_directories(stsync_tree_resource_stream_tests PRIVATE src ../../tests/unit)
        target_link_libraries(stsync_tree_resource_stream_tests PRIVATE stsync::core)
        set_target_properties(stsync_tree_resource_stream_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME desktop_tree_resource_stream COMMAND stsync_tree_resource_stream_tests)
        add_executable(stsync_bootstrap_tree_input_tests
            tests/bootstrap_tree_input.cpp tests/bootstrap_tree_input_tests.cpp
            tests/bootstrap_source_reader.cpp tests/bootstrap_source_session.cpp tests/desktop_test_main.cpp)
        target_include_directories(stsync_bootstrap_tree_input_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_SOURCE_DIR}/tests/unit")
        target_compile_definitions(stsync_bootstrap_tree_input_tests PRIVATE STSYNC_BOOTSTRAP_TEST_BUILD=1)
        target_link_libraries(stsync_bootstrap_tree_input_tests PRIVATE stsync::core stsync::protocol)
        set_target_properties(stsync_bootstrap_tree_input_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
        add_test(NAME desktop_bootstrap_tree_input COMMAND stsync_bootstrap_tree_input_tests)
        set_tests_properties(desktop_bootstrap_tree_input PROPERTIES TIMEOUT 60 LABELS "desktop;bootstrap;synthetic")

    endif()

    # Synthetic-only bridge for the opt-in desktop/Android host integration.
    # It cannot accept an existing source and is absent from production builds.
    add_executable(stsync_bootstrap_fixture tests/bootstrap_fixture_bridge.cpp
        tests/bootstrap_tree_input.cpp tests/bootstrap_source_reader.cpp tests/bootstrap_source_session.cpp)
    target_include_directories(stsync_bootstrap_fixture PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(stsync_bootstrap_fixture PRIVATE stsync_desktop_test_support Qt6::Core)

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_GENERATOR STREQUAL "Ninja" AND NOT MSVC)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_test(NAME desktop_bootstrap_fixture_bridge
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_bootstrap_fixture_bridge.py"
                --fixture "$<TARGET_FILE:stsync_bootstrap_fixture>")
        set_tests_properties(desktop_bootstrap_fixture_bridge PROPERTIES TIMEOUT 180 LABELS desktop)
        add_test(NAME desktop_bootstrap_build_isolation
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_bootstrap_build_isolation.py"
                --build "${CMAKE_BINARY_DIR}" --source "${CMAKE_SOURCE_DIR}"
                --ninja "${CMAKE_MAKE_PROGRAM}" --nm "${CMAKE_NM}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/bootstrap-build-isolation")
        set_tests_properties(desktop_bootstrap_build_isolation PROPERTIES TIMEOUT 90 LABELS desktop)
    endif()


    # Engine and runtime cases: no window, no Qt widgets. The test target is built
    # with the desktop preset and registered by tests/CMakeLists.txt.
    add_executable(stsync_managed_program_guard_tests
        src/runtime/managed_program_guard.cpp tests/managed_program_guard_tests.cpp tests/desktop_test_main.cpp)
    target_include_directories(stsync_managed_program_guard_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_managed_program_guard_tests PRIVATE Qt6::Core)
    set_target_properties(stsync_managed_program_guard_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    add_test(NAME desktop_managed_program_guard COMMAND stsync_managed_program_guard_tests)

    add_executable(stsync_desktop_tests
        tests/engine_tests.cpp
        tests/bootstrap_relative_path_tests.cpp
        tests/bootstrap_stopped_capture_tests.cpp
        tests/runtime_tests.cpp
        tests/source_pause_tests.cpp
        tests/source_bridge_tests.cpp
        tests/managed_process_probe_tests.cpp
        tests/private_live_runner_tests.cpp
        tests/macos_process_lifecycle_tests.cpp
        tests/install_recovery_tests.cpp
        tests/test_harness_helpers_tests.cpp
        tests/sync_tests.cpp
        tests/sync_batch_decision_tests.cpp
        tests/sync_controller_tests.cpp
        tests/deploy_tests.cpp
        tests/desktop_test_main.cpp)
    target_include_directories(stsync_desktop_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_desktop_tests PRIVATE stsync_desktop_test_support Qt6::Core Qt6::Network)
    target_compile_definitions(stsync_desktop_tests PRIVATE
        STSYNC_INSTALL_RECOVERY_TESTS
        STSYNC_MACOS_PROCESS_TESTS
        STSYNC_DESKTOP_TEST_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/tmp")
    set_target_properties(stsync_desktop_tests PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        AUTOMOC ON)

    # Cloud/Linux loopback can exercise the actual encrypted queue with an
    # ephemeral test certificate. This does not bypass platform identity stores
    # or enable bootstrap; the real source proof gate must still reject output.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND Python3_Interpreter_FOUND)
        find_program(STSYNC_TEST_OPENSSL_EXECUTABLE openssl)
        if(STSYNC_TEST_OPENSSL_EXECUTABLE)
            # Production receive/task recovery over temporary loopback TLS.
            # Only the authorized-session precondition is seeded by the fixture;
            # platform credential storage and pairing are not replaced.
            add_executable(stsync_native_receive_recovery_tests
                tests/native_receive_recovery_tests.cpp tests/desktop_test_main.cpp)
            target_include_directories(stsync_native_receive_recovery_tests PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
            target_link_libraries(stsync_native_receive_recovery_tests PRIVATE
                stsync_desktop_support Qt6::Core Qt6::Network)
            add_test(NAME desktop_native_receive_recovery_tls
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_native_receive_recovery.py"
                    --openssl "${STSYNC_TEST_OPENSSL_EXECUTABLE}"
                    --test "$<TARGET_FILE:stsync_native_receive_recovery_tests>")
            set_tests_properties(desktop_native_receive_recovery_tls PROPERTIES
                TIMEOUT 120 LABELS "desktop;synthetic;tls")

            # Keep Linux credential substitution local to this test executable.
            # All session, share, worker, task and protocol code is production.
            add_executable(stsync_native_session_receive_tests
                tests/native_session_receive_tests.cpp tests/desktop_test_main.cpp)
            target_include_directories(stsync_native_session_receive_tests PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
            target_link_libraries(stsync_native_session_receive_tests PRIVATE
                stsync_desktop_support Qt6::Core Qt6::Network)
            target_link_options(stsync_native_session_receive_tests PRIVATE
                "LINKER:--wrap=_ZN6stsync7desktop20load_native_identityERK7QStringPNS0_14NativeIdentityEPS1_"
                "LINKER:--wrap=_ZN6stsync7desktop20remember_native_peerERK7QStringRK15QSslCertificatebbPS1_")
            add_test(NAME desktop_native_session_receive_tls
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_native_session_receive.py"
                    --openssl "${STSYNC_TEST_OPENSSL_EXECUTABLE}"
                    --test "$<TARGET_FILE:stsync_native_session_receive_tests>")
            set_tests_properties(desktop_native_session_receive_tls PROPERTIES
                TIMEOUT 150 LABELS "desktop;synthetic;tls")

            add_executable(stsync_bootstrap_publication_tests
                tests/source_bridge_tests.cpp tests/desktop_test_main.cpp)
            target_include_directories(stsync_bootstrap_publication_tests PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/tests"
                "${CMAKE_SOURCE_DIR}/tests/unit")
            target_compile_definitions(stsync_bootstrap_publication_tests PRIVATE
                STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS=1)
            target_link_libraries(stsync_bootstrap_publication_tests PRIVATE
                stsync_desktop_test_support Qt6::Core Qt6::Network)
            add_test(NAME desktop_bootstrap_publication_tls
                COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_bootstrap_publication_tls.py"
                    --openssl "${STSYNC_TEST_OPENSSL_EXECUTABLE}"
                    --test "$<TARGET_FILE:stsync_bootstrap_publication_tests>")
            set_tests_properties(desktop_bootstrap_publication_tls PROPERTIES
                TIMEOUT 120 LABELS "desktop;bootstrap;synthetic;tls")
        endif()
    endif()

    # The sync engine cases link the engine sources directly instead of the support
    # library, so the DG3 scenarios can run before the Qt runtime layer that consumes
    # them is complete. Same sources, same assertions, no window and no controller.
    set(STSYNC_SYNC_TEST_ENGINE_SOURCES
        src/engine/profile.cpp
    src/engine/archive_package.cpp
        src/engine/scope_names.cpp
        src/engine/toolchain.cpp
        src/engine/manifest.cpp
        src/engine/tavern_content.cpp
        src/engine/tavern_summary.cpp
        src/engine/sync_session.cpp
        src/engine/transaction.cpp
        src/engine/executor.cpp
        src/engine/baseline_store.cpp
    src/engine/paired_sync_history.hpp
    src/engine/paired_sync_history.cpp
    src/engine/paired_sync_plan.hpp
    src/engine/paired_sync_plan.cpp)

    add_executable(stsync_sync_tests
        ${STSYNC_SYNC_TEST_ENGINE_SOURCES}
        tests/sync_tests.cpp
        tests/sync_batch_decision_tests.cpp
        tests/desktop_test_main.cpp)
    target_include_directories(stsync_sync_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
        "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_sync_tests PRIVATE stsync::core stsync::protocol stsync::material)
    target_compile_definitions(stsync_sync_tests PRIVATE
        _CRT_SECURE_NO_WARNINGS
        STSYNC_DESKTOP_TEST_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/tmp-sync")
    set_target_properties(stsync_sync_tests PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON)

endif()

# Scenario tools for the DG1 acceptance run. They are registered but excluded from
# the default build: the acceptance run asks for them explicitly, so a tool that is
# still being written cannot break the application build or the test suite.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tools/CMakeLists.txt")
    add_subdirectory(tools EXCLUDE_FROM_ALL)
endif()

if(STSYNC_BUILD_TESTS)
    add_executable(stsync_animation_tests
        src/app/spring.cpp src/app/spring.hpp
        tests/spring_tests.cpp tests/desktop_test_main.cpp)
    target_include_directories(stsync_animation_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_animation_tests PRIVATE Qt6::Core)
    set_target_properties(stsync_animation_tests PROPERTIES AUTOMOC ON)
    add_test(NAME desktop_animation
        COMMAND "${CMAKE_COMMAND}" -E env
            "PATH=$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
            "$<TARGET_FILE:stsync_animation_tests>")
    set_tests_properties(desktop_animation PROPERTIES TIMEOUT 30 LABELS desktop)
endif()

# Experimental recovery lives only in explicitly requested, non-shipping tests.
option(STSYNC_BUILD_RECOVERY_PROTOTYPE_TESTS "Build isolated recovery prototype tests (never production)" OFF)
if(STSYNC_BUILD_RECOVERY_PROTOTYPE_TESTS)
    if(NOT STSYNC_BUILD_TESTS)
        message(FATAL_ERROR "Recovery prototype requires STSYNC_BUILD_TESTS=ON")
    endif()
    add_subdirectory(tests/recovery_prototype EXCLUDE_FROM_ALL)
endif()

# Offline UI regression: no credential import, network peer or real user tree.
if(STSYNC_BUILD_TESTS)
    # Keep the mid-hash gate out of both shipping and bootstrap fixture support.
    # A complete isolated variant avoids duplicate worker definitions and keeps
    # every consumer on the same public headers, with no conditional layouts.
    add_library(stsync_native_receive_window_support STATIC
        ${STSYNC_DESKTOP_ENGINE_SOURCES}
        ${STSYNC_DESKTOP_RUNTIME_SOURCES})
    stsync_configure_desktop_support(stsync_native_receive_window_support)
    target_include_directories(stsync_native_receive_window_support PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_compile_definitions(stsync_native_receive_window_support
        PUBLIC STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1
        PRIVATE STSYNC_NATIVE_RECEIVE_TEST_GATE=1)
    set_property(TARGET stsync_native_receive_window_support PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD FALSE)
    set_property(TARGET stsync_native_receive_window_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_FIXTURE_COPY_BUILD)
    set_property(TARGET stsync_native_receive_window_support PROPERTY INTERFACE_STSYNC_RECEIVE_HASH_GATE_BUILD TRUE)
    set_property(TARGET stsync_native_receive_window_support APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_RECEIVE_HASH_GATE_BUILD)

    set(native_receive_window_sources ${STSYNC_DESKTOP_SOURCES})
    list(REMOVE_ITEM native_receive_window_sources src/main.cpp)
    add_executable(stsync_native_receive_window_tests
        ${native_receive_window_sources} tests/native_receive_window_tests.cpp)
    target_include_directories(stsync_native_receive_window_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_native_receive_window_tests PRIVATE stsync_native_receive_window_support Qt6::Widgets Qt6::Svg Qt6::Network)
    target_compile_definitions(stsync_native_receive_window_tests PRIVATE
        STSYNC_NATIVE_RECEIVE_TEST_GATE=1 STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}-receive-test")
    set_target_properties(stsync_native_receive_window_tests PROPERTIES AUTOMOC ON)
    add_test(NAME desktop_native_receive_window COMMAND stsync_native_receive_window_tests)
    set_tests_properties(desktop_native_receive_window PROPERTIES TIMEOUT 60 LABELS desktop
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_GENERATOR STREQUAL "Ninja" AND NOT MSVC)
        add_test(NAME desktop_native_receive_build_isolation
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/check_native_receive_build_isolation.py"
                --build "${CMAKE_BINARY_DIR}" --source "${CMAKE_SOURCE_DIR}"
                --ninja "${CMAKE_MAKE_PROGRAM}" --nm "${CMAKE_NM}"
                --output "${CMAKE_CURRENT_BINARY_DIR}/native-receive-build-isolation")
        set_tests_properties(desktop_native_receive_build_isolation PROPERTIES TIMEOUT 60 LABELS "desktop;synthetic")
    endif()
endif()

# Focused synthetic SyncPage race tests; no startup, network or user profile.
if(STSYNC_BUILD_TESTS)
    set(sync_preflight_window_sources ${STSYNC_DESKTOP_SOURCES})
    list(REMOVE_ITEM sync_preflight_window_sources src/main.cpp)
    add_executable(stsync_sync_preflight_window_tests EXCLUDE_FROM_ALL
        ${sync_preflight_window_sources} tests/sync_preflight_window_tests.cpp)
    target_include_directories(stsync_sync_preflight_window_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_sync_preflight_window_tests PRIVATE stsync_desktop_support Qt6::Widgets Qt6::Svg Qt6::Network)
    target_compile_definitions(stsync_sync_preflight_window_tests PRIVATE STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}")
    set_target_properties(stsync_sync_preflight_window_tests PROPERTIES CXX_STANDARD 20 AUTOMOC ON AUTORCC ON)
endif()

# Per-user process arbitration and tray/explicit-exit presentation, all isolated.
if(STSYNC_BUILD_TESTS)
    add_executable(stsync_desktop_lifecycle_tests
        src/app/single_instance.cpp src/app/single_instance.hpp
        src/app/desktop_lifecycle.cpp src/app/desktop_lifecycle.hpp
        ${STSYNC_APPLICATION_ICON_RESOURCES}
        tests/desktop_lifecycle_tests.cpp)
    target_include_directories(stsync_desktop_lifecycle_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_desktop_lifecycle_tests PRIVATE Qt6::Widgets Qt6::Network)
    set_target_properties(stsync_desktop_lifecycle_tests PROPERTIES AUTOMOC ON)
    add_test(NAME desktop_lifecycle COMMAND stsync_desktop_lifecycle_tests)
    add_test(NAME desktop_single_instance_ipc COMMAND stsync_desktop_lifecycle_tests --ipc-only)
    set_tests_properties(desktop_lifecycle desktop_single_instance_ipc PROPERTIES
        TIMEOUT 45 LABELS desktop ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    set_tests_properties(desktop_single_instance_ipc PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(STSYNC_BUILD_TESTS)
    set(desktop_shutdown_sources ${STSYNC_DESKTOP_SOURCES})
    list(REMOVE_ITEM desktop_shutdown_sources src/main.cpp)
    add_executable(stsync_desktop_shutdown_window_tests
        ${desktop_shutdown_sources} tests/desktop_shutdown_window_tests.cpp)
    target_include_directories(stsync_desktop_shutdown_window_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_desktop_shutdown_window_tests PRIVATE
        stsync_desktop_support Qt6::Widgets Qt6::Svg Qt6::Network)
    target_compile_definitions(stsync_desktop_shutdown_window_tests PRIVATE STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}-shutdown-test")
    set_target_properties(stsync_desktop_shutdown_window_tests PROPERTIES AUTOMOC ON)
    add_test(NAME desktop_shutdown_window COMMAND stsync_desktop_shutdown_window_tests)
    set_tests_properties(desktop_shutdown_window PROPERTIES TIMEOUT 60 LABELS desktop
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(STSYNC_BUILD_TESTS)
    set(connection_coordinator_sources ${STSYNC_DESKTOP_SOURCES})
    list(REMOVE_ITEM connection_coordinator_sources src/main.cpp)
    add_executable(stsync_native_connection_coordinator_tests
        ${connection_coordinator_sources} tests/native_connection_coordinator_tests.cpp)
    target_include_directories(stsync_native_connection_coordinator_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_native_connection_coordinator_tests PRIVATE
        stsync_desktop_support Qt6::Widgets Qt6::Svg Qt6::Network)
    target_compile_definitions(stsync_native_connection_coordinator_tests PRIVATE STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}-connection-test")
    set_target_properties(stsync_native_connection_coordinator_tests PROPERTIES AUTOMOC ON)
    add_test(NAME desktop_connection_coordinator COMMAND stsync_native_connection_coordinator_tests)
    set_tests_properties(desktop_connection_coordinator PROPERTIES TIMEOUT 60 LABELS desktop
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

if(STSYNC_BUILD_TESTS)
    add_executable(stsync_native_store_tests tests/native_store_tests.cpp)
    target_include_directories(stsync_native_store_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_native_store_tests PRIVATE stsync_desktop_test_support Qt6::Core)
    add_test(NAME desktop_native_stores COMMAND stsync_native_store_tests)
    set_tests_properties(desktop_native_stores PROPERTIES TIMEOUT 90 LABELS desktop)
endif()

# Profile activation exercises the actual window and production support library.
# Every profile, peer and runtime location is temporary; offline policy is enabled.
if(STSYNC_BUILD_TESTS)
    set(profile_activation_window_sources ${STSYNC_DESKTOP_SOURCES})
    list(REMOVE_ITEM profile_activation_window_sources src/main.cpp)
    add_executable(stsync_profile_activation_window_tests
        ${profile_activation_window_sources} tests/profile_activation_window_tests.cpp)
    target_include_directories(stsync_profile_activation_window_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_profile_activation_window_tests PRIVATE
        stsync_desktop_support Qt6::Widgets Qt6::Svg Qt6::Network)
    target_compile_definitions(stsync_profile_activation_window_tests PRIVATE STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}-activation-test")
    set_target_properties(stsync_profile_activation_window_tests PROPERTIES AUTOMOC ON CXX_STANDARD 20)
    add_test(NAME desktop_profile_activation_window COMMAND stsync_profile_activation_window_tests)
    set_tests_properties(desktop_profile_activation_window PROPERTIES TIMEOUT 90 LABELS desktop
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# Native Darwin ownership and shutdown acceptance cannot be simulated offscreen
# on another OS. These entries run only with an actual Apple toolchain/host.
if(STSYNC_BUILD_TESTS AND APPLE)
    add_test(NAME desktop_macos_process_lifecycle
        COMMAND stsync_desktop_tests macos_process_)
    set_tests_properties(desktop_macos_process_lifecycle PROPERTIES TIMEOUT 75 LABELS desktop)
    add_test(NAME desktop_macos_owned_runner_exit
        COMMAND stsync_desktop_shutdown_window_tests --macos-owned-runner-exit)
    set_tests_properties(desktop_macos_owned_runner_exit PROPERTIES TIMEOUT 30 LABELS desktop)
endif()

# Real SyncPage batch path with generated files only; no peer or user data.
if(STSYNC_BUILD_TESTS)
    set(sync_batch_window_sources ${STSYNC_DESKTOP_SOURCES})
    list(REMOVE_ITEM sync_batch_window_sources src/main.cpp)
    add_executable(stsync_sync_batch_window_tests EXCLUDE_FROM_ALL
        ${sync_batch_window_sources} tests/sync_batch_window_tests.cpp)
    target_include_directories(stsync_sync_batch_window_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(stsync_sync_batch_window_tests PRIVATE
        stsync_desktop_support Qt6::Widgets Qt6::Svg Qt6::Network)
    target_compile_definitions(stsync_sync_batch_window_tests PRIVATE STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}")
    set_target_properties(stsync_sync_batch_window_tests PROPERTIES CXX_STANDARD 20 AUTOMOC ON)
endif()

if(STSYNC_BUILD_TESTS)
    add_executable(stsync_sync_batch_controller_tests EXCLUDE_FROM_ALL
        tests/sync_controller_tests.cpp tests/desktop_test_main.cpp)
    target_include_directories(stsync_sync_batch_controller_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_sync_batch_controller_tests PRIVATE stsync_desktop_support Qt6::Core)
    set_target_properties(stsync_sync_batch_controller_tests PROPERTIES CXX_STANDARD 20)
endif()

# Synthetic scan progress and event-queue regression; all files are temporary.
if(STSYNC_BUILD_TESTS)
    add_executable(stsync_sync_preview_progress_tests
        tests/sync_preview_progress_tests.cpp tests/desktop_test_main.cpp)
    target_include_directories(stsync_sync_preview_progress_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_SOURCE_DIR}/tests/unit")
    target_link_libraries(stsync_sync_preview_progress_tests PRIVATE stsync_desktop_support Qt6::Core)
    set_target_properties(stsync_sync_preview_progress_tests PROPERTIES CXX_STANDARD 20)
    add_test(NAME desktop_sync_preview_progress COMMAND stsync_sync_preview_progress_tests)
    set_tests_properties(desktop_sync_preview_progress PROPERTIES TIMEOUT 90 LABELS desktop)
endif()




if(TARGET stsync_owned_helper_diagnostic AND TARGET stsync_desktop)
    add_dependencies(stsync_desktop stsync_owned_helper_diagnostic)
endif()
