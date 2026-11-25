#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace stsync::protocol {

// Fixed at S0. Byte layout, field types and limits below are the values that
// both the C++ and the Kotlin side must implement.
inline constexpr std::uint16_t kProtocolMajor = 1;
inline constexpr std::uint16_t kProtocolMinor = 0;
inline constexpr std::uint16_t kHeaderVersion = 1;
inline constexpr std::size_t kHeaderSize = 32;

inline constexpr std::size_t kMaxControlPayload = 256 * 1024;      // 256 KiB
inline constexpr std::size_t kMaxFileChunkPayload = 1024 * 1024;   // 1 MiB
inline constexpr std::size_t kMaxManifestEntriesPerMessage = 512;
inline constexpr std::size_t kMaxPathBytes = 4096;
inline constexpr std::size_t kMaxJsonDepth = 32;
inline constexpr std::size_t kMaxJsonStringBytes = 64 * 1024;
inline constexpr std::uint32_t kMaxConcurrentStreams = 4;
inline constexpr std::uint64_t kMaxInflightBytes = 4ull * 1024 * 1024;

// Waiting conditions are declared, not implied by wall-clock guesses.
inline constexpr std::uint32_t kAckTimeoutMs = 15000;
inline constexpr std::uint32_t kInactivityTimeoutMs = 60000;

// 64-bit values (offsets, lengths, sizes, timestamps) are carried as decimal
// strings in JSON so no JSON number implementation can lose precision. They
// are plain big-endian integers inside the binary header.
enum class MessageType : std::uint16_t {
    kInvalid = 0,
    kHello = 1,
    kHelloAck = 2,
    kPairRequest = 3,
    kPairConfirm = 4,
    kCapabilityReport = 5,
    kManifestRequest = 6,
    kManifestResponse = 7,
    kFileRequest = 8,
    kFileChunk = 9,
    kFileEnd = 10,
    kTaskSubmit = 11,
    kTaskStatus = 12,
    kTaskResult = 13,
    kTaskCancel = 14,
    kError = 15,
    kPing = 16,
    kPong = 17,
    kSessionClose = 18,
    kSaveRequest = 19,
    kSaveReport = 20,
};

enum class MessageFlag : std::uint16_t {
    kNone = 0,
    kResponse = 1u << 0,
    kFinal = 1u << 1,
    kMore = 1u << 2,
    kControlJson = 1u << 3,
    kBinaryPayload = 1u << 4,
};

constexpr MessageFlag operator|(MessageFlag left, MessageFlag right) {
    return static_cast<MessageFlag>(static_cast<std::uint16_t>(left) |
                                    static_cast<std::uint16_t>(right));
}

constexpr bool has_flag(MessageFlag value, MessageFlag flag) {
    return (static_cast<std::uint16_t>(value) & static_cast<std::uint16_t>(flag)) != 0;
}

// Only these flags are defined in version 1; any other bit is a protocol error.
inline constexpr std::uint16_t kKnownFlagMask = 0x001F;

enum class TaskState : std::uint8_t {
    kWaitingCondition = 1,
    kPreview = 2,
    kPreTransfer = 3,
    kWaitingSave = 4,
    kPausingService = 5,
    kDeploying = 6,
    kVerifying = 7,
    kResumingService = 8,
    kCompleted = 9,
    kCancelled = 10,
    kFailed = 11,
    kNeedsRecovery = 12,
};

enum class InstanceState : std::uint8_t {
    kUnconfigured = 1,
    kPreparing = 2,
    kStopped = 3,
    kStarting = 4,
    kRunning = 5,
    kMaintenancePaused = 6,
    kStopping = 7,
    kFaulted = 8,
    kHostUnavailable = 9,
};

enum class ErrorCategory : std::uint16_t {
    kInvalidFrame = 1,
    kUnsupportedVersion = 2,
    kUnsupportedCapability = 3,
    kAuthenticationFailed = 4,
    kAuthorizationDenied = 5,
    kPairingRequired = 6,
    kTaskConflict = 7,
    kTaskNotFound = 8,
    kStaleGeneration = 9,
    kPathRejected = 10,
    kQuotaExceeded = 11,
    kStorageUnavailable = 12,
    kContentMismatch = 13,
    kSaveRequired = 14,
    kServiceBusy = 15,
    kTransferInterrupted = 16,
    kNotImplemented = 17,
    kInternalError = 18,
};

struct ErrorInfo {
    ErrorCategory category{ErrorCategory::kInternalError};
    std::string_view name;
    bool retryable{false};
    bool operator_available{true};  // false means the operation cannot proceed at all
};

const ErrorInfo* find_error_info(ErrorCategory category);
const ErrorInfo* error_table(std::size_t& count);
const char* to_string(MessageType type);
const char* to_string(TaskState state);
const char* to_string(InstanceState state);
const char* to_string(ErrorCategory category);

// Capability names fixed at S0. Unknown required capability keeps the matching
// operation unavailable instead of silently degrading.
namespace capability {
inline constexpr std::string_view kPairedWhole = "sync.paired.whole.v1";
inline constexpr std::string_view kPairedSyncApplyV1 = "sync.paired.apply.v1";
inline constexpr std::string_view kInstanceBootstrapScope = "instance.bootstrap.scope.v1";
inline constexpr std::string_view kInstanceBootstrapV2 = "instance.bootstrap.v2";
inline constexpr std::string_view kInstanceBootstrap = "instance.bootstrap.v1";
inline constexpr std::string_view kIdentityCompare = "identity.compare.v1";
inline constexpr std::string_view kFileReadManifest = "file.read.manifest";
inline constexpr std::string_view kFileReadContent = "file.read.content";
inline constexpr std::string_view kFileReceiveStage = "file.receive.stage";
inline constexpr std::string_view kTaskQuery = "task.query";  // §14: query the peer's task records
inline constexpr std::string_view kContentDeploy = "content.deploy";
inline constexpr std::string_view kRunManage = "run.manage";
inline constexpr std::string_view kSaveCoordinate = "save.coordinate";
inline constexpr std::string_view kVersionDeploy = "version.deploy";
inline constexpr std::string_view kLinkMaterial = "link.material";
inline constexpr std::string_view kPluginCoverage = "plugin.coverage";
inline constexpr std::string_view kPrivilegeHelper = "privilege.helper";
inline constexpr std::string_view kProtocolNative = "protocol.native";
}  // namespace capability

std::size_t known_capability_count();
std::string_view known_capability(std::size_t index);
bool is_known_capability(std::string_view name);

}  // namespace stsync::protocol
