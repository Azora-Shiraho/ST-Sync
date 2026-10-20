#pragma once

// Baseline store: the durable consensus of one mapping.
//
// The baseline is what makes the next judgement possible: it records, per path,
// what the two ends last confirmed together. Only a verified result advances it,
// which is why the store keeps the confirmed state and the reason a path did or
// did not advance - the recovery plan is built from the same record.
//
// A store keeps two generations of the file, mirroring the atomic save used for
// the directory profile: the previous version stays available so a damaged file
// is not the end of the history.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "engine/executor.hpp"
#include "stsync/core/consensus.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::desktop {

struct AppliedTask {
    std::string task_id;
    std::string mapping_id;
    std::string device_pair;
    std::uint64_t generation{0};
    std::string applied_utc;
    std::size_t added{0};
    std::size_t updated{0};
    std::size_t cleared{0};
    std::size_t rejected{0};
    std::vector<core::ConsensusChange> changes;  // including the rejected ones
};

struct BaselineHistory {
    std::uint32_t schema_version{1};
    std::vector<AppliedTask> applied;
};

// Builds the result set of one execution in the shape the shared core consumes:
// a copied or deleted item is a deployment, a confirmation is a verified item, a
// skipped item stays pending with its reason, a failed item is failed.
core::TaskResultSet task_result_from_execution(const ExecuteOutcome& outcome,
                                               const std::string& mapping_id,
                                               const std::string& device_pair,
                                               std::uint64_t generation);

// Applies an execution to the baseline and returns the record of what advanced.
// The core decides which items advance; this function only carries the result
// over and keeps the rejected items with their reason.
AppliedTask record_execution(core::Baseline& baseline, const ExecuteOutcome& outcome,
                             const std::string& applied_utc);

// JSON forms. Encoding writes every field; decoding accepts an unknown schema
// version by returning std::nullopt instead of a half-read baseline.
protocol::JsonValue baseline_to_json(const core::Baseline& baseline);
std::optional<core::Baseline> baseline_from_json(const protocol::JsonValue& value);
protocol::JsonValue history_to_json(const BaselineHistory& history);
std::optional<BaselineHistory> history_from_json(const protocol::JsonValue& value);

// Bare file operations, so the store can be tested without a window.
std::optional<core::Baseline> load_baseline_file(const std::filesystem::path& path);
bool save_baseline_file(const std::filesystem::path& path, const core::Baseline& baseline);
std::optional<BaselineHistory> load_history_file(const std::filesystem::path& path);
bool save_history_file(const std::filesystem::path& path, const BaselineHistory& history);

// Stable identity of a baseline's content, used to prove that a reload produced
// the same consensus instead of a merely similar one.
std::string baseline_stream_fingerprint(const core::Baseline& baseline);

class BaselineStore {
public:
    explicit BaselineStore(std::filesystem::path data_space_root,
                           std::string scope_id = {});

    const std::filesystem::path& data_space_root() const { return m_root; }
    std::filesystem::path directory() const;
    std::filesystem::path baseline_path(const std::string& mapping_id) const;
    std::filesystem::path history_path() const;
    const std::string& scope_id() const { return m_scope_id; }

    // Loads the stored baseline of one mapping, or an empty baseline that carries
    // the identity when nothing was stored yet. A damaged file is reported
    // through `error` and the caller keeps the previous in-memory value.
    core::Baseline load(const std::string& mapping_id, const std::string& device_pair,
                        std::string* error = nullptr) const;

    // Saves atomically and keeps the previous generation next to the file.
    bool save(const core::Baseline& baseline, std::string* error = nullptr) const;

    // Records one applied task at the front of the history, newest first.
    bool record(const AppliedTask& applied, std::string* error = nullptr) const;
    BaselineHistory history(std::string* error = nullptr) const;

    // Mapping identities that already have a stored baseline.
    std::vector<std::string> stored_mappings() const;

private:
    std::filesystem::path m_root;
    std::string m_scope_id;
};

}  // namespace stsync::desktop
