#pragma once

#include <optional>
#include <string>

#include "stsync/protocol/messages.hpp"

namespace stsync::protocol {

inline constexpr std::uint64_t kPairedSyncMaxFileBytes = 8ULL * 1024 * 1024 * 1024;

enum class PairedSyncOp { kDescribe, kStage, kApply, kQuery, kReceipt };
enum class PairedSyncStatus { kNone, kReady, kStaged, kApplied, kMissing, kBlocked, kInterrupted };

struct PairedSyncContent {
    std::uint64_t size{0};
    std::string digest;
    bool operator==(const PairedSyncContent&) const = default;
};

struct PairedSyncBinding {
    std::string operation_id;
    std::string job_id;
    std::uint64_t generation{0};
    std::string mapping_id;
    std::string source_root_id;
    std::string target_mapping_id;
    std::string target_root_id;
    std::string path;
    // Missing means the target must be absent; deletion is not a v1 operation.
    std::optional<PairedSyncContent> expected_target;
    std::optional<PairedSyncContent> content;
    bool operator==(const PairedSyncBinding&) const = default;
};

struct PairedSyncMessage {
    ControlEnvelope envelope;
    PairedSyncOp op{PairedSyncOp::kDescribe};
    PairedSyncOp request_op{PairedSyncOp::kDescribe};  // receipt only
    PairedSyncBinding binding;
    PairedSyncStatus status{PairedSyncStatus::kNone};
    std::string reason;  // machine-readable bounded token; never raw filesystem details
};

// A nested paired_sync extension to task_status (request) or task_result (receipt).
// The caller owns authenticated peer, bilateral capability, session and scope checks.
bool validate_paired_sync(const PairedSyncMessage& message);
JsonValue paired_sync_to_json(const PairedSyncMessage& message);
bool paired_sync_from_json(const JsonValue& value, MessageType frame, PairedSyncMessage& message);

// Proof from the negotiated destination, not a receipt for a transport-stage file.
// Matching the operation is necessary but does not prove source-side equality.
bool paired_sync_receipt_matches(const PairedSyncMessage& request,
                                 const PairedSyncMessage& receipt);

}  // namespace stsync::protocol
