#pragma once

#include <cstdint>
#include <string>

#include "stsync/core/content.hpp"

namespace stsync::core {

enum class SyncAction : std::uint8_t {
    kNone = 0,
    kConfirmIdentical,
    kConfirmDeletion,
    kCopyLocalToRemote,
    kCopyRemoteToLocal,
    kPropagateDeleteToRemote,  // the local end still has content, the remote end deleted it
    kPropagateDeleteToLocal,
    kConflictContent,
    kConflictSameName,
    kConflictDeleteModify,
};

// Direction of the effect, not of the request. kToRemote means the remote end
// is the one that changes (a push or a remote-side delete).
enum class SyncDirection : std::uint8_t {
    kNone = 0,
    kToRemote,
    kToLocal,
    kBoth,
};

enum class ChangeKind : std::uint8_t {
    kUnknown = 0,
    kUnchanged,
    kAdded,
    kModified,
    kDeleted,
};

struct JudgeOptions {
    // Set when the content type has a verified merge capability. Without it,
    // differing edits stay per-item decisions.
    bool has_merge_capability{false};
    // Keep a duplicate instead of overwriting when both ends added the same
    // position with different content.
    bool allow_same_name_keep_both{true};
};

// Baseline is the last confirmed common history. Local and remote are what the
// mapping currently observes. Missing state without history is never a delete.
struct ItemStates {
    std::string path;
    EntrySnapshot baseline{};
    EntrySnapshot local{};
    EntrySnapshot remote{};
};

struct Judgement {
    SyncAction action{SyncAction::kNone};
    SyncDirection direction{SyncDirection::kNone};
    ChangeKind local_change{ChangeKind::kUnknown};
    ChangeKind remote_change{ChangeKind::kUnknown};
    std::string reason_code;
    bool requires_decision{false};
    bool merge_available{false};
    bool retains_both_copies{false};
};

ChangeKind change_from(const EntrySnapshot& baseline, const EntrySnapshot& current);

Judgement judge_item(const ItemStates& states, const JudgeOptions& options = {});

const char* to_string(SyncAction action);
const char* to_string(SyncDirection direction);
const char* to_string(ChangeKind change);

}  // namespace stsync::core