#include "stsync/protocol/limits.hpp"

#include <array>

namespace stsync::protocol {
namespace {

constexpr std::array<ErrorInfo, 18> kErrorTable{{
    {ErrorCategory::kInvalidFrame, "invalid_frame", false, false},
    {ErrorCategory::kUnsupportedVersion, "unsupported_version", false, false},
    {ErrorCategory::kUnsupportedCapability, "unsupported_capability", false, false},
    {ErrorCategory::kAuthenticationFailed, "authentication_failed", true, false},
    {ErrorCategory::kAuthorizationDenied, "authorization_denied", false, false},
    {ErrorCategory::kPairingRequired, "pairing_required", true, false},
    {ErrorCategory::kTaskConflict, "task_conflict", true, true},
    {ErrorCategory::kTaskNotFound, "task_not_found", false, true},
    {ErrorCategory::kStaleGeneration, "stale_generation", false, true},
    {ErrorCategory::kPathRejected, "path_rejected", false, true},
    {ErrorCategory::kQuotaExceeded, "quota_exceeded", true, false},
    {ErrorCategory::kStorageUnavailable, "storage_unavailable", true, false},
    {ErrorCategory::kContentMismatch, "content_mismatch", true, true},
    {ErrorCategory::kSaveRequired, "save_required", true, false},
    {ErrorCategory::kServiceBusy, "service_busy", true, false},
    {ErrorCategory::kTransferInterrupted, "transfer_interrupted", true, true},
    {ErrorCategory::kNotImplemented, "not_implemented", false, false},
    {ErrorCategory::kInternalError, "internal_error", true, true},
}};

constexpr std::array<std::string_view, 17> kCapabilities{{
    capability::kInstanceBootstrap,
    capability::kInstanceBootstrapV2,
    capability::kIdentityCompare,
    capability::kFileReadManifest,
    capability::kFileReadContent,
    capability::kFileReceiveStage,
    capability::kTaskQuery,
    capability::kContentDeploy,
    capability::kRunManage,
    capability::kSaveCoordinate,
    capability::kVersionDeploy,
    capability::kLinkMaterial,
    capability::kPluginCoverage,
    capability::kPrivilegeHelper,
    capability::kProtocolNative,
    capability::kPairedSyncApplyV1,
    capability::kPairedWhole,
}};

}  // namespace

const ErrorInfo* error_table(std::size_t& count) {
    count = kErrorTable.size();
    return kErrorTable.data();
}

const ErrorInfo* find_error_info(ErrorCategory category) {
    for (const ErrorInfo& info : kErrorTable) {
        if (info.category == category) {
            return &info;
        }
    }
    return nullptr;
}

std::size_t known_capability_count() {
    return kCapabilities.size();
}

std::string_view known_capability(std::size_t index) {
    return index < kCapabilities.size() ? kCapabilities[index] : std::string_view{};
}

bool is_known_capability(std::string_view name) {
    for (const std::string_view candidate : kCapabilities) {
        if (candidate == name) {
            return true;
        }
    }
    return false;
}

const char* to_string(MessageType type) {
    switch (type) {
        case MessageType::kInvalid:
            return "invalid";
        case MessageType::kHello:
            return "hello";
        case MessageType::kHelloAck:
            return "hello_ack";
        case MessageType::kPairRequest:
            return "pair_request";
        case MessageType::kPairConfirm:
            return "pair_confirm";
        case MessageType::kCapabilityReport:
            return "capability_report";
        case MessageType::kManifestRequest:
            return "manifest_request";
        case MessageType::kManifestResponse:
            return "manifest_response";
        case MessageType::kFileRequest:
            return "file_request";
        case MessageType::kFileChunk:
            return "file_chunk";
        case MessageType::kFileEnd:
            return "file_end";
        case MessageType::kTaskSubmit:
            return "task_submit";
        case MessageType::kTaskStatus:
            return "task_status";
        case MessageType::kTaskResult:
            return "task_result";
        case MessageType::kTaskCancel:
            return "task_cancel";
        case MessageType::kError:
            return "error";
        case MessageType::kPing:
            return "ping";
        case MessageType::kPong:
            return "pong";
        case MessageType::kSessionClose:
            return "session_close";
        case MessageType::kSaveRequest:
            return "save_request";
        case MessageType::kSaveReport:
            return "save_report";
    }
    return "unknown";
}

const char* to_string(TaskState state) {
    switch (state) {
        case TaskState::kWaitingCondition:
            return "waiting_condition";
        case TaskState::kPreview:
            return "preview";
        case TaskState::kPreTransfer:
            return "pre_transfer";
        case TaskState::kWaitingSave:
            return "waiting_save";
        case TaskState::kPausingService:
            return "pausing_service";
        case TaskState::kDeploying:
            return "deploying";
        case TaskState::kVerifying:
            return "verifying";
        case TaskState::kResumingService:
            return "resuming_service";
        case TaskState::kCompleted:
            return "completed";
        case TaskState::kCancelled:
            return "cancelled";
        case TaskState::kFailed:
            return "failed";
        case TaskState::kNeedsRecovery:
            return "needs_recovery";
    }
    return "unknown";
}

const char* to_string(InstanceState state) {
    switch (state) {
        case InstanceState::kUnconfigured:
            return "unconfigured";
        case InstanceState::kPreparing:
            return "preparing";
        case InstanceState::kStopped:
            return "stopped";
        case InstanceState::kStarting:
            return "starting";
        case InstanceState::kRunning:
            return "running";
        case InstanceState::kMaintenancePaused:
            return "maintenance_paused";
        case InstanceState::kStopping:
            return "stopping";
        case InstanceState::kFaulted:
            return "faulted";
        case InstanceState::kHostUnavailable:
            return "host_unavailable";
    }
    return "unknown";
}

const char* to_string(ErrorCategory category) {
    const ErrorInfo* info = find_error_info(category);
    return info == nullptr ? "unknown" : info->name.data();
}

}  // namespace stsync::protocol
