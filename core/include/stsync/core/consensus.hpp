#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/core/content.hpp"

namespace stsync::core {

// Per-item progress reported by one side. Distinct confirmation stages mirror
// the joint rule that receiving, verification, deployment and linking are
// confirmed separately.
enum class VerificationOutcome : std::uint8_t {
    kPending = 0,
    kReceived,
    kVerified,
    kDeployed,
    kLinked,
    kFailed,
    kSkipped,
};

struct ItemResult {
    std::string path;
    VerificationOutcome outcome{VerificationOutcome::kPending};
    EntrySnapshot result_state{};  // confirmed state after the task
    std::string detail;
};

struct TaskResultSet {
    std::string task_id;
    std::string mapping_id;
    std::string device_pair;
    std::uint64_t generation{0};
    std::vector<ItemResult> items;
};

struct BaselineEntry {
    EntryState state{EntryState::kPresent};
    ContentId content{};
    std::string last_task_id;
    std::uint64_t revision{0};
};

struct Baseline {
    std::string mapping_id;
    std::string device_pair;
    // Optional local scope for a mapping whose target user/directory changed.
    // Empty keeps the shared file-sync baseline behavior unchanged.
    std::string scope_id;
    std::uint64_t revision{0};
    std::map<std::string, BaselineEntry, std::less<>> entries;

    const BaselineEntry* find(std::string_view path) const;
    std::size_t size() const { return entries.size(); }
};

enum class ConsensusOutcome : std::uint8_t {
    kUnchanged = 0,
    kAdded,
    kUpdated,
    kCleared,
    kRejected,
};

struct ConsensusChange {
    std::string path;
    ConsensusOutcome outcome{ConsensusOutcome::kUnchanged};
    std::string reason;
};

struct ConsensusOptions {
    // Allow a receive-only verification to advance the baseline. Deployment is
    // still the default requirement.
    bool advance_on_verified{false};
    // Reject the whole result set when its device pair differs from the baseline.
    bool require_matching_device_pair{true};
};

// Advances the baseline by the confirmed and verified items only. Items that
// are pending, failed or skipped leave the baseline untouched, and every such
// item is reported with a reason so the caller can plan recovery.
std::vector<ConsensusChange> apply_task_result(Baseline& baseline, const TaskResultSet& result,
                                               const ConsensusOptions& options = {});

// Resolves what one side believes about an entry, for judgement input.
EntrySnapshot snapshot_from_baseline(const Baseline& baseline, std::string_view path);

const char* to_string(VerificationOutcome outcome);
const char* to_string(ConsensusOutcome outcome);

}  // namespace stsync::core
