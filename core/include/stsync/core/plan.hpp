#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/core/judgement.hpp"

namespace stsync::core {

enum class ProtectionFlag : std::uint16_t {
    kNone = 0,
    kBackupBeforeOverwrite = 1u << 0,
    kRecycleBeforeDelete = 1u << 1,
    kStageAndVerify = 1u << 2,
    kRequiresSaveConfirm = 1u << 3,
    kRequiresServicePause = 1u << 4,
};

constexpr ProtectionFlag operator|(ProtectionFlag left, ProtectionFlag right) {
    return static_cast<ProtectionFlag>(static_cast<std::uint16_t>(left) |
                                       static_cast<std::uint16_t>(right));
}

constexpr bool has_flag(ProtectionFlag value, ProtectionFlag flag) {
    return (static_cast<std::uint16_t>(value) & static_cast<std::uint16_t>(flag)) != 0;
}

enum class DecisionChoice : std::uint8_t {
    kUnresolved = 0,
    kKeepLocal,
    kKeepRemote,
    kKeepBothRenamed,
    kSkip,
};

struct PlanOptions {
    ProtectionFlag protection{ProtectionFlag::kBackupBeforeOverwrite |
                              ProtectionFlag::kRecycleBeforeDelete |
                              ProtectionFlag::kStageAndVerify};
    bool include_deletes{false};  // deletion propagation requires explicit opt-in
};

struct PlanEntry {
    std::string path;
    Judgement judgement{};
    DecisionChoice decision{DecisionChoice::kUnresolved};
    ProtectionFlag protection{ProtectionFlag::kBackupBeforeOverwrite};
    std::string decision_key;      // stable key for the UI and for batch decisions
    std::string peer_path;         // target name used by keep-both-renamed
    std::string applied_from;      // empty, or the conflict path that supplied a batch choice
};

struct PlanSummary {
    std::size_t total{0};
    std::size_t push{0};
    std::size_t pull{0};
    std::size_t deletes{0};
    std::size_t confirmations{0};
    std::size_t conflicts{0};
    std::size_t pending_decisions{0};
    std::size_t skipped{0};
    std::size_t executable{0};
};

struct SyncPlan {
    std::string mapping_id;
    // Protection used for copy operations. Kept with the plan so protection can
    // be recomputed from the action that will actually run after a decision.
    ProtectionFlag copy_protection{ProtectionFlag::kBackupBeforeOverwrite |
                                   ProtectionFlag::kRecycleBeforeDelete |
                                   ProtectionFlag::kStageAndVerify};
    std::vector<PlanEntry> entries;
    PlanSummary summary{};
};

SyncPlan build_plan(std::string mapping_id, std::vector<PlanEntry> entries,
                    const PlanOptions& options = {});

PlanSummary summarize(const std::vector<PlanEntry>& entries);

// Recomputes every entry's protection from the action that will actually run.
// Resolving a conflict into a copy therefore gains overwrite protection, and a
// skipped entry loses it.
void refresh_protection(SyncPlan& plan);

// Action after the user decision, if any. Conflicts stay conflicts while the
// decision is unresolved, so an unresolved conflict is never executable.
SyncAction effective_action(const PlanEntry& entry);
SyncDirection effective_direction(const PlanEntry& entry);
bool is_conflict(const PlanEntry& entry);
bool is_executable(const PlanEntry& entry);

// Conflicts accept explicit resolutions; two copies require two present sides.
// Ordinary copies/deletes accept Skip or the choice matching their original
// direction. No choice can reverse an independent addition or single-end edit.
bool apply_decision(SyncPlan& plan, std::string_view decision_key, DecisionChoice choice,
                    std::string peer_path = {});

// Applies one choice to the explicitly selected conflicts only. Entries that
// are not conflicts, or that are not listed, keep their own state.
std::size_t apply_batch_decision(SyncPlan& plan, const std::vector<std::string>& decision_keys,
                                 DecisionChoice choice);

const char* to_string(DecisionChoice choice);

}  // namespace stsync::core