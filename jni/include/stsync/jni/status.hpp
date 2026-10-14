#pragma once

// Unified status codes for the JNI bridge.
//
// Every native entry point returns either the requested value or a failure
// marker (null reference, 0, -1) together with a thread-local error record.
// No C++ exception is allowed to cross the boundary, and the protocol error
// category carried next to the status code keeps the wire-level reason
// available to the Kotlin side.

#include <cstdint>
#include <string_view>

namespace stsync::jni {

enum class BridgeStatus : std::int32_t {
    kOk = 0,
    kNullArgument = 1,       // a required reference argument was null
    kInvalidArgument = 2,    // an argument is outside its documented domain
    kInvalidUtf8 = 3,        // a string is not well-formed UTF-8 / has unpaired surrogates
    kOutOfMemory = 4,        // native or JNI allocation failed
    kJniFailure = 5,         // a JNI call failed for a reason other than allocation
    kFrameRejected = 6,      // the frame header or payload was rejected
    kJsonRejected = 7,       // the JSON text did not parse under the fixed limits
    kMessageRejected = 8,    // the JSON parsed but is not a valid control message
    kInternalError = 9,      // unexpected native failure
};

constexpr const char* to_string(BridgeStatus status) {
    switch (status) {
        case BridgeStatus::kOk:
            return "ok";
        case BridgeStatus::kNullArgument:
            return "null_argument";
        case BridgeStatus::kInvalidArgument:
            return "invalid_argument";
        case BridgeStatus::kInvalidUtf8:
            return "invalid_utf8";
        case BridgeStatus::kOutOfMemory:
            return "out_of_memory";
        case BridgeStatus::kJniFailure:
            return "jni_failure";
        case BridgeStatus::kFrameRejected:
            return "frame_rejected";
        case BridgeStatus::kJsonRejected:
            return "json_rejected";
        case BridgeStatus::kMessageRejected:
            return "message_rejected";
        case BridgeStatus::kInternalError:
            return "internal_error";
    }
    return "unknown";
}

// Human-readable legend for the error record. Kept short on purpose: the value
// is surfaced to logs and to the Kotlin error type.
struct BridgeErrorView {
    BridgeStatus status{BridgeStatus::kOk};
    std::string_view status_name{"ok"};
    std::string_view detail{};
};

}  // namespace stsync::jni