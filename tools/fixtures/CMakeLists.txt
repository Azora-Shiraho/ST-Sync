add_executable(stsync_emit_protocol_fixtures emit_protocol_fixtures.cpp)
target_link_libraries(stsync_emit_protocol_fixtures PRIVATE stsync::protocol)
set_target_properties(stsync_emit_protocol_fixtures PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON)