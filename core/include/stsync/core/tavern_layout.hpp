#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stsync::core {

// Directory detection for an existing tavern installation.
//
// The platform layer walks the file system, opens the manifests it may need and
// reports what it found. This module only decides: which directories are tavern
// instances, whether they sit inside a launcher or a material space, which
// entries they use, and which parts are excluded by default. Both ends therefore
// reach the same conclusion from the same observations, and the decision is
// testable without a file system.
//
// The directory name is a display hint only: detection never depends on it, so a
// renamed installation is still recognized.

enum class LayoutMarker : std::uint8_t {
    kUnknown = 0,
    kServerEntry,      // the official server entry file
    kPackageManifest,  // a package manifest
    kOfficialPackage,  // the manifest names the official tavern package
    kPublicAssets,     // the served asset directory
    kDataRoot,         // the user data root
    kDefaultUser,      // the bundled default user directory
    kConfigFile,       // the active run configuration
    kDefaultConfig,    // the shipped configuration template
    kGitWorktree,      // local version management state
    kDependencyTree,   // installed dependencies, rebuilt per platform
    kLauncherScript,   // a launcher shell entry
    kLauncherWindows,  // a launcher batch entry
    kSyncMetadata,     // ST-Sync task metadata inside the material space
    kSyncReport,       // ST-Sync reports inside the material space
};

const char* to_string(LayoutMarker marker);

enum class LayoutKind : std::uint8_t {
    kUnknown = 0,
    kTavernDirect = 1,      // the selected directory itself is the tavern
    kTavernInLauncher = 2,  // the tavern sits inside a launcher directory
    kLauncherRoot = 3,      // a launcher directory
    kMaterialSpace = 4,     // a parent directory holding taverns and extras
};

const char* to_string(LayoutKind kind);

// One directory reported by the platform scan.
struct DirectoryObservation {
    std::string relative_path;  // relative to the selected root, empty for the root
    std::vector<LayoutMarker> markers;
    std::string package_name;  // manifest package name when it was read
    std::string version;       // version string when it is available
    bool readable{true};
};

struct TavernCandidate {
    std::string relative_path;  // relative to the selected root, empty for the root
    LayoutKind kind{LayoutKind::kTavernDirect};
    std::string display_name;  // leaf directory name, a hint for the interface
    std::string version;
    int confidence{0};
    std::vector<LayoutMarker> markers;
    std::string entry_relative_path;
    bool has_data_root{false};
    std::size_t user_directory_count{0};
};

enum class DetectionNote : std::uint8_t {
    kUnreadableDirectory = 0,
    kSkippedManagedDirectory,
    kMissingEntry,
    kMultipleCandidates,
};

const char* to_string(DetectionNote note);

struct DetectionNoteRecord {
    DetectionNote note{DetectionNote::kMissingEntry};
    std::string relative_path;
};

struct DetectOptions {
    // Dependency trees, version management state and sync metadata never become
    // candidates: they are local management data, not tavern content.
    bool skip_managed_directories{true};
    std::size_t max_depth{0};       // 0 means no limit
    std::size_t max_candidates{0};  // 0 means no limit
};

struct DetectionResult {
    std::vector<TavernCandidate> candidates;
    std::vector<DetectionNoteRecord> notes;
    std::string launcher_root;        // shallowest launcher directory, empty when none
    std::string material_space_root;  // shortest common parent of the candidates
    std::size_t skipped_directories{0};

    bool ok() const { return !candidates.empty(); }
    // Highest confidence, then shortest path.
    const TavernCandidate* primary() const;
    const TavernCandidate* find(std::string_view relative_path) const;
    bool has_note(DetectionNote note) const;
};

DetectionResult detect_tavern_layout(const std::vector<DirectoryObservation>& observations,
                                     const DetectOptions& options = {});

enum class ExclusionReason : std::uint8_t {
    kSyncMetadata = 0,  // sync task metadata, includes local device state
    kSyncReport,        // sync reports
    kGitWorktree,       // local version management state
    kRebuildableCache,  // regenerable caches
    kDependencyTree,    // dependencies rebuilt for the target platform
};

const char* to_string(ExclusionReason reason);

// A path is excluded when it equals the pattern, sits below it, or matches a
// trailing-`*` name pattern in any component.
struct ExclusionRule {
    std::string pattern;
    ExclusionReason reason{ExclusionReason::kSyncMetadata};
};

std::vector<ExclusionRule> default_exclusion_rules();
bool is_excluded(std::string_view relative_path, const std::vector<ExclusionRule>& rules);
std::vector<std::string> filter_excluded(const std::vector<std::string>& paths,
                                         const std::vector<ExclusionRule>& rules);

}  // namespace stsync::core