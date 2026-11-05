# Never included unless the parent explicitly opts into experimental tests.
if(NOT STSYNC_BUILD_TESTS OR NOT STSYNC_BUILD_RECOVERY_PROTOTYPE_TESTS)
    message(FATAL_ERROR "Recovery prototype is only available in explicitly enabled test builds")
endif()
set(desktop_root "${CMAKE_CURRENT_SOURCE_DIR}/../..")
get_filename_component(desktop_root "${desktop_root}" ABSOLUTE)
set(stage "${CMAKE_CURRENT_BINARY_DIR}/source")
# A full private source tree avoids quoted includes accidentally selecting a
# baseline sibling header when the corresponding implementation is experimental.
file(GLOB_RECURSE baseline_files CONFIGURE_DEPENDS "${desktop_root}/src/*")
file(GLOB baseline_tests CONFIGURE_DEPENDS "${desktop_root}/tests/*.cpp" "${desktop_root}/tests/*.hpp")
file(GLOB_RECURSE overlay_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/overlay/*")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${baseline_files} ${baseline_tests} ${overlay_files})
file(REMOVE_RECURSE "${stage}")
file(MAKE_DIRECTORY "${stage}/src" "${stage}/tests")
file(COPY "${desktop_root}/src/" DESTINATION "${stage}/src")
file(COPY ${baseline_tests} DESTINATION "${stage}/tests")
# COPY may skip an overlay when its timestamp matches the baseline to the
# second. Force every override; correctness cannot depend on source mtimes.
foreach(overlay IN LISTS overlay_files)
    file(RELATIVE_PATH relative "${CMAKE_CURRENT_SOURCE_DIR}/overlay" "${overlay}")
    get_filename_component(parent "${stage}/${relative}" DIRECTORY)
    file(MAKE_DIRECTORY "${parent}")
    file(COPY_FILE "${overlay}" "${stage}/${relative}")
endforeach()
# Copies preserve old mtimes. Force rebuild after removing an overlay, too.
file(GLOB_RECURSE staged_files "${stage}/*")
file(TOUCH ${staged_files})

function(prototype_sources output)
    set(mapped)
    foreach(source IN LISTS ARGN)
        if(IS_ABSOLUTE "${source}" OR NOT EXISTS "${stage}/${source}")
            message(FATAL_ERROR "Unexpected recovery prototype source: ${source}")
        endif()
        list(APPEND mapped "${stage}/${source}")
    endforeach()
    set(${output} "${mapped}" PARENT_SCOPE)
endfunction()

# The experimental ABI must never mix with baseline, even when both use the
# same bootstrap production/fixture mode. These are link-interface checks only;
# default OFF never even executes this block or alters production definitions.
foreach(target stsync_desktop_support stsync_desktop_test_support)
    set_property(TARGET ${target} PROPERTY INTERFACE_STSYNC_RECOVERY_PROTOTYPE_BUILD FALSE)
    set_property(TARGET ${target} APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_RECOVERY_PROTOTYPE_BUILD)
endforeach()
prototype_sources(support_sources ${STSYNC_DESKTOP_ENGINE_SOURCES} ${STSYNC_DESKTOP_RUNTIME_SOURCES})
function(configure_prototype_support target fixture)
    add_library(${target} STATIC EXCLUDE_FROM_ALL ${support_sources})
    target_include_directories(${target} PUBLIC "${stage}/src")
    target_link_libraries(${target} PUBLIC stsync::core stsync::protocol stsync::material Qt6::Core Qt6::Network Qt6::Gui)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(${target} PUBLIC STSYNC_RECOVERY_PROTOTYPE_BUILD=1)
    if(fixture)
        target_compile_definitions(${target} PUBLIC STSYNC_BOOTSTRAP_TEST_BUILD=1)
    else()
        target_compile_definitions(${target} PUBLIC STSYNC_BOOTSTRAP_PRODUCTION_BUILD=1)
    endif()
    set_property(TARGET ${target} PROPERTY INTERFACE_STSYNC_FIXTURE_COPY_BUILD ${fixture})
    set_property(TARGET ${target} PROPERTY INTERFACE_STSYNC_RECOVERY_PROTOTYPE_BUILD TRUE)
    set_property(TARGET ${target} APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL STSYNC_FIXTURE_COPY_BUILD STSYNC_RECOVERY_PROTOTYPE_BUILD)
    if(WIN32)
        target_link_libraries(${target} PRIVATE Crypt32 Ncrypt)
    endif()
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON AUTOMOC ON)
endfunction()
configure_prototype_support(stsync_recovery_prototype_support FALSE)
configure_prototype_support(stsync_recovery_prototype_test_support TRUE)

function(configure_prototype_window target)
    target_include_directories(${target} PRIVATE "${stage}/src" "${stage}/tests")
    target_link_libraries(${target} PRIVATE stsync_recovery_prototype_support Qt6::Widgets Qt6::Svg Qt6::Network stsync::core)
    target_compile_definitions(${target} PRIVATE STSYNC_DESKTOP_VERSION="${PROJECT_VERSION}-recovery-prototype")
    set_target_properties(${target} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON AUTOMOC ON AUTORCC ON)
endfunction()
prototype_sources(ui_sources ${STSYNC_DESKTOP_SOURCES})
add_executable(stsync_recovery_prototype_ui EXCLUDE_FROM_ALL ${ui_sources})
configure_prototype_window(stsync_recovery_prototype_ui)
list(REMOVE_ITEM ui_sources "${stage}/src/main.cpp")
add_executable(stsync_recovery_prototype_window_tests EXCLUDE_FROM_ALL ${ui_sources} "${stage}/tests/recovery_window_tests.cpp")
configure_prototype_window(stsync_recovery_prototype_window_tests)
get_target_property(baseline_runtime_tests stsync_desktop_tests SOURCES)
prototype_sources(runtime_sources ${baseline_runtime_tests})
add_executable(stsync_recovery_prototype_runtime_tests EXCLUDE_FROM_ALL ${runtime_sources})
target_include_directories(stsync_recovery_prototype_runtime_tests PRIVATE "${stage}/src" "${stage}/tests" "${CMAKE_SOURCE_DIR}/tests/unit")
target_link_libraries(stsync_recovery_prototype_runtime_tests PRIVATE stsync_recovery_prototype_test_support Qt6::Core Qt6::Network)
target_compile_definitions(stsync_recovery_prototype_runtime_tests PRIVATE STSYNC_INSTALL_RECOVERY_TESTS STSYNC_DESKTOP_TEST_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/tmp")
set_target_properties(stsync_recovery_prototype_runtime_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON AUTOMOC ON)

add_test(NAME recovery_prototype_window COMMAND stsync_recovery_prototype_window_tests)
set_tests_properties(recovery_prototype_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180 LABELS "experimental;recovery-prototype")
# Never install or attach these executables/libraries to a production target.

add_custom_target(stsync_recovery_prototype_tests DEPENDS stsync_recovery_prototype_window_tests stsync_recovery_prototype_runtime_tests stsync_recovery_prototype_ui)

foreach(case IN ITEMS
    recovery_barrier_preserves_active_writer_ownership
    recovery_job_fault_and_stale_completion_remain_closed
    recovery_slow_job_keeps_event_loop_and_cancel_barrier
    recovery_run_store_strictly_reports_invalid_sources
    recovery_sync_controller_destruction_releases_writer
    recovery_run_store_rejects_structural_corruption_and_distinguishes_install_journal
    recovery_stop_does_not_erase_unknown_run_history
    recovery_clear_record_preserves_launch_history_and_rejects_corruption
    recovery_process_accepts_consistent_stopped_receipt_without_mutating_it
    recovery_process_rejects_stale_or_inconsistent_intent_and_generation
    recovery_process_rejects_missing_identity_and_noncanonical_stop_time
    recovery_process_strict_probe_keeps_incomplete_and_unsupported_identity_unknown
    recovery_process_strict_probe_reads_host_and_detects_reused_identity
    recovery_process_strict_probe_only_proves_missing_pid_when_os_confirms
)
    add_test(NAME prototype_${case} COMMAND stsync_recovery_prototype_runtime_tests ${case})
    set_tests_properties(prototype_${case} PROPERTIES TIMEOUT 30 LABELS "experimental;recovery-prototype")
endforeach()
