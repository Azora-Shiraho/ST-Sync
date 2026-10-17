#pragma once

// Executor: applies a confirmed plan to the target directory of one mapping.
//
// The executor is the only place in the desktop layer that writes user content,
// and every write follows the same five steps: re-check that the source still
// matches what the preview saw, put the previous target content into the backup
// area, build the new content in the staging area while hashing it, compare the
// hash with the plan, and only then replace the target. Deletions move content
// into the recycle area instead of erasing it. Each step is journalled before it
// can be seen on disk, so an interrupted run is recoverable instead of merely
// reported.
//
// Cancellation is cooperative and checked between files: a cancel request stops
// the run at the next file boundary and leaves the completed files committed and
// journalled. Nothing is left half replaced, because a single file is replaced by
// an atomic move.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "engine/sync_session.hpp"
#include "engine/transaction.hpp"

namespace stsync::desktop {

enum class ExecuteFailure : std::uint8_t {
    kNone = 0,
    kExecuted,
    kSourceChanged,     // the source no longer matches the previewed content
    kTargetChanged,     // the target changed after the preview; the item needs a new preview
    kSourceMissing,
    kDigestMismatch,    // the staged content does not hash to the planned digest
    kJournalFailed,     // a required journal write failed, so the step was not taken
    kCancelled,
    kUnresolved,        // a conflict without a decision, or a skipped item
    kIoFailure,
};

const char* to_string(ExecuteFailure failure);

// What one path needs, derived from the plan entry and the session state. This
// is data, so the accounting of "what will happen" can be checked before
// anything is written and reported afterwards.
enum class ExecuteOpKind : std::uint8_t {
    kNone = 0,
    kCopy,     // read `read_from`, write `target_relative_path`
    kDelete,   // move the target content into the recycle area
    kConfirm,  // record agreement only
    kSkip,     // leave both ends untouched
};

const char* to_string(ExecuteOpKind kind);

struct ExecuteOp {
    std::string path;
    ExecuteOpKind kind{ExecuteOpKind::kNone};
    std::string read_from;            // absolute UTF-8 source path for kCopy
    std::string target_relative_path; // write position inside the write root
    // Which end this operation writes to. A pull writes into this end, a push
    // writes into the peer, and the executor must never infer the direction from
    // the path strings: that is exactly how a pull would overwrite its own
    // source.
    bool write_to_source_root{false};
    std::string expected_digest;      // digest the copy must produce
    std::uint64_t expected_size{0};
    // What the preview observed at the write position. The executor re-reads it
    // before replacing or confirming, so content that changed after the preview
    // is reported instead of being overwritten. An empty digest means the
    // position was observed as absent.
    std::string observed_target_digest;
    std::uint64_t observed_target_size{0};
    bool observed_target_present{false};
    bool backup_before_overwrite{false};
    bool recycle_before_delete{false};
    bool stage_and_verify{true};
    ExecuteFailure blocked{ExecuteFailure::kNone};
    std::string detail;  // Simplified Chinese, explains a blocked or skipped item
};

struct ExecutePlan {
    std::string task_id;
    std::string mapping_id;
    std::string device_pair;
    std::string source_root;
    std::string target_root;
    std::vector<ExecuteOp> ops;

    std::size_t count(ExecuteOpKind kind) const;
    bool executable() const;
};

// Builds the operation list of a session. Read-only. Items whose decision is
// still unresolved, and items that changed after the preview, become blocked
// operations instead of silently disappearing from the run.
ExecutePlan plan_execution(const SyncSession& session, const std::string& task_id,
                           const std::string& source_root, const std::string& target_root);

struct ExecutorLimits {
    std::size_t max_file_bytes{8ull * 1024 * 1024 * 1024};
    std::size_t copy_chunk_bytes{1u << 20};
    std::uint32_t max_retries{1};
};

struct ExecuteItemResult {
    std::string path;
    ExecuteOpKind kind{ExecuteOpKind::kNone};
    ExecuteFailure failure{ExecuteFailure::kNone};
    bool ok{false};
    bool consensus_verified{true};  // renamed copies need a fresh two-end preview
    std::string backup_path;  // absolute UTF-8, set when a backup was made
    std::string recycle_path; // absolute UTF-8, set when content was recycled
    std::string digest;
    std::uint64_t size_bytes{0};
    std::string detail;
};

struct ExecuteOutcome {
    std::string task_id;
    std::vector<ExecuteItemResult> items;
    bool ok{false};
    bool cancelled{false};
    std::string failure;  // Simplified Chinese, empty when nothing failed
    std::size_t copied{0};
    std::size_t deleted{0};
    std::size_t confirmed{0};
    std::size_t skipped{0};
    std::size_t failed{0};
    std::string journal;  // absolute UTF-8 path of the journal that was written

    std::vector<std::string> failed_paths() const;
};

struct ExecuteOptions {
    ExecutorLimits limits{};
    bool dry_run{false};
    std::uint64_t generation{0};
};

using ExecuteProgressFn = std::function<void(std::size_t done, std::size_t total,
                                             const std::string& path)>;

// Applies the plan. `data_space_root` decides where the journal, the backup area,
// the staging area and the recycle area live; they always sit under the sync
// metadata directory and never inside a mapping. `cancelled` is polled between
// files.
ExecuteOutcome execute_plan(const ExecutePlan& plan, const std::filesystem::path& data_space_root,
                            const ExecuteOptions& options = {},
                            const ExecuteProgressFn& progress = {},
                            const ScanCancelFn& cancelled = {});

// Confirms the entries whose content is identical on both ends and whose
// deletion both ends already performed, so the consensus records them without a
// file operation. Returns the confirmation results in the same shape as an
// execution, which is what the consensus then consumes.
ExecuteOutcome confirm_entries(const ExecutePlan& plan);

enum class RecoveryAction : std::uint8_t {
    kNone = 0,
    kRestoredBackup,     // the previous content was put back
    kRemovedStaged,      // an uncommitted staged file was discarded
    kRecycledBack,       // a recycled file was put back
    kCompleted,          // the recorded commit was already in place
    kNeedsAttention,     // nothing could be proven; a human has to look
};

const char* to_string(RecoveryAction action);

struct RecoveryItem {
    std::string path;
    RecoveryAction action{RecoveryAction::kNone};
    std::string detail;  // Simplified Chinese
};

struct RecoveryOutcome {
    std::string task_id;
    std::vector<RecoveryItem> items;
    bool consistent{false};
    bool finished{false};  // the journal was closed by this recovery
    std::string failure;
};

// Restores a consistent state from one journal. Read-only when the journal is
// already finished. The recovery never guesses: a path with a recorded commit is
// kept, a path with a backup and no commit is restored, and anything else is
// reported as needing attention instead of being deleted.
RecoveryOutcome recover_transaction(const std::filesystem::path& data_space_root,
                                   const std::filesystem::path& journal);

// Recovers every unfinished journal of the material space, newest first. Called
// when the application starts, before any new task can write.
std::vector<RecoveryOutcome> recover_pending(const std::filesystem::path& data_space_root);

struct RetentionPolicy {
    std::uint32_t backup_days{14};
    std::uint32_t recycle_days{30};
    std::uint32_t max_backup_tasks{20};
    std::uint32_t max_recycle_entries{500};
};

struct RetentionOutcome {
    std::size_t backups_removed{0};
    std::size_t recycle_removed{0};
    std::uint64_t bytes_freed{0};
    std::string failure;
};

// Removes backup and recycle entries older than the policy. Only finished tasks
// are considered: a journal that still needs recovery is never deleted.
RetentionOutcome apply_retention(const std::filesystem::path& data_space_root,
                                 const RetentionPolicy& policy = {},
                                 std::int64_t now_unix_seconds = 0);

}  // namespace stsync::desktop
