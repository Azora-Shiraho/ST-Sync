#include "stsync/core/tavern_layout.hpp"

#include <algorithm>

namespace stsync::core {
namespace {

std::string canonical_relative(std::string_view raw) {
    std::string text;
    text.reserve(raw.size());
    bool previous_separator = true;  // also drops a leading separator
    for (const char character : raw) {
        if (character == '\\' || character == '/') {
            if (!previous_separator) {
                text.push_back('/');
            }
            previous_separator = true;
            continue;
        }
        text.push_back(character);
        previous_separator = false;
    }
    while (!text.empty() && text.back() == '/') {
        text.pop_back();
    }
    return text;
}

std::vector<std::string> split_components(const std::string& path) {
    std::vector<std::string> components;
    std::string current;
    for (const char character : path) {
        if (character == '/') {
            if (!current.empty()) {
                components.push_back(current);
            }
            current.clear();
            continue;
        }
        current.push_back(character);
    }
    if (!current.empty()) {
        components.push_back(current);
    }
    return components;
}

std::string join(const std::vector<std::string>& components, std::size_t count) {
    std::string text;
    for (std::size_t index = 0; index < count; ++index) {
        if (index != 0) {
            text.push_back('/');
        }
        text += components[index];
    }
    return text;
}

std::string join_all(const std::vector<std::string>& components) {
    return join(components, components.size());
}

bool contains(const std::vector<LayoutMarker>& markers, LayoutMarker marker) {
    return std::find(markers.begin(), markers.end(), marker) != markers.end();
}

bool is_managed_directory(const std::vector<LayoutMarker>& markers) {
    return contains(markers, LayoutMarker::kDependencyTree) ||
           contains(markers, LayoutMarker::kGitWorktree) ||
           contains(markers, LayoutMarker::kSyncMetadata) ||
           contains(markers, LayoutMarker::kSyncReport);
}

bool is_launcher_directory(const std::vector<LayoutMarker>& markers) {
    return contains(markers, LayoutMarker::kLauncherScript) ||
           contains(markers, LayoutMarker::kLauncherWindows);
}

// The entry file is required for a runnable instance. A manifest plus served
// assets and a data root is accepted as a weaker signal so custom layouts, where
// the entry name differs, still reach the candidate list for the user to confirm.
bool looks_like_tavern(const std::vector<LayoutMarker>& markers) {
    if (contains(markers, LayoutMarker::kServerEntry) ||
        contains(markers, LayoutMarker::kOfficialPackage)) {
        return true;
    }
    return contains(markers, LayoutMarker::kPackageManifest) &&
           contains(markers, LayoutMarker::kPublicAssets) &&
           contains(markers, LayoutMarker::kDataRoot);
}

int confidence_of(const std::vector<LayoutMarker>& markers) {
    int confidence = 0;
    if (contains(markers, LayoutMarker::kServerEntry)) {
        confidence += 40;
    }
    if (contains(markers, LayoutMarker::kOfficialPackage)) {
        confidence += 30;
    } else if (contains(markers, LayoutMarker::kPackageManifest)) {
        confidence += 10;
    }
    if (contains(markers, LayoutMarker::kPublicAssets)) {
        confidence += 10;
    }
    if (contains(markers, LayoutMarker::kDataRoot)) {
        confidence += 10;
    }
    if (contains(markers, LayoutMarker::kConfigFile)) {
        confidence += 5;
    }
    if (contains(markers, LayoutMarker::kDefaultConfig)) {
        confidence += 5;
    }
    return confidence;
}

std::string display_name_of(const std::vector<std::string>& components, const std::string& package_name) {
    if (!components.empty()) {
        return components.back();
    }
    return package_name;
}

struct PreparedObservation {
    std::string path;
    std::vector<std::string> components;
    const DirectoryObservation* source{nullptr};
};

}  // namespace

const char* to_string(LayoutMarker marker) {
    switch (marker) {
        case LayoutMarker::kServerEntry:
            return "server_entry";
        case LayoutMarker::kPackageManifest:
            return "package_manifest";
        case LayoutMarker::kOfficialPackage:
            return "official_package";
        case LayoutMarker::kPublicAssets:
            return "public_assets";
        case LayoutMarker::kDataRoot:
            return "data_root";
        case LayoutMarker::kDefaultUser:
            return "default_user";
        case LayoutMarker::kConfigFile:
            return "config_file";
        case LayoutMarker::kDefaultConfig:
            return "default_config";
        case LayoutMarker::kGitWorktree:
            return "git_worktree";
        case LayoutMarker::kDependencyTree:
            return "dependency_tree";
        case LayoutMarker::kLauncherScript:
            return "launcher_script";
        case LayoutMarker::kLauncherWindows:
            return "launcher_windows";
        case LayoutMarker::kSyncMetadata:
            return "sync_metadata";
        case LayoutMarker::kSyncReport:
            return "sync_report";
        case LayoutMarker::kUnknown:
        default:
            return "unknown";
    }
}

const char* to_string(LayoutKind kind) {
    switch (kind) {
        case LayoutKind::kTavernDirect:
            return "tavern_direct";
        case LayoutKind::kTavernInLauncher:
            return "tavern_in_launcher";
        case LayoutKind::kLauncherRoot:
            return "launcher_root";
        case LayoutKind::kMaterialSpace:
            return "material_space";
        case LayoutKind::kUnknown:
        default:
            return "unknown";
    }
}

const char* to_string(DetectionNote note) {
    switch (note) {
        case DetectionNote::kUnreadableDirectory:
            return "unreadable_directory";
        case DetectionNote::kSkippedManagedDirectory:
            return "skipped_managed_directory";
        case DetectionNote::kMissingEntry:
            return "missing_entry";
        case DetectionNote::kMultipleCandidates:
            return "multiple_candidates";
    }
    return "unknown";
}

const char* to_string(ExclusionReason reason) {
    switch (reason) {
        case ExclusionReason::kSyncMetadata:
            return "sync_metadata";
        case ExclusionReason::kSyncReport:
            return "sync_report";
        case ExclusionReason::kGitWorktree:
            return "git_worktree";
        case ExclusionReason::kRebuildableCache:
            return "rebuildable_cache";
        case ExclusionReason::kDependencyTree:
            return "dependency_tree";
    }
    return "unknown";
}

const TavernCandidate* DetectionResult::primary() const {
    return candidates.empty() ? nullptr : &candidates.front();
}

const TavernCandidate* DetectionResult::find(std::string_view relative_path) const {
    const std::string wanted = canonical_relative(relative_path);
    for (const TavernCandidate& candidate : candidates) {
        if (candidate.relative_path == wanted) {
            return &candidate;
        }
    }
    return nullptr;
}

bool DetectionResult::has_note(DetectionNote note) const {
    return std::any_of(notes.begin(), notes.end(),
                       [note](const DetectionNoteRecord& record) { return record.note == note; });
}

DetectionResult detect_tavern_layout(const std::vector<DirectoryObservation>& observations,
                                     const DetectOptions& options) {
    DetectionResult result;

    std::vector<PreparedObservation> prepared;
    prepared.reserve(observations.size());
    for (const DirectoryObservation& observation : observations) {
        PreparedObservation item;
        item.path = canonical_relative(observation.relative_path);
        item.components = split_components(item.path);
        item.source = &observation;
        prepared.push_back(item);
    }

    // Deterministic traversal: shallow paths first, then lexicographic.
    std::sort(prepared.begin(), prepared.end(),
              [](const PreparedObservation& left, const PreparedObservation& right) {
                  if (left.components.size() != right.components.size()) {
                      return left.components.size() < right.components.size();
                  }
                  return left.path < right.path;
              });

    std::vector<std::string> launcher_roots;
    std::vector<std::string> tavern_paths;

    for (const PreparedObservation& item : prepared) {
        const DirectoryObservation& observation = *item.source;
        if (options.max_depth != 0 && item.components.size() > options.max_depth) {
            continue;
        }
        if (!observation.readable) {
            result.notes.push_back(DetectionNoteRecord{DetectionNote::kUnreadableDirectory, item.path});
            continue;
        }
        if (options.skip_managed_directories && is_managed_directory(observation.markers)) {
            ++result.skipped_directories;
            result.notes.push_back(
                DetectionNoteRecord{DetectionNote::kSkippedManagedDirectory, item.path});
            continue;
        }
        if (is_launcher_directory(observation.markers)) {
            launcher_roots.push_back(item.path);
        }
        if (!looks_like_tavern(observation.markers)) {
            continue;
        }

        TavernCandidate candidate;
        candidate.relative_path = item.path;
        candidate.display_name = display_name_of(item.components, observation.package_name);
        candidate.version = observation.version;
        candidate.confidence = confidence_of(observation.markers);
        candidate.markers = observation.markers;
        candidate.entry_relative_path =
            contains(observation.markers, LayoutMarker::kServerEntry)
                ? (item.path.empty() ? std::string("server.js") : item.path + "/server.js")
                : std::string{};
        if (candidate.entry_relative_path.empty()) {
            result.notes.push_back(DetectionNoteRecord{DetectionNote::kMissingEntry, item.path});
        }
        tavern_paths.push_back(item.path);
        result.candidates.push_back(std::move(candidate));
    }

    // Launcher association and data root details come from the same observation
    // set, independent of the order directories were reported in.
    for (TavernCandidate& candidate : result.candidates) {
        const std::vector<std::string> components = split_components(candidate.relative_path);
        for (std::size_t depth = 1; depth <= components.size(); ++depth) {
            const std::string ancestor = join(components, components.size() - depth);
            if (std::find(launcher_roots.begin(), launcher_roots.end(), ancestor) !=
                launcher_roots.end()) {
                candidate.kind = LayoutKind::kTavernInLauncher;
                break;
            }
        }
        if (candidate.kind != LayoutKind::kTavernInLauncher) {
            candidate.kind = LayoutKind::kTavernDirect;
        }

        const std::string data_root =
            candidate.relative_path.empty() ? std::string("data") : candidate.relative_path + "/data";
        for (const PreparedObservation& item : prepared) {
            if (item.path == data_root) {
                candidate.has_data_root = true;
            }
            const std::size_t components_size = item.components.size();
            const std::size_t data_depth = split_components(data_root).size();
            if (components_size == data_depth + 1 && join(item.components, data_depth) == data_root) {
                ++candidate.user_directory_count;
            }
        }
    }

    std::sort(result.candidates.begin(), result.candidates.end(),
              [](const TavernCandidate& left, const TavernCandidate& right) {
                  if (left.confidence != right.confidence) {
                      return left.confidence > right.confidence;
                  }
                  return left.relative_path < right.relative_path;
              });

    if (options.max_candidates != 0 && result.candidates.size() > options.max_candidates) {
        result.candidates.resize(options.max_candidates);
    }

    if (!launcher_roots.empty()) {
        std::sort(launcher_roots.begin(), launcher_roots.end(),
                  [](const std::string& left, const std::string& right) {
                      const std::size_t left_depth = split_components(left).size();
                      const std::size_t right_depth = split_components(right).size();
                      if (left_depth != right_depth) {
                          return left_depth < right_depth;
                      }
                      return left < right;
                  });
        result.launcher_root = launcher_roots.front();
    }

    // The material space is the shortest common parent of the candidates that is
    // not a candidate itself; the selected root is reported as an empty string.
    if (!result.candidates.empty()) {
        std::vector<std::string> common = split_components(result.candidates.front().relative_path);
        for (const TavernCandidate& candidate : result.candidates) {
            const std::vector<std::string> components = split_components(candidate.relative_path);
            std::size_t shared = 0;
            while (shared < common.size() && shared < components.size() &&
                   common[shared] == components[shared]) {
                ++shared;
            }
            common.resize(shared);
        }
        // A launcher is an object of its own inside the material space, so a
        // launcher that contains every candidate does not become the space root.
        const std::vector<std::string> launcher_components = split_components(result.launcher_root);
        if (!launcher_components.empty() && common.size() >= launcher_components.size() &&
            std::equal(launcher_components.begin(), launcher_components.end(), common.begin())) {
            common.resize(launcher_components.size() - 1);
        }
        while (!common.empty()) {
            const std::string candidate_path = join_all(common);
            const bool is_candidate =
                std::find(tavern_paths.begin(), tavern_paths.end(), candidate_path) !=
                tavern_paths.end();
            if (!is_candidate) {
                break;
            }
            common.pop_back();
        }
        result.material_space_root = join_all(common);
    }

    if (result.candidates.size() > 1) {
        result.notes.push_back(DetectionNoteRecord{
            DetectionNote::kMultipleCandidates, result.candidates.front().relative_path});
    }
    return result;
}

std::vector<ExclusionRule> default_exclusion_rules() {
    // One source for both ends: the sync management content, the reports, local
    // version management state, regenerable caches and target-specific
    // dependencies.
    return {
        ExclusionRule{".stsync", ExclusionReason::kSyncMetadata},
        ExclusionRule{"_sync-report", ExclusionReason::kSyncReport},
        ExclusionRule{".git", ExclusionReason::kGitWorktree},
        ExclusionRule{"__pycache__", ExclusionReason::kRebuildableCache},
        ExclusionRule{".cache", ExclusionReason::kRebuildableCache},
        ExclusionRule{"node_modules", ExclusionReason::kDependencyTree},
        ExclusionRule{"backups", ExclusionReason::kRebuildableCache},
        ExclusionRule{"vectors", ExclusionReason::kRebuildableCache},
        ExclusionRule{"thumbnails", ExclusionReason::kRebuildableCache},
        ExclusionRule{"_storage", ExclusionReason::kRebuildableCache},
    };
}

namespace {

bool is_tavern_user_cache_pattern(std::string_view pattern) {
    return pattern == "backups" || pattern == "vectors" || pattern == "thumbnails" || pattern == "_storage";
}

bool is_under_program_source_tree(const std::vector<std::string>& components, std::size_t match_index) {
    for (std::size_t i = 0; i < match_index; ++i) {
        if (components[i] == "data") {
            return false;
        }
        if (components[i] == "src" || components[i] == "public") {
            return true;
        }
    }
    return false;
}

bool matches_rule(std::string_view path, const ExclusionRule& rule) {
    if (rule.pattern.empty()) {
        return false;
    }
    const std::vector<std::string> components = split_components(std::string(path));
    if (rule.pattern.back() == '*') {
        const std::string name = rule.pattern.substr(0, rule.pattern.size() - 1);
        for (const std::string& component : components) {
            if (component.rfind(name, 0) == 0) {
                return true;
            }
        }
        return false;
    }
    const std::string canonical = canonical_relative(path);
    if (canonical == rule.pattern) {
        return true;
    }
    if (canonical.size() > rule.pattern.size() &&
        canonical.compare(0, rule.pattern.size(), rule.pattern) == 0 &&
        canonical[rule.pattern.size()] == '/') {
        return true;
    }
    // A management directory nested anywhere inside the range is excluded with
    // its contents, except SillyTavern program source/asset trees (src/, public/)
    // where directories like src/vectors or public/scripts/extensions/vectors
    // are application code rather than rebuildable user caches.
    const bool user_cache_rule =
        rule.reason == ExclusionReason::kRebuildableCache && is_tavern_user_cache_pattern(rule.pattern);
    for (std::size_t i = 0; i < components.size(); ++i) {
        if (components[i] == rule.pattern) {
            if (user_cache_rule && is_under_program_source_tree(components, i)) {
                continue;
            }
            return true;
        }
    }
    return false;
}

}  // namespace

bool is_excluded(std::string_view relative_path, const std::vector<ExclusionRule>& rules) {
    return std::any_of(rules.begin(), rules.end(), [relative_path](const ExclusionRule& rule) {
        return matches_rule(relative_path, rule);
    });
}

std::vector<std::string> filter_excluded(const std::vector<std::string>& paths,
                                         const std::vector<ExclusionRule>& rules) {
    std::vector<std::string> kept;
    kept.reserve(paths.size());
    for (const std::string& path : paths) {
        if (!is_excluded(path, rules)) {
            kept.push_back(path);
        }
    }
    return kept;
}

}  // namespace stsync::core