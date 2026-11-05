#pragma once

// Run store: the persisted run intent and process receipt of every instance.
//
// One JSON file per instance keeps the intent, the launch generation and the
// process receipt. Records are small and written after every state change, so a
// crash leaves either the previous or the next revision, never a mixture. The
// Qt free part of run_state.hpp defines the decision; this file only persists.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "engine/run_state.hpp"

namespace stsync::desktop {

struct StoredRunState {
    RunIntentState intent;
    std::optional<RunRecord> record;
    bool intent_present{false};
    bool record_present{false};
};

class RunStore {
public:
    // Directory that holds one file per instance. Created on first save.
    explicit RunStore(std::filesystem::path directory);

    const std::filesystem::path& directory() const { return m_directory; }
    std::filesystem::path file_for(const std::string& instance_id) const;

    // Reads the state of one instance. Missing files are not an error.
    StoredRunState load(const std::string& instance_id, std::string* error = nullptr) const;

    bool save_intent(const std::string& instance_id, const RunIntentState& state,
                     std::string* error = nullptr) const;
    bool save_record(const RunRecord& record, std::string* error = nullptr) const;
    bool clear_record(const std::string& instance_id, std::string* error = nullptr) const;

    // Instance identities that have a stored file.
    std::vector<std::string> instances(std::string* error = nullptr) const;

    // Drops records whose instance is not in `keep`, so a removed instance does
    // not leave a receipt that could be mistaken for a live run later.
    std::size_t prune(const std::vector<std::string>& keep);

private:
    std::filesystem::path m_directory;
};

}  // namespace stsync::desktop
