#include "stsync/core/plan.hpp"

#include <algorithm>

namespace stsync::core {
namespace {

bool preserves_local(DecisionChoice choice) {
    return choice == DecisionChoice::kKeepLocal;
}

ProtectionFlag protection_for_action(SyncAction action, ProtectionFlag copy_protection) {
    switch (action) {
        case SyncAction::kCopyLocalToRemote:
        case SyncAction::kCopyRemoteToLocal:
            return copy_protection;
        case SyncAction::kPropagateDeleteToRemote:
        case SyncAction::kPropagateDeleteToLocal:
            return ProtectionFlag::kRecycleBeforeDelete;
        default:
            return ProtectionFlag::kNone;
    }
}

}  // namespace

void refresh_protection(SyncPlan& plan) {
    for (PlanEntry& entry : plan.entries) {
        entry.protection =
            protection_for_action(effective_action(entry), plan.copy_protection);
    }
}

SyncPlan build_plan(std::string mapping_id, std::vector<PlanEntry> entries,
                    const PlanOptions& options) {
    SyncPlan plan;
    plan.mapping_id = std::move(mapping_id);
    plan.copy_protection = options.protection;
    plan.entries.reserve(entries.size());

    std::size_t index = 0;
    for (PlanEntry& entry : entries) {
        if (entry.decision_key.empty()) {
            entry.decision_key = "item-" + std::to_string(index);
        }
        if (!options.include_deletes &&
            (entry.judgement.action == SyncAction::kPropagateDeleteToLocal ||
             entry.judgement.action == SyncAction::kPropagateDeleteToRemote)) {
            entry.decision = DecisionChoice::kSkip;
        }
        plan.entries.push_back(std::move(entry));
        ++index;
    }

    refresh_protection(plan);
    plan.summary = summarize(plan.entries);
    return plan;
}

PlanSummary summarize(const std::vector<PlanEntry>& entries) {
    PlanSummary summary;
    summary.total = entries.size();
    for (const PlanEntry& entry : entries) {
        const SyncAction action = effective_action(entry);
        const bool conflict = is_conflict(entry);
        if (conflict) {
            ++summary.conflicts;
            if (entry.decision == DecisionChoice::kUnresolved) {
                ++summary.pending_decisions;
            }
        }
        switch (action) {
            case SyncAction::kCopyLocalToRemote:
            case SyncAction::kPropagateDeleteToRemote:
                ++summary.push;
                break;
            case SyncAction::kCopyRemoteToLocal:
            case SyncAction::kPropagateDeleteToLocal:
                ++summary.pull;
                break;
            default:
                break;
        }
        if (action == SyncAction::kPropagateDeleteToLocal ||
            action == SyncAction::kPropagateDeleteToRemote) {
            ++summary.deletes;
        }
        if (action == SyncAction::kConfirmIdentical || action == SyncAction::kConfirmDeletion) {
            ++summary.confirmations;
        }
        if (entry.decision == DecisionChoice::kSkip) {
            ++summary.skipped;
        }
        if (is_executable(entry)) {
            ++summary.executable;
        }
    }
    return summary;
}

SyncAction effective_action(const PlanEntry& entry) {
    if (entry.decision == DecisionChoice::kSkip) {
        return SyncAction::kNone;
    }
    if (entry.decision == DecisionChoice::kKeepBothRenamed &&
        (entry.judgement.local_change == ChangeKind::kDeleted ||
         entry.judgement.remote_change == ChangeKind::kDeleted)) return SyncAction::kNone;
    if (!is_conflict(entry)) {
        return entry.judgement.action;
    }

    switch (entry.decision) {
        case DecisionChoice::kUnresolved:
            return entry.judgement.action;
        case DecisionChoice::kKeepLocal:
            // The local end wins: push it, or propagate the local deletion.
            if (entry.judgement.local_change == ChangeKind::kDeleted) {
                return SyncAction::kPropagateDeleteToRemote;
            }
            return SyncAction::kCopyLocalToRemote;
        case DecisionChoice::kKeepRemote:
            if (entry.judgement.remote_change == ChangeKind::kDeleted) {
                return SyncAction::kPropagateDeleteToLocal;
            }
            return SyncAction::kCopyRemoteToLocal;
        case DecisionChoice::kKeepBothRenamed:
            return SyncAction::kCopyLocalToRemote;
        case DecisionChoice::kSkip:
            return SyncAction::kNone;
    }
    return entry.judgement.action;
}

SyncDirection effective_direction(const PlanEntry& entry) {
    switch (effective_action(entry)) {
        case SyncAction::kCopyLocalToRemote:
        case SyncAction::kPropagateDeleteToRemote:
            return SyncDirection::kToRemote;
        case SyncAction::kCopyRemoteToLocal:
        case SyncAction::kPropagateDeleteToLocal:
            return SyncDirection::kToLocal;
        default:
            return SyncDirection::kNone;
    }
}

bool is_conflict(const PlanEntry& entry) {
    switch (entry.judgement.action) {
        case SyncAction::kConflictContent:
        case SyncAction::kConflictSameName:
        case SyncAction::kConflictDeleteModify:
            return true;
        default:
            return false;
    }
}

bool is_executable(const PlanEntry& entry) {
    if (entry.decision == DecisionChoice::kSkip) {
        return false;
    }
    if (is_conflict(entry) && entry.decision == DecisionChoice::kUnresolved) {
        return false;
    }
    const SyncAction action = effective_action(entry);
    return action != SyncAction::kNone && action != SyncAction::kConfirmIdentical &&
           action != SyncAction::kConfirmDeletion && action != SyncAction::kConflictContent &&
           action != SyncAction::kConflictSameName && action != SyncAction::kConflictDeleteModify;
}

bool apply_decision(SyncPlan& plan, std::string_view decision_key, DecisionChoice choice,
                    std::string peer_path) {
    for (PlanEntry& entry : plan.entries) {
        if (entry.decision_key != decision_key) {
            continue;
        }
        if (!is_conflict(entry)) {
            const SyncAction action = entry.judgement.action;
            const bool deletion = action == SyncAction::kPropagateDeleteToLocal ||
                                  action == SyncAction::kPropagateDeleteToRemote;
            const bool approve = (action == SyncAction::kPropagateDeleteToRemote && choice == DecisionChoice::kKeepLocal) ||
                                 (action == SyncAction::kPropagateDeleteToLocal && choice == DecisionChoice::kKeepRemote);
            const bool copy = action == SyncAction::kCopyLocalToRemote || action == SyncAction::kCopyRemoteToLocal;
            const bool resume_copy = (action == SyncAction::kCopyLocalToRemote && choice == DecisionChoice::kKeepLocal) ||
                                     (action == SyncAction::kCopyRemoteToLocal && choice == DecisionChoice::kKeepRemote);
            if (!(deletion && (choice == DecisionChoice::kSkip || approve)) &&
                !(copy && (choice == DecisionChoice::kSkip || resume_copy))) return false;
        }
        if (choice == DecisionChoice::kKeepBothRenamed &&
            (peer_path.empty() || entry.judgement.local_change == ChangeKind::kDeleted ||
             entry.judgement.remote_change == ChangeKind::kDeleted)) {
            return false;
        }
        entry.decision = choice;
        entry.peer_path = std::move(peer_path);
        refresh_protection(plan);
        plan.summary = summarize(plan.entries);
        return true;
    }
    return false;
}

std::size_t apply_batch_decision(SyncPlan& plan, const std::vector<std::string>& decision_keys,
                                 DecisionChoice choice) {
    std::size_t applied = 0;
    for (PlanEntry& entry : plan.entries) {
        if (!is_conflict(entry)) {
            continue;
        }
        const auto found = std::find(decision_keys.begin(), decision_keys.end(), entry.decision_key);
        if (found == decision_keys.end()) {
            continue;
        }
        if (choice == DecisionChoice::kKeepBothRenamed) {
            continue;  // a duplicate name must be named per item
        }
        entry.decision = choice;
        entry.applied_from = entry.decision_key;
        ++applied;
    }
    if (applied != 0) {
        refresh_protection(plan);
        plan.summary = summarize(plan.entries);
    }
    return applied;
}

const char* to_string(DecisionChoice choice) {
    switch (choice) {
        case DecisionChoice::kUnresolved:
            return "unresolved";
        case DecisionChoice::kKeepLocal:
            return "keep_local";
        case DecisionChoice::kKeepRemote:
            return "keep_remote";
        case DecisionChoice::kKeepBothRenamed:
            return "keep_both_renamed";
        case DecisionChoice::kSkip:
            return "skip";
    }
    return "unknown";
}

}  // namespace stsync::core