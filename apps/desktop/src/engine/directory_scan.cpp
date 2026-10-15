#include "engine/directory_scan.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>

#include "engine/toolchain.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

// Names compiled in from the official SillyTavern repository and its Windows and
// POSIX start scripts (see docs/shared/仓库与安装目录设计.md and the reference
// research kept in the workspace). A directory name is never used here: these are
// file names inside the selected tree.
constexpr const char* kServerEntry = "server.js";
constexpr const char* kPackageManifest = "package.json";
constexpr const char* kStartScript = "start.sh";
constexpr const char* kStartBatch = "Start.bat";
constexpr const char* kUpdateBatch = "UpdateAndStart.bat";
constexpr const char* kPublicAssets = "public";
constexpr const char* kDataRoot = "data";
constexpr const char* kDefaultUser = "default-user";
constexpr const char* kConfigFile = "config.yaml";
constexpr const char* kDefaultConfig = "default";
constexpr const char* kGitWorktree = ".git";
constexpr const char* kDependencyTree = "node_modules";
constexpr const char* kSyncMetadata = ".stsync";
constexpr const char* kSyncReport = "_sync-report";
constexpr const char* kOfficialPackageName = "sillytavern";

bool name_equals(const std::string& name, const char* expected) {
    return name == expected;
}

bool name_equals_ignore_case(const std::string& name, const char* expected) {
    const std::size_t length = std::char_traits<char>::length(expected);
    if (name.size() != length) {
        return false;
    }
    for (std::size_t index = 0; index < length; ++index) {
        const auto left = static_cast<unsigned char>(name[index]);
        const auto right = static_cast<unsigned char>(expected[index]);
        if (std::tolower(left) != std::tolower(right)) {
            return false;
        }
    }
    return true;
}

std::string to_utf8(const fs::path& path) {
    return path_to_utf8(path);
}

std::filesystem::path from_utf8(const std::string& text) {
    return path_from_utf8(text);
}

std::uintmax_t file_size_of(const fs::directory_entry& entry) {
    std::error_code code;
    const std::uintmax_t size = entry.file_size(code);
    return code ? 0 : size;
}

// Reads only the beginning of a file: a package manifest is small, but a wrong
// file name could point at something huge.
std::string read_prefix(const fs::path& file, std::size_t limit, bool* ok) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        *ok = false;
        return {};
    }
    std::string text;
    text.resize(limit);
    stream.read(text.data(), static_cast<std::streamsize>(limit));
    text.resize(static_cast<std::size_t>(stream.gcount()));
    *ok = true;
    return text;
}

// Minimal reader for the two manifest fields the profile keeps. It takes the
// first occurrence of each key, which is enough for package.json and avoids
// pulling a full JSON parser into a module that only needs two strings.
bool extract_json_string(const std::string& text, const std::string& key, std::string* output) {
    const std::string needle = "\"" + key + "\"";
    const std::size_t key_at = text.find(needle);
    if (key_at == std::string::npos) {
        return false;
    }
    const std::size_t colon = text.find(':', key_at + needle.size());
    if (colon == std::string::npos) {
        return false;
    }
    std::size_t quote = colon + 1;
    while (quote < text.size() && (text[quote] == ' ' || text[quote] == '\t' ||
                                   text[quote] == '\r' || text[quote] == '\n')) {
        ++quote;
    }
    if (quote >= text.size() || text[quote] != '"') {
        return false;
    }
    ++quote;
    std::string value;
    bool escaped = false;
    for (std::size_t index = quote; index < text.size(); ++index) {
        const char character = text[index];
        if (escaped) {
            value.push_back(character);
            escaped = false;
            continue;
        }
        if (character == '\\') {
            escaped = true;
            continue;
        }
        if (character == '"') {
            *output = value;
            return true;
        }
        value.push_back(character);
    }
    return false;
}

std::string join_relative(const std::string& parent, const std::string& name) {
    return parent.empty() ? name : parent + "/" + name;
}

// Marker of a directory this walk does not descend into. The core treats a
// directory carrying one of these markers as local management data and skips it,
// so a tavern that contains a `.git` or `node_modules` directory still becomes a
// candidate: the marker belongs to that directory, never to its parent.
std::optional<core::LayoutMarker> managed_marker_of(const std::string& name) {
    if (name == kGitWorktree) {
        return core::LayoutMarker::kGitWorktree;
    }
    if (name == kDependencyTree) {
        return core::LayoutMarker::kDependencyTree;
    }
    if (name == kSyncMetadata) {
        return core::LayoutMarker::kSyncMetadata;
    }
    if (name == kSyncReport) {
        return core::LayoutMarker::kSyncReport;
    }
    return std::nullopt;
}

}  // namespace

const char* to_string(ScanNoteKind kind) {
    switch (kind) {
        case ScanNoteKind::kUnreadable:
            return "unreadable";
        case ScanNoteKind::kSkippedManaged:
            return "skipped_managed";
        case ScanNoteKind::kSkippedSymlink:
            return "skipped_symlink";
        case ScanNoteKind::kDepthLimited:
            return "depth_limited";
        case ScanNoteKind::kEntryLimit:
            return "entry_limit";
    }
    return "unknown";
}

std::size_t ScanResult::unreadable_count() const {
    std::size_t count = 0;
    for (const ScannedDirectory& directory : directories) {
        if (!directory.readable) {
            ++count;
        }
    }
    return count;
}

bool read_package_manifest(const std::filesystem::path& file, std::string* package_name,
                           std::string* version) {
    bool ok = false;
    const std::string text = read_prefix(file, 262144, &ok);
    if (!ok) {
        return false;
    }
    bool found = false;
    if (package_name != nullptr) {
        found = extract_json_string(text, "name", package_name) || found;
    }
    if (version != nullptr) {
        found = extract_json_string(text, "version", version) || found;
    }
    return found;
}

ScanResult scan_directory_tree(const std::filesystem::path& root, const ScanOptions& options) {    ScanResult result;
    result.root = to_utf8(root);

    std::error_code code;
    if (!fs::exists(root, code) || code) {
        result.root_readable = false;
        result.notes.push_back(
            {ScanNoteKind::kUnreadable, {}, "目录不存在或不可访问：" + result.root + "。"});
        return result;
    }
    if (!fs::is_directory(root, code) || code) {
        result.root_readable = false;
        result.notes.push_back(
            {ScanNoteKind::kUnreadable, {}, "所选路径不是目录：" + result.root + "。"});
        return result;
    }

    std::vector<std::string> skip = options.skip_directories;
    // Local management data never carries tavern markers, and skipping it keeps
    // the scan bounded on a real installation.
    for (const char* name : {kDependencyTree, kGitWorktree, kSyncMetadata, kSyncReport}) {
        const std::string text(name);
        if (std::find(skip.begin(), skip.end(), text) == skip.end()) {
            skip.push_back(text);
        }
    }

    struct PendingDirectory {
        fs::path absolute;
        std::string relative;
        std::size_t depth;
    };

    std::vector<PendingDirectory> queue;
    queue.push_back({root, std::string(), 0});

    while (!queue.empty()) {
        if (result.directories.size() >= options.limits.max_directories) {
            result.notes.push_back({ScanNoteKind::kEntryLimit, {},
                                    "目录数量超过上限 " +
                                        std::to_string(options.limits.max_directories) + "。"});
            break;
        }
        if (options.cancelled && options.cancelled()) {
            result.cancelled = true;
            break;
        }

        const PendingDirectory current = queue.front();
        queue.erase(queue.begin());
        if (options.progress && !options.progress(current.relative, result.directories.size())) {
            result.cancelled = true;
            break;
        }

        ScannedDirectory directory;
        directory.relative_path = current.relative;

        std::error_code iterate_code;
        // No skip_permission_denied here: that option makes a denied directory
        // look like an empty one, and an empty directory is indistinguishable
        // from a directory the user has content in but this process cannot read.
        // Letting the constructor report the error keeps "cannot read" separate
        // from "empty", which is what the sync plan needs.
        fs::directory_iterator iterator(current.absolute, iterate_code);
        if (iterate_code) {
            directory.readable = false;
            directory.unreadable_reason = "无法读取目录：" + to_utf8(current.absolute) + "。";
            result.notes.push_back(
                {ScanNoteKind::kUnreadable, current.relative, directory.unreadable_reason});
            result.directories.push_back(std::move(directory));
            continue;
        }

        std::vector<DirectoryEntryObservation> entries;
        std::vector<PendingDirectory> subdirectories;
        std::error_code entry_code;
        for (const fs::directory_entry& entry : iterator) {
            entry_code.clear();
            const std::string name = to_utf8(entry.path().filename());
            DirectoryEntryObservation observation;
            observation.name = name;
            observation.is_symlink = entry.is_symlink(entry_code) && !entry_code;
            const bool is_directory = entry.is_directory(entry_code) && !entry_code;
            observation.is_directory = is_directory;
            if (!is_directory) {
                observation.size = file_size_of(entry);
                result.file_count += 1;
                result.byte_count += observation.size;
            }

            if (observation.is_symlink && is_directory && !options.follow_symlinks) {
                result.notes.push_back({ScanNoteKind::kSkippedSymlink, join_relative(current.relative, name),
                                        "跳过符号链接目录，避免循环：" + name + "。"});
                entries.push_back(observation);
                continue;
            }

            if (is_directory && std::find(skip.begin(), skip.end(), name) != skip.end()) {
                result.notes.push_back({ScanNoteKind::kSkippedManaged, join_relative(current.relative, name),
                                        "跳过本地管理目录：" + name + "。"});
                entries.push_back(observation);
                // The skipped directory still gets one observation of its own, so
                // the core sees the management marker on that directory instead of
                // on the tavern that contains it.
                ScannedDirectory skipped;
                skipped.relative_path = join_relative(current.relative, name);
                const std::optional<core::LayoutMarker> marker = managed_marker_of(name);
                if (marker.has_value()) {
                    skipped.markers.push_back(*marker);
                }
                result.directories.push_back(std::move(skipped));
                continue;
            }

            if (is_directory && !observation.is_symlink) {
                if (current.depth + 1 > options.limits.max_depth) {
                    result.notes.push_back({ScanNoteKind::kDepthLimited, join_relative(current.relative, name),
                                            "目录深度超过上限 " +
                                                std::to_string(options.limits.max_depth) + "。"});
                } else {
                    subdirectories.push_back(
                        {entry.path(), join_relative(current.relative, name), current.depth + 1});
                }
            }

            entries.push_back(observation);
            if (entries.size() >= options.limits.max_entries_per_directory) {
                result.notes.push_back(
                    {ScanNoteKind::kEntryLimit, current.relative,
                     "目录内条目超过上限 " +
                         std::to_string(options.limits.max_entries_per_directory) +
                         "，其余条目未读取。"});
                break;
            }
        }

        std::sort(entries.begin(), entries.end(),
                  [](const DirectoryEntryObservation& left, const DirectoryEntryObservation& right) {
                      return left.name < right.name;
                  });
        std::sort(subdirectories.begin(), subdirectories.end(),
                  [](const PendingDirectory& left, const PendingDirectory& right) {
                      return left.relative < right.relative;
                  });
        directory.entries = std::move(entries);
        result.directories.push_back(std::move(directory));
        for (PendingDirectory& child : subdirectories) {
            queue.push_back(std::move(child));
        }
    }

    // A root that could not be read at all must not look like an empty space.
    if (!result.directories.empty() && !result.directories.front().readable) {
        result.root_readable = false;
    }
    return result;
}

std::vector<core::DirectoryObservation> to_directory_observations(const ScanResult& scan) {
    using core::LayoutMarker;

    // Directories are indexed by relative path so a nested marker lookup does not
    // rescan the whole result for every directory.
    std::vector<std::pair<std::string, const ScannedDirectory*>> index;
    index.reserve(scan.directories.size());
    for (const ScannedDirectory& directory : scan.directories) {
        index.emplace_back(directory.relative_path, &directory);
    }
    const auto find_directory = [&index](const std::string& relative) -> const ScannedDirectory* {
        for (const auto& entry : index) {
            if (entry.first == relative) {
                return entry.second;
            }
        }
        return nullptr;
    };

    std::vector<core::DirectoryObservation> observations;
    observations.reserve(scan.directories.size());

    for (const ScannedDirectory& directory : scan.directories) {
        core::DirectoryObservation observation;
        observation.relative_path = directory.relative_path;
        observation.readable = directory.readable;
        observation.markers = directory.markers;
        if (!directory.readable) {
            observations.push_back(std::move(observation));
            continue;
        }

        for (const DirectoryEntryObservation& entry : directory.entries) {
            if (!entry.is_directory) {
                if (name_equals(entry.name, kServerEntry)) {
                    observation.markers.push_back(LayoutMarker::kServerEntry);
                } else if (name_equals(entry.name, kPackageManifest)) {
                    observation.markers.push_back(LayoutMarker::kPackageManifest);
                    std::string package_name;
                    std::string version;
                    const fs::path manifest = path_from_utf8(scan.root) /
                                              path_from_utf8(directory.relative_path) /
                                              path_from_utf8(entry.name);
                    if (read_package_manifest(manifest, &package_name, &version)) {
                        observation.package_name = package_name;
                        observation.version = version;
                        if (package_name == kOfficialPackageName) {
                            observation.markers.push_back(LayoutMarker::kOfficialPackage);
                        }
                    }
                } else if (name_equals(entry.name, kConfigFile)) {
                    observation.markers.push_back(LayoutMarker::kConfigFile);
                } else if (name_equals(entry.name, kStartScript)) {
                    observation.markers.push_back(LayoutMarker::kLauncherScript);
                } else if (name_equals_ignore_case(entry.name, kStartBatch) ||
                           name_equals_ignore_case(entry.name, kUpdateBatch)) {
                    observation.markers.push_back(LayoutMarker::kLauncherWindows);
                }
                continue;
            }

            if (name_equals(entry.name, kPublicAssets)) {
                observation.markers.push_back(LayoutMarker::kPublicAssets);
            } else if (name_equals(entry.name, kDataRoot)) {
                observation.markers.push_back(LayoutMarker::kDataRoot);
            } else if (name_equals(entry.name, kDefaultConfig)) {
                observation.markers.push_back(LayoutMarker::kDefaultConfig);
            }
        }

        // The bundled default user directory sits one level below the data root,
        // so its marker belongs to the instance that owns that data root.
        const ScannedDirectory* data_directory =
            find_directory(join_relative(directory.relative_path, kDataRoot));
        if (data_directory != nullptr && data_directory->readable) {
            for (const DirectoryEntryObservation& entry : data_directory->entries) {
                if (entry.is_directory && name_equals(entry.name, kDefaultUser)) {
                    observation.markers.push_back(LayoutMarker::kDefaultUser);
                    break;
                }
            }
        }

        observations.push_back(std::move(observation));
    }

    return observations;
}

std::vector<std::string> scan_relative_paths(const ScanResult& scan) {
    std::vector<std::string> paths;
    for (const ScannedDirectory& directory : scan.directories) {
        if (!directory.relative_path.empty()) {
            paths.push_back(directory.relative_path);
        }
        for (const DirectoryEntryObservation& entry : directory.entries) {
            paths.push_back(join_relative(directory.relative_path, entry.name));
        }
    }
    return paths;
}

}  // namespace stsync::desktop
