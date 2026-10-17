#pragma once

// Transaction record: the durable journal of one execution.
//
// Every step that moves a user file is appended to a per-task journal before or
// after it happens, following the same rule as a write-ahead log: the record
// that names a backup path is written before the target is covered, and the
// record that names a committed path is written after the content passed its
// check. If the process stops at any point, the journal plus the staging,
// backup and recycle directories are enough to restore a consistent state, so a
// crash never leaves a half-written file behind a confirmed plan.
//
// The journal is JSON Lines: one object per line, appended and flushed per step.
// A partially written last line is ignored on read, which is exactly the
// tolerance a crash needs.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "stsync/protocol/json.hpp"

namespace stsync::desktop {

enum class TxPhase : std::uint8_t {
    kPlanned = 0,    // the task started and its plan is known
    kBackedUp,       // the previous target content is safe under backup_path
    kStaged,         // the new content is complete in the staging area
    kCommitted,      // the new content is in place and its digest was checked
    kFailed,         // the step stopped; whatever it had done is described
    kSkipped,        // the step was not executed (foreign change, cancel, decision)
    kRolledBack,     // a recovery restored the previous content
    kFinished,       // the whole task ended; the journal is closed
};

const char* to_string(TxPhase phase);
std::optional<TxPhase> parse_tx_phase(std::string_view text);

// One step of one path. `phase` describes what happened to this path, so a
// reader can tell "the backup was made" from "the file was replaced" without
// replaying the whole journal.
struct TxEntry {
    std::string path;
    std::string action;  // core action name, for example "copy_local_to_remote"
    TxPhase phase{TxPhase::kPlanned};
    std::string backup_path;   // absolute UTF-8, set at kBackedUp
    std::string staged_path;   // absolute UTF-8, set at kStaged
    std::string digest;        // digest of what was placed at `path`
    std::uint64_t size_bytes{0};
    // True when the write landed in this end's mapping root (a pull) instead of
    // the peer's. The recovery must restore into the same root the write used.
    bool write_to_source_root{false};
    bool restored{false};  // set by a recovery that put the backup back
    std::string detail;    // Simplified Chinese
};

struct TxHeader {
    std::string task_id;
    std::string mapping_id;
    std::string device_pair;
    std::string source_root;
    std::string target_root;
    std::string created_utc;
    std::uint64_t generation{0};
};

struct TxRecord {
    TxHeader header{};
    std::vector<TxEntry> entries;
    bool finished{false};
    bool cancelled{false};
    std::string failure;  // Simplified Chinese, empty on success
    bool corrupted{false};
    std::uint64_t truncated_tail_bytes{0};
};

// Journal paths. The transaction, backup and recycle areas live under the sync
// metadata directory of the material space, which the default exclusion rules
// already keep out of every mapping.
std::filesystem::path tx_journal_path(const std::filesystem::path& data_space_root,
                                      const std::string& task_id);
std::filesystem::path tx_backup_root(const std::filesystem::path& data_space_root,
                                     const std::string& task_id);
std::filesystem::path tx_staging_root(const std::filesystem::path& data_space_root,
                                      const std::string& task_id);
std::filesystem::path tx_recycle_root(const std::filesystem::path& data_space_root);
std::filesystem::path tx_work_root(const std::filesystem::path& data_space_root);

// Appends one record. Returns false when the journal could not be written, which
// the executor treats as a hard stop: an unrecorded change must not happen.
bool append_tx_entry(const std::filesystem::path& journal, const TxHeader& header,
                     const TxEntry& entry);
bool append_tx_header(const std::filesystem::path& journal, const TxHeader& header);
bool append_tx_finish(const std::filesystem::path& journal, const TxHeader& header, bool cancelled,
                      const std::string& failure);

// Reads a journal. A truncated last line is dropped and reported through the
// returned record's `failure` field only when nothing else could be read.
std::optional<TxRecord> read_tx_journal(const std::filesystem::path& journal);

// Every unfinished journal of a material space, newest first. Used by the
// recovery pass at start-up.
std::vector<std::filesystem::path> find_unfinished_journals(
    const std::filesystem::path& data_space_root);

// The state of `path` as the journal describes it: what was backed up, what was
// staged and whether the commit was recorded.
std::optional<TxEntry> last_entry_for(const TxRecord& record, const std::string& path);

// Relative path of the backup of `relative_path` inside the backup root, so the
// mapping structure of the target is preserved and a restore is a plain move.
std::filesystem::path backup_path_for(const std::filesystem::path& backup_root,
                                      const std::string& relative_path);

// Same mapping-preserving layout inside the staging area. Kept as its own name
// because a staged file is not a backup, even though the layout rule is shared.
std::filesystem::path staging_file_path(const std::filesystem::path& staging_root,
                                       const std::string& relative_path);

std::string tx_record_to_json(const TxHeader& header, const TxEntry& entry);
std::string tx_finish_to_json(const TxHeader& header, bool cancelled, const std::string& failure);

}  // namespace stsync::desktop
