#pragma once

// Deployment controller: turns a passed deploy gate into a transaction.
//
// The controller is the only place of the deployment path that writes runtime
// material. It runs the gate first and never writes when the gate blocks, then
// follows the same journal discipline as the sync executor: re-verify the staging
// content, back up the old target, stage and hash the new content, replace the
// target atomically, journal every step and verify the digest after the
// replacement. Only an item that was deployed and post-verified advances the
// shared consensus.
//
// The run intent is re-checked before the writes start, before the replacement
// and after the item finished. A change of the launch generation or of the
// intent version stops the run and leaves the transaction journal unfinished, so
// recover_deployment can restore or clean up the recorded state instead of
// completing a deployment the user no longer asked for.
//
// Every write stays inside the target material space root and the transaction
// metadata directory supplied by the caller. A real user material space is never
// touched by an automated case.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "engine/deploy_gate.hpp"
#include "stsync/core/consensus.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::desktop {

enum class DeploymentStatus : std::uint8_t {
    kDeployed = 0,     // written and post-verified
    kAlreadyDeployed,  // the same task already completed with the same content
    kBlocked,          // the gate blocked the run; nothing was written
    kFailed,           // a step failed; the receipt carries the reason
    kAborted,          // the launch generation or intent version changed
    kNeedsRecovery,    // an unfinished journal exists; recover before deploying
    kConflict,         // the task identity exists with different content
    kRecovered,        // a recovery closed the interrupted transaction
};

const char* to_string(DeploymentStatus status);
std::optional<DeploymentStatus> parse_deployment_status(std::string_view text);

using DeploymentSnapshotProvider = std::function<InstanceSnapshot()>;
using DeploymentCancelFn = std::function<bool()>;
using DeploymentProgressFn =
    std::function<void(const std::string& path, const std::string& detail)>;

struct DeploymentOptions {
    // The transaction journal, backup, staging and receipt areas live under this
    // directory's sync metadata. It must be the material space the target root
    // belongs to, or a dedicated test directory.
    std::filesystem::path data_space_root;
    // When not null, the verified items advance this consensus baseline.
    core::Baseline* baseline{nullptr};
    // Chunk size of the streaming copy.
    std::size_t copy_chunk_bytes{1u << 20};
    // The caller has resolved the complete group/member/chat association and
    // the user confirmed backup before replacing staged bundle members.
    bool allow_group_bundle_replacements{false};
    // A field-aware settings merge has retained the target credentials and
    // device fields, and every shared-field conflict has an explicit choice.
    bool allow_settings_merge_replacement{false};
    // Paired exact-copy protection. When supplied, the target must match this
    // observed state (absent or exact bytes). This is neither save evidence nor
    // a substitute for the caller holding local writer exclusion.
    std::optional<core::EntrySnapshot> paired_expected_target;
    std::function<bool()> paired_write_scope_current;
};

struct DeploymentItemResult {
    std::string path;  // mapping-relative path
    DeploymentStatus status{DeploymentStatus::kBlocked};
    bool post_verified{false};
    std::string digest;  // digest observed at the target after the replacement
    std::uint64_t size_bytes{0};
    std::string backup_path;  // absolute UTF-8, empty when no backup was made
    std::string detail;       // Simplified Chinese
};

// The durable receipt of one deployment task. It is written as JSON under the
// sync metadata directory and can be read back after a restart.
struct DeploymentReceipt {
    std::string task_id;
    std::string source_task_id;
    std::string scope_id;
    std::string device_pair;
    std::string mapping_id;
    std::uint64_t generation{0};
    std::uint64_t intent_version{0};
    DeployInstancePhase instance_phase{DeployInstancePhase::kUnconfigured};
    std::string target_space_root;
    std::string mapping_relative_root;
    std::string relative_path;
    std::string target_relative_path;
    std::uint64_t size_bytes{0};
    std::string digest;
    std::string started_utc;
    std::string finished_utc;
    DeploymentStatus status{DeploymentStatus::kBlocked};
    bool committed{false};
    bool aborted{false};
    bool recovered{false};
    std::string gate_summary;
    std::string failure;  // Simplified Chinese, empty on success
    std::string journal;
    std::string receipt_path;
    std::vector<DeploymentItemResult> items;
    bool consensus_advanced{false};
    std::vector<core::ConsensusChange> consensus_changes;

    bool ok() const {
        return status == DeploymentStatus::kDeployed ||
               status == DeploymentStatus::kAlreadyDeployed;
    }
};

// Evaluates the gate and, when it passes, executes the deployment transaction.
// The snapshot provider is polled before the writes, before the replacement and
// after the item; a null provider keeps the snapshot of the gate input, which is
// only appropriate for a single-run case.
DeploymentReceipt execute_deployment(const DeployGateInput& input, const DeploymentOptions& options,
                                     const DeploymentSnapshotProvider& snapshot = {},
                                     const DeploymentProgressFn& progress = {},
                                     const DeploymentCancelFn& cancelled = {});

// Recovery of one interrupted deployment. Reuses recover_transaction; a
// consistent result also writes a recovered receipt so the outcome is queryable.
DeploymentReceipt recover_deployment(const std::filesystem::path& data_space_root,
                                     const std::string& task_id);

// Recovers every unfinished deployment journal of a material space. Journals of
// other task families (the sync executor) are left to recover_pending.
std::vector<DeploymentReceipt> recover_pending_deployments(
    const std::filesystem::path& data_space_root);

// Query surface: one receipt file per task identity.
std::filesystem::path deployment_journal_path(const std::filesystem::path& data_space_root,
                                              const std::string& task_id);
std::filesystem::path deployment_receipt_path(const std::filesystem::path& data_space_root,
                                              const std::string& task_id);
std::vector<std::filesystem::path> deployment_receipts(
    const std::filesystem::path& data_space_root);
std::optional<DeploymentReceipt> load_deployment_receipt(
    const std::filesystem::path& data_space_root, const std::string& task_id);

// Read-only confirmation for a desktop destination after reply loss. The
// caller must resolve the request from its durable pending record and supply
// currently authorized roots: raw target paths are never taken off the wire.
bool verify_paired_deployment_receipt(const DeploymentOptions& options,
                                      const StagedDeployTask& expected,
                                      const std::string& target_space_root,
                                      const std::string& target_relative_path);

// JSON forms of the receipt. Encoding writes every field; decoding rejects an
// unknown schema version instead of returning a half-read receipt.
protocol::JsonValue deployment_receipt_to_json(const DeploymentReceipt& receipt);
std::optional<DeploymentReceipt> deployment_receipt_from_json(const protocol::JsonValue& value);

}  // namespace stsync::desktop
