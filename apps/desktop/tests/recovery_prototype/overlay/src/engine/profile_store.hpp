#pragma once
#include "engine/recovery_barrier.hpp"

// Profile storage: one atomically replaced JSON file per material space.
//
// The file keeps the directory profile described in profile.hpp. Writes go to a
// temporary file in the same directory and replace the previous file only after
// the content is flushed, so a crash cannot leave a half written profile. A
// single previous revision is kept next to the file for recovery. The store is
// Qt free and takes the file path from the caller, so tests use a temporary
// directory and the application uses the platform user data directory.

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "engine/profile.hpp"

namespace stsync::desktop {

struct LoadedProfile {
    Profile profile;
    bool recovered_from_backup{false};
    std::vector<std::string> issues;  // Simplified Chinese, non fatal problems
};

enum class StoreErrorKind : std::uint8_t {
    kMissing = 0,
    kUnreadable,
    kInvalidJson,
    kUnknownSchema,
    kWriteFailed,
    kReplaceFailed,
};

const char* to_string(StoreErrorKind kind);

struct StoreResult {
    bool ok{false};
    std::optional<StoreErrorKind> error;
    std::string message;  // Simplified Chinese, with the path that failed
};

class ProfileStore {
public:
    // The profile file. The directory is created on first save.
    explicit ProfileStore(std::filesystem::path file);

    const std::filesystem::path& file() const { return m_file; }
    // Path of the retained previous revision.
    std::filesystem::path backup_file() const;

    bool exists() const;

    // Reads the profile. When the main file is unusable the previous revision is
    // tried; the caller learns about it through LoadedProfile.
    std::optional<LoadedProfile> load(StoreResult* error = nullptr) const;
    // Parses one document; used by tests and by the recovery path.
    static std::optional<LoadedProfile> parse(std::string_view text, StoreResult* error = nullptr);

    // Writes the profile and keeps the previous revision. The parent directory
    // is created when missing.
    StoreResult save(const Profile& profile, const RecoveryBarrier::Lease& recovery_permission = {}) const;
    // Removes the profile and its backup. Used by the interface and by tests.
    StoreResult remove() const;

private:
    std::filesystem::path m_file;
};

}  // namespace stsync::desktop
