#include "stsync/core/consensus.hpp"

#include <utility>

namespace stsync::core {
namespace {

bool is_confirming(VerificationOutcome outcome, const ConsensusOptions& options) {
    if (outcome == VerificationOutcome::kDeployed || outcome == VerificationOutcome::kLinked) {
        return true;
    }
    return options.advance_on_verified && outcome == VerificationOutcome::kVerified;
}

ConsensusOutcome classify(const BaselineEntry* existing, const EntrySnapshot& confirmed) {
    if (!confirmed.is_present()) {
        if (existing == nullptr) {
            return ConsensusOutcome::kUnchanged;
        }
        return existing->state == EntryState::kDeleted ? ConsensusOutcome::kUnchanged
                                                       : ConsensusOutcome::kCleared;
    }
    if (existing == nullptr) {
        return ConsensusOutcome::kAdded;
    }
    if (existing->state != EntryState::kPresent) {
        return ConsensusOutcome::kAdded;
    }
    if (existing->content.same_content(confirmed.content)) {
        return ConsensusOutcome::kUnchanged;
    }
    return ConsensusOutcome::kUpdated;
}

}  // namespace

const BaselineEntry* Baseline::find(std::string_view path) const {
    const auto found = entries.find(path);
    return found == entries.end() ? nullptr : &found->second;
}

std::vector<ConsensusChange> apply_task_result(Baseline& baseline, const TaskResultSet& result,
                                               const ConsensusOptions& options) {
    std::vector<ConsensusChange> changes;
    changes.reserve(result.items.size());

    if (options.require_matching_device_pair && !baseline.device_pair.empty() &&
        !result.device_pair.empty() && baseline.device_pair != result.device_pair) {
        for (const ItemResult& item : result.items) {
            changes.push_back(ConsensusChange{item.path, ConsensusOutcome::kRejected,
                                              "device_pair_mismatch"});
        }
        return changes;
    }
    if (!baseline.mapping_id.empty() && !result.mapping_id.empty() &&
        baseline.mapping_id != result.mapping_id) {
        for (const ItemResult& item : result.items) {
            changes.push_back(
                ConsensusChange{item.path, ConsensusOutcome::kRejected, "mapping_mismatch"});
        }
        return changes;
    }

    baseline.mapping_id = result.mapping_id;
    baseline.device_pair = result.device_pair;

    bool advanced = false;
    for (const ItemResult& item : result.items) {
        if (!is_confirming(item.outcome, options)) {
            changes.push_back(ConsensusChange{item.path, ConsensusOutcome::kUnchanged,
                                              std::string("not_confirmed:") +
                                                  to_string(item.outcome)});
            continue;
        }
        if (item.result_state.is_present() && !item.result_state.content.has_identity()) {
            changes.push_back(ConsensusChange{item.path, ConsensusOutcome::kUnchanged,
                                              "missing_content_identity"});
            continue;
        }

        const BaselineEntry* existing = baseline.find(item.path);
        const ConsensusOutcome outcome = classify(existing, item.result_state);
        changes.push_back(ConsensusChange{item.path, outcome,
                                          outcome == ConsensusOutcome::kUnchanged
                                              ? "already_matches"
                                              : "verified"});

        if (outcome == ConsensusOutcome::kUnchanged) {
            continue;
        }

        BaselineEntry entry;
        entry.state = item.result_state.is_present() ? EntryState::kPresent : EntryState::kDeleted;
        entry.content = item.result_state.content;
        entry.last_task_id = result.task_id;
        entry.revision = baseline.revision + 1;
        baseline.entries[item.path] = std::move(entry);
        advanced = true;
    }

    if (advanced) {
        ++baseline.revision;
    }
    return changes;
}

EntrySnapshot snapshot_from_baseline(const Baseline& baseline, std::string_view path) {
    const BaselineEntry* entry = baseline.find(path);
    if (entry == nullptr) {
        return EntrySnapshot::unknown();
    }
    if (entry->state == EntryState::kDeleted) {
        return EntrySnapshot::absent();
    }
    return EntrySnapshot::present(entry->content);
}

const char* to_string(VerificationOutcome outcome) {
    switch (outcome) {
        case VerificationOutcome::kPending:
            return "pending";
        case VerificationOutcome::kReceived:
            return "received";
        case VerificationOutcome::kVerified:
            return "verified";
        case VerificationOutcome::kDeployed:
            return "deployed";
        case VerificationOutcome::kLinked:
            return "linked";
        case VerificationOutcome::kFailed:
            return "failed";
        case VerificationOutcome::kSkipped:
            return "skipped";
    }
    return "unknown";
}

const char* to_string(ConsensusOutcome outcome) {
    switch (outcome) {
        case ConsensusOutcome::kUnchanged:
            return "unchanged";
        case ConsensusOutcome::kAdded:
            return "added";
        case ConsensusOutcome::kUpdated:
            return "updated";
        case ConsensusOutcome::kCleared:
            return "cleared";
        case ConsensusOutcome::kRejected:
            return "rejected";
    }
    return "unknown";
}

}  // namespace stsync::core