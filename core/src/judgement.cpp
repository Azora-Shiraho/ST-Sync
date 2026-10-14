#include "stsync/core/judgement.hpp"

namespace stsync::core {
namespace {

bool changed_against_baseline(ChangeKind kind) {
    return kind == ChangeKind::kAdded || kind == ChangeKind::kModified;
}

Judgement conflict(SyncAction action, std::string reason, const ItemStates& states,
                   const JudgeOptions& options) {
    Judgement judgement;
    judgement.action = action;
    judgement.direction = SyncDirection::kNone;
    judgement.local_change = change_from(states.baseline, states.local);
    judgement.remote_change = change_from(states.baseline, states.remote);
    judgement.reason_code = std::move(reason);
    judgement.requires_decision = true;
    judgement.merge_available = options.has_merge_capability;
    judgement.retains_both_copies = options.allow_same_name_keep_both;
    return judgement;
}

Judgement resolved(SyncAction action, SyncDirection direction, std::string reason,
                   const ItemStates& states) {
    Judgement judgement;
    judgement.action = action;
    judgement.direction = direction;
    judgement.local_change = change_from(states.baseline, states.local);
    judgement.remote_change = change_from(states.baseline, states.remote);
    judgement.reason_code = std::move(reason);
    return judgement;
}

}  // namespace

ChangeKind change_from(const EntrySnapshot& baseline, const EntrySnapshot& current) {
    switch (baseline.state) {
        case EntryState::kUnknown:
            // A missing item cannot prove a delete without trusted history.
            return current.is_present() ? ChangeKind::kAdded : ChangeKind::kUnknown;
        case EntryState::kDeleted:
            return current.is_present() ? ChangeKind::kAdded : ChangeKind::kUnchanged;
        case EntryState::kPresent:
            break;
    }

    if (!current.is_present()) {
        return ChangeKind::kDeleted;
    }
    if (same_observed_content(baseline, current)) {
        return ChangeKind::kUnchanged;
    }
    return ChangeKind::kModified;
}

Judgement judge_item(const ItemStates& states, const JudgeOptions& options) {
    const bool local_present = states.local.is_present();
    const bool remote_present = states.remote.is_present();
    const bool trusted_history = states.baseline.state != EntryState::kUnknown;

    if (local_present && remote_present) {
        if (same_observed_content(states.local, states.remote)) {
            return resolved(SyncAction::kConfirmIdentical, SyncDirection::kNone, "identical_content", states);
        }

        const ChangeKind local_change = change_from(states.baseline, states.local);
        const ChangeKind remote_change = change_from(states.baseline, states.remote);
        const bool local_changed = changed_against_baseline(local_change);
        const bool remote_changed = changed_against_baseline(remote_change);

        if (!trusted_history) {
            // Both ends added the same mapped position with different content.
            return conflict(SyncAction::kConflictSameName, "same_name_added_twice", states, options);
        }

        if (local_changed && !remote_changed) {
            return resolved(SyncAction::kCopyLocalToRemote, SyncDirection::kToRemote, "local_modified", states);
        }
        if (remote_changed && !local_changed) {
            return resolved(SyncAction::kCopyRemoteToLocal, SyncDirection::kToLocal, "remote_modified", states);
        }
        if (local_changed && remote_changed) {
            // merge_available is reported so the preview can offer the verified
            // merge path; without a verified merge this stays a per-item choice.
            return conflict(SyncAction::kConflictContent, "content_conflict", states, options);
        }

        // Both ends match the baseline yet disagree, which means the baseline
        // content identity is not usable for this entry.
        return conflict(SyncAction::kConflictContent, "divergent_unknown_content", states, options);
    }

    if (local_present != remote_present) {
        if (trusted_history && states.baseline.state == EntryState::kPresent) {
            // One end deleted relative to the baseline.
            if (local_present) {
                const ChangeKind local_change = change_from(states.baseline, states.local);
                if (local_change == ChangeKind::kModified) {
                    return conflict(SyncAction::kConflictDeleteModify, "delete_vs_modify", states, options);
                }
                return resolved(SyncAction::kPropagateDeleteToLocal, SyncDirection::kToLocal,
                                "remote_deleted_local_unchanged", states);
            }
            const ChangeKind remote_change = change_from(states.baseline, states.remote);
            if (remote_change == ChangeKind::kModified) {
                return conflict(SyncAction::kConflictDeleteModify, "delete_vs_modify", states, options);
            }
            return resolved(SyncAction::kPropagateDeleteToRemote, SyncDirection::kToRemote,
                            "local_deleted_remote_unchanged", states);
        }

        // No trusted history: the present side is a unique item to copy over.
        if (local_present) {
            return resolved(SyncAction::kCopyLocalToRemote, SyncDirection::kToRemote,
                            trusted_history ? "local_re_added" : "local_only_unknown_history", states);
        }
        return resolved(SyncAction::kCopyRemoteToLocal, SyncDirection::kToLocal,
                        trusted_history ? "remote_re_added" : "remote_only_unknown_history", states);
    }

    // Neither end has content.
    if (states.baseline.state == EntryState::kPresent) {
        return resolved(SyncAction::kConfirmDeletion, SyncDirection::kNone, "both_deleted", states);
    }
    return resolved(SyncAction::kNone, SyncDirection::kNone, "no_content", states);
}

const char* to_string(SyncAction action) {
    switch (action) {
        case SyncAction::kNone:
            return "none";
        case SyncAction::kConfirmIdentical:
            return "confirm_identical";
        case SyncAction::kConfirmDeletion:
            return "confirm_deletion";
        case SyncAction::kCopyLocalToRemote:
            return "copy_local_to_remote";
        case SyncAction::kCopyRemoteToLocal:
            return "copy_remote_to_local";
        case SyncAction::kPropagateDeleteToRemote:
            return "propagate_delete_to_remote";
        case SyncAction::kPropagateDeleteToLocal:
            return "propagate_delete_to_local";
        case SyncAction::kConflictContent:
            return "conflict_content";
        case SyncAction::kConflictSameName:
            return "conflict_same_name";
        case SyncAction::kConflictDeleteModify:
            return "conflict_delete_modify";
    }
    return "unknown";
}

const char* to_string(SyncDirection direction) {
    switch (direction) {
        case SyncDirection::kNone:
            return "none";
        case SyncDirection::kToRemote:
            return "to_remote";
        case SyncDirection::kToLocal:
            return "to_local";
        case SyncDirection::kBoth:
            return "both";
    }
    return "unknown";
}

const char* to_string(ChangeKind change) {
    switch (change) {
        case ChangeKind::kUnknown:
            return "unknown";
        case ChangeKind::kUnchanged:
            return "unchanged";
        case ChangeKind::kAdded:
            return "added";
        case ChangeKind::kModified:
            return "modified";
        case ChangeKind::kDeleted:
            return "deleted";
    }
    return "unknown";
}

}  // namespace stsync::core