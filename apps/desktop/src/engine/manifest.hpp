#pragma once

// Manifest: one side's observation of the files inside a mapping.
//
// A manifest is a statement of fact, never a decision: it reports which relative
// paths exist, their byte size, their content digest and their modification time.
// The shared core turns these observations plus the recorded baseline into a
// plan. Scanning, hashing and the mapping rules live on this side of the border,
// so both ends and the automated cases feed the core the same shape of input.
//
// This module is Qt free and does not touch the network. Every relative path is
// UTF-8 with '/' separators; all conversions to a filesystem path go through
// path_from_utf8 / path_to_utf8 in engine/toolchain.hpp, which is what keeps
// Chinese and emoji names intact on a host whose narrow encoding is not UTF-8.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "stsync/core/relative_path.hpp"
#include "stsync/core/sync_mapping.hpp"

namespace stsync::desktop {

// Coarse classification of one observed file. Only the P3 file based rules use
// this today; structured content types stay on the generic path until their own
// rules are accepted.
enum class ManifestEntryKind : std::uint8_t {
    kFile = 0,
    kUnknown,
};

const char* to_string(ManifestEntryKind kind);

// Why one path is not part of a manifest. The rule name comes from the shared
// core so the desktop explains an exclusion with the same vocabulary the plan
// uses.
enum class ManifestExclusionReason : std::uint8_t {
    kDefaultRule = 0,
    kMappingExclusion,
};

const char* to_string(ManifestExclusionReason reason);

struct ManifestExclusion {
    std::string path;  // relative to the mapping root, '/' separated
    ManifestExclusionReason reason{ManifestExclusionReason::kDefaultRule};
    std::string rule;  // the core rule name, empty for a mapping exclusion
};

struct ManifestEntry {
    std::string path;  // relative to the mapping root, '/'-separated
    std::uint64_t size_bytes{0};
    std::string digest;  // lowercase hexadecimal SHA-256
    std::uint64_t mtime_ns{0};  // 0 means unknown
    ManifestEntryKind kind{ManifestEntryKind::kFile};
    // Set for the managed program content of a mapping: aligned by version, not
    // by file content, so the plan marks it instead of syncing it as data.
    bool managed_program{false};
};

// A manifest only carries entries; absence is expressed by a missing entry, not
// by a deleted one. A side that could not be read at all is reported through
// errors instead of an empty manifest, so an unreadable directory is never
// mistaken for "everything was deleted".
struct Manifest {
    std::string root;      // absolute UTF-8 path the manifest was collected from
    std::string mapping_id;
    std::vector<ManifestEntry> entries;
    std::vector<std::string> errors;  // Simplified Chinese, one line per problem
    // Paths the walk skipped, with the reason. Reported as facts so the interface
    // can explain why content a user sees on disk is not part of the preview: a
    // default rule (version control state, dependency trees, rebuildable caches)
    // or the exclusions of this mapping.
    std::vector<ManifestExclusion> excluded;
    std::uint64_t total_bytes{0};
    bool truncated{false};  // a limit stopped the walk

    const ManifestEntry* find(const std::string& path) const;
    bool ok() const { return errors.empty(); }
};

// Progress and cancellation. `visited` counts files whose metadata was read, so
// a caller can show progress without knowing the total up front.
struct ManifestScanProgress {
    std::size_t visited{0};
    std::string current;
};

struct ManifestScanLimits {
    std::size_t max_entries{200000};
    std::size_t max_depth{64};
    std::size_t max_file_bytes{8ull * 1024 * 1024 * 1024};  // 8 GiB
    std::uint64_t max_total_bytes{64ull * 1024 * 1024 * 1024};
    std::size_t max_errors{64};
};

using ManifestProgressFn = std::function<void(const ManifestScanProgress&)>;
using ScanCancelFn = std::function<bool()>;

// Collects a manifest of every file below `root`.
//
// Directories below exclude (see below) and the default excluded directory names
// (sync metadata, reports, local version control state, rebuildable caches and
// dependency directories) are skipped with their contents, so version control
// and dependency trees never enter a sync plan. An unreadable path becomes an
// error line; the walk continues with the rest.
Manifest collect_manifest(const std::string& root, const std::string& mapping_id,
                          const ManifestScanLimits& limits = {}, const ManifestProgressFn& progress = {},
                          const ScanCancelFn& cancelled = {});

// Collects the manifest of one resolved mapping: the same walk with the mapping's
// exclusions and the scope classification applied, and the paths normalised
// against the target rules. Entries whose relative path is invalid for the
// mapping are reported as errors instead of being collected.
Manifest collect_mapping_manifest(const core::MappingRange& range, const std::string& root,
                                  const std::vector<std::string>& scope_exclusions = {},
                                  const core::PathRules& target_rules = core::PathRules::windows(),
                                  const ManifestScanLimits& limits = {}, const ManifestProgressFn& progress = {},
                                  const ScanCancelFn& cancelled = {});

// Joins a mapping's relative root onto the material space root. Exposed because
// the scan, the executor and the preview all have to agree on the same absolute
// directory before a single file is touched.
std::string mapping_absolute_root(const std::string& data_space_root,
                                  const std::string& relative_root);

// Normalises an exclusion list written either inside the mapping or in the
// coordinates of the whole material space, so both spellings behave the same.
// `range.source_relative` supplies the mapping's own prefix.
std::vector<std::string> normalized_exclusions(const std::vector<std::string>& exclusions,
                                               const std::string& mapping_relative_root);

// True when `relative_path` equals an excluded path or lies below one.
bool is_excluded_path(const std::string& relative_path,
                      const std::vector<std::string>& normalized_exclusions);

}  // namespace stsync::desktop
