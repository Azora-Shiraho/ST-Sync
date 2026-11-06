#pragma once

// Sync session: one mapping's three-way comparison and its plan.
//
// The session is the seam between the platform and the shared core. The platform
// supplies three observations per path - what the last confirmed consensus was,
// what this end has now, and what the peer reports - and the core decides the
// action, the direction, the reason and whether a human has to resolve a
// conflict. Nothing here writes to disk: building a session is read-only, which
// is what makes a preview safe to show and safe to refresh.
//
// Only a confirmed baseline makes a missing file a deletion. Without history a
// missing file stays "unknown", so the first sync merges both ends instead of
// propagating a delete it cannot prove.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/manifest.hpp"
#include "engine/tavern_summary.hpp"
#include "stsync/core/consensus.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/plan.hpp"
#include "stsync/core/relative_path.hpp"

namespace stsync::desktop {

// One row of the preview. It carries the core's judgement and plan entry
// unchanged, plus the observation values the interface shows. The digest and
// size of both ends stay here so the executor can detect that a file changed
// after the preview without re-reading the decision.
struct SyncItem {
    std::string path;
    core::ItemStates states{};
    core::Judgement judgement{};
    core::PlanEntry entry{};
    bool managed_program{false};
    // Set when the path is the same content at a different name, or when the
    // decision keeps both copies and therefore needs a target name.
    bool needs_target_name{false};
    // Filled by verify_preview() when the file no longer matches what the
    // preview observed.
    bool changed_since_preview{false};
    std::string change_detail;  // Simplified Chinese
    TavernObjectSummary local_summary;  // Display only, hash-bound to this preview.
    TavernObjectSummary remote_summary;
};

struct SyncSessionOptions {
    std::vector<std::string> excluded_paths;  // mapping-internal subtree roots
    core::JudgeOptions judge{};
    core::PlanOptions plan{};
    // Reported to the core so both ends agree about the target file names.
    core::PathRules target_rules{core::PathRules::windows()};
    // Turn a target rule advisory (for example an accent-folded collision) into
    // a blocking preview problem.
    bool block_on_path_advisories{false};
};

struct SyncPreviewProblem {
    std::string path;
    std::string detail;  // Simplified Chinese
};

struct SyncSession {
    std::string mapping_id;
    std::string device_pair;
    std::string source_root;  // absolute UTF-8 paths of both ends
    std::string target_root;
    core::SyncPlan plan{};
    std::vector<SyncItem> items;
    std::vector<SyncPreviewProblem> problems;
    // Paths excluded from this mapping by its own exclusions or by the default
    // rules. Reported as facts so the interface can explain the preview.
    std::vector<std::string> excluded;
    bool target_readable{true};

    const SyncItem* find(const std::string& path) const;
    SyncItem* find(const std::string& path);
    std::size_t executable_count() const;
    std::size_t pending_count() const;
    bool ok() const { return problems.empty(); }
};

// Builds the preview for one mapping from the baseline and both manifests.
//
// The union of the three sources is compared path by path. `baseline_entries`
// comes from the recorded consensus; the local manifest is this end and the
// remote manifest is the peer. Every judgement and every plan entry is produced
// by the shared core, so the desktop preview and any other end reach the same
// conclusion from the same inputs.
SyncSession build_sync_session(const std::string& mapping_id, const std::string& device_pair,
                               const core::Baseline& baseline, const Manifest& local,
                               const Manifest& remote, const std::string& target_root,
                               const SyncSessionOptions& options = {});

// Convenience for the platform layer: the manifest of this end is collected from
// `mapping`, the peer manifest is supplied by the caller (an adapter reads it
// over a connection or from another directory in the automated cases).
SyncSession build_sync_session_from_scan(const core::MappingRange& mapping,
                                         const std::string& data_space_root,
                                         const core::Baseline& baseline, const Manifest& remote,
                                         const std::string& target_root,
                                         const SyncSessionOptions& options = {},
                                         const ManifestProgressFn& progress = {},
                                         const ScanCancelFn& cancelled = {},
                                         const std::string& device_pair = {});

// Re-reads the observed state of one item and reports whether the file changed
// after the preview was built. Both endpoints and any renamed destination
// remain bound to the reviewed observation. The comparison is content based:
// size and digest, never the modification time alone.
bool verify_preview_item(const SyncItem& item, const std::string& source_root,
                         const std::string& target_root, std::string& detail,
                         const ScanCancelFn& cancelled = {},
                         const std::function<void()>& progress = {});

// Re-verifies every executable item. Items that changed set
// `changed_since_preview` and are removed from the executable set by the caller.
// Returns the number of items that changed. Cancellation is checked at every
// hash chunk; callers must check cancellation before using the partial result.
using VerifyPreviewProgressFn =
    std::function<void(std::size_t, std::size_t, const std::string&)>;
std::size_t verify_preview(SyncSession& session, const std::string& source_root,
                           const std::string& target_root,
                           const VerifyPreviewProgressFn& progress = {},
                           const ScanCancelFn& cancelled = {});

// One explicitly named keep-both decision. Paths identify original preview rows;
// target_name identifies the separately named copy, never the row itself.
struct SyncRenameDecision {
    std::string path;
    std::string target_name;
};

// Applies one decision to the session: the plan is updated so the entry's
// protection matches the action that will actually run, and the judgement of the
// item is left untouched because it remains a statement about the three states.
bool decide(SyncSession& session, const std::string& path, core::DecisionChoice choice,
            const std::string& target_name = {});

// Applies the desktop policy with one full-plan refresh. Unique path/key
// sessions take O((N + K) log N) path comparisons and O(N) extra index storage;
// ambiguous hand-built identities retain the legacy sequential behavior.
// Single decisions use the same indexed refresh in O(N log N), not O(N squared).
std::size_t decide_batch(SyncSession& session, const std::vector<std::string>& paths,
                         core::DecisionChoice choice);

// Applies individually named keep-both decisions with one plan/item refresh.
// Empty names, missing paths and delete/modify conflicts fail independently;
// other valid entries still apply. No disk writes or event-loop reentry occur.
std::size_t decide_batch_renamed(SyncSession& session,
                                const std::vector<SyncRenameDecision>& requests);

// Same per-item suggestions as suggest_renamed_target, with one shared path
// index. Existing bounded suffix/fallback policy and repeated paths are preserved.
std::vector<SyncRenameDecision> suggest_renamed_targets(const SyncSession& session,
                                                      const std::vector<std::string>& paths);

// Suggested target name for keep-both-renamed: the original name with a numeric
// suffix that does not collide inside the mapping.
std::string suggest_renamed_target(const SyncSession& session, const std::string& path);

}  // namespace stsync::desktop
