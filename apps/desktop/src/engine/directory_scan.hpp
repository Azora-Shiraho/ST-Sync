#pragma once

// Directory scan: the platform observation layer for tavern detection.
//
// The core decides what a directory is; this module only reports what is there.
// It walks a selected root with a bounded depth, reads the manifests and entry
// names the core recognises, and reports unreadable directories instead of
// failing the whole scan. It is Qt free, so the DG1 scenarios run without a
// window.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {

struct DirectoryEntryObservation {
    std::string name;      // leaf name as stored on disk
    bool is_directory{false};
    bool is_symlink{false};
    std::uintmax_t size{0};
};

// One directory of the walked tree, in the format the core consumes.
struct ScannedDirectory {
    std::string relative_path;  // relative to the scan root, '/' separated
    std::vector<DirectoryEntryObservation> entries;
    // Markers that do not come from the entry listing: a directory the walk
    // skips still reports what it is, so the core sees the management marker on
    // that directory instead of on its parent.
    std::vector<core::LayoutMarker> markers;
    bool readable{true};
    std::string unreadable_reason;  // Simplified Chinese, for the interface
};

// A directory the scan stopped at or skipped, with the reason to show.
enum class ScanNoteKind : std::uint8_t {
    kUnreadable = 0,
    kSkippedManaged,
    kSkippedSymlink,
    kDepthLimited,
    kEntryLimit,
};

const char* to_string(ScanNoteKind kind);

struct ScanNote {
    ScanNoteKind kind{ScanNoteKind::kUnreadable};
    std::string relative_path;
    std::string detail;
};

struct ScanLimits {
    std::size_t max_depth{4};
    std::size_t max_entries_per_directory{4000};
    std::size_t max_directories{6000};
    std::size_t max_manifest_bytes{262144};  // manifests above this are ignored
};

struct ScanResult {
    std::string root;
    std::vector<ScannedDirectory> directories;
    std::vector<ScanNote> notes;
    std::size_t file_count{0};
    std::size_t byte_count{0};
    bool cancelled{false};
    bool root_readable{true};

    bool ok() const { return root_readable && !cancelled; }
    std::size_t unreadable_count() const;
};

// Called for every directory the scan is about to read, so a caller can show
// progress and cancel. Returning false stops the scan; the result is marked
// cancelled and keeps what was read so far.
using ScanProgress = std::function<bool(const std::string& relative_path, std::size_t directory_index)>;
using ScanCancel = std::function<bool()>;

struct ScanOptions {
    ScanLimits limits;
    // Never descend into these directories. They are local management data, so
    // detection does not need their contents; the core also excludes them.
    std::vector<std::string> skip_directories;
    ScanProgress progress;
    ScanCancel cancelled;
    bool follow_symlinks{false};
};

// Reads the tree below `root`. A missing or unreadable root is reported through
// the result instead of throwing.
ScanResult scan_directory_tree(const std::filesystem::path& root, const ScanOptions& options = {});

// Turns a scan result into the observations the core detection consumes. Entry
// names are compared against the manifest and entry names compiled into the
// core; unknown files never produce a marker.
std::vector<core::DirectoryObservation> to_directory_observations(const ScanResult& scan);

// Every relative file and directory path of the scan, in walk order. Used for
// scope classification and previews.
std::vector<std::string> scan_relative_paths(const ScanResult& scan);

// Reads one manifest for its package name and version. Returns false when the
// file is missing, too large or not a manifest.
bool read_package_manifest(const std::filesystem::path& file, std::string* package_name,
                           std::string* version);

}  // namespace stsync::desktop
