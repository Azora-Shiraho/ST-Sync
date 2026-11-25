add_library(stsync_material STATIC
    src/group_bundle.cpp
    src/paired_account_path.cpp
    src/paired_group.cpp
    src/paired_inventory.cpp
    src/paired_native_inventory.cpp
    src/paired_preferences.cpp
    src/settings_merge.cpp)

add_library(stsync::material ALIAS stsync_material)

target_include_directories(stsync_material
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

target_link_libraries(stsync_material PUBLIC stsync::protocol)

set_target_properties(stsync_material PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)
