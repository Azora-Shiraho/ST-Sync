#include "engine/manifest.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <vector>

#include "engine/toolchain.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

// The scan reports the default excluded directory names through the shared core
// rules, so a dependency tree or a version control directory below the mapping
// root never becomes sync content and both ends agree on why.
bool path_is_excluded(const std::string& relative_path) {
    return core::is_excluded(relative_path, core::default_exclusion_rules());
}

// The rule name behind an exclusion, so the interface can say which rule matched
// instead of only "excluded".
std::string matched_rule_name(const std::string& relative_path) {
    for (const core::ExclusionRule& rule : core::default_exclusion_rules()) {
        if (core::is_excluded(relative_path, {rule})) {
            return rule.pattern;
        }
    }
    return {};
}

std::string join_relative(const std::string& parent, const std::string& name) {
    if (parent.empty()) {
        return name;
    }
    return parent + "/" + name;
}

// Component-wise prefix test. "data" excludes "data" and "data/x" but never
// "database".
bool is_below_or_equal(const std::string& path, const std::string& prefix) {
    if (prefix.empty()) {
        return false;
    }
    if (path == prefix) {
        return true;
    }
    if (path.size() <= prefix.size()) {
        return false;
    }
    return path.compare(0, prefix.size(), prefix) == 0 && path[prefix.size()] == '/';
}

std::string trim_slashes(std::string text) {
    while (!text.empty() && (text.front() == '/' || text.front() == '\\')) {
        text.erase(text.begin());
    }
    while (!text.empty() && (text.back() == '/' || text.back() == '\\')) {
        text.pop_back();
    }
    return text;
}

void replace_backslashes(std::string& text) {
    for (char& character : text) {
        if (character == '\\') {
            character = '/';
        }
    }
}

bool hash_file(const fs::path& file, std::size_t max_bytes, std::string* hex,
               std::uint64_t* size_bytes, std::string* error, const ScanCancelFn& cancelled) {
    std::error_code code;
    const std::uintmax_t size = fs::file_size(file, code);
    if (code) {
        if (error != nullptr) {
            *error = "无法读取文件大小: " + path_to_utf8(file);
        }
        return false;
    }
    if (size > max_bytes) {
        if (error != nullptr) {
            *error = "文件超过扫描上限: " + path_to_utf8(file);
        }
        return false;
    }

    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        if (error != nullptr) {
            *error = "无法打开文件: " + path_to_utf8(file);
        }
        return false;
    }

    core::Sha256 hasher;
    std::vector<char> buffer(1u << 20);
    std::uint64_t read_total = 0;
    while (stream) {
        if (cancelled && cancelled()) {
            if (error) *error = "扫描已取消";
            return false;
        }
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = stream.gcount();
        if (got <= 0) {
            break;
        }
        hasher.update(buffer.data(), static_cast<std::size_t>(got));
        read_total += static_cast<std::uint64_t>(got);
        if (read_total > max_bytes) {
            if (error) *error = "文件在扫描时增长超过上限";
            return false;
        }
    }
    if (stream.bad()) {
        if (error != nullptr) {
            *error = "读取文件时出错: " + path_to_utf8(file);
        }
        return false;
    }

    *hex = core::to_lower_hex(hasher.finish());
    *size_bytes = read_total;
    return true;
}

std::uint64_t mtime_ns_of(const fs::directory_entry& entry) {
    std::error_code code;
    const fs::file_time_type time = entry.last_write_time(code);
    if (code) {
        return 0;
    }
    // The stored value is a hint for display and for change detection, never a
    // comparison key, so a coarse conversion is enough and keeps the whole
    // desktop layer free of a clock dependency.
    const auto since_epoch = time.time_since_epoch();
    const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count();
    return nanos > 0 ? static_cast<std::uint64_t>(nanos) : 0;
}

}  // namespace

const char* to_string(ManifestEntryKind kind) {
    switch (kind) {
        case ManifestEntryKind::kFile:
            return "file";
        case ManifestEntryKind::kUnknown:
            return "unknown";
    }
    return "unknown";
}

const char* to_string(ManifestExclusionReason reason) {
    switch (reason) {
        case ManifestExclusionReason::kDefaultRule:
            return "default_rule";
        case ManifestExclusionReason::kMappingExclusion:
            return "mapping_exclusion";
    }
    return "unknown";
}

const ManifestEntry* Manifest::find(const std::string& path) const {
    for (const ManifestEntry& entry : entries) {
        if (entry.path == path) {
            return &entry;
        }
    }
    return nullptr;
}

std::string mapping_absolute_root(const std::string& data_space_root,
                                  const std::string& relative_root) {
    // Only trim trailing separators: leading separators carry the absolute
    // POSIX or Windows UNC root. Keep single-slash and drive-root separators.
    std::string root = data_space_root;
    while (root.size() > 1 && (root.back() == '/' || root.back() == '\\')) {
        if (root.size() == 3 && root[1] == ':') {
            break;
        }
        root.pop_back();
    }
    const std::string relative = trim_slashes(relative_root);
    if (relative.empty()) {
        return root;
    }
    if (root.empty()) {
        return relative;
    }
    const char last = root.back();
    if (last == '/' || last == '\\') {
        return root + relative;
    }
#if defined(_WIN32)
    return root + "\\" + relative;
#else
    return root + "/" + relative;
#endif
}

std::vector<std::string> normalized_exclusions(const std::vector<std::string>& exclusions,
                                               const std::string& mapping_relative_root) {
    const std::string prefix = trim_slashes(mapping_relative_root);
    std::vector<std::string> result;
    for (const std::string& raw : exclusions) {
        std::string candidate = trim_slashes(raw);
        replace_backslashes(candidate);
        if (candidate.empty()) {
            continue;
        }
        // An exclusion written in the coordinates of the whole material space
        // carries the mapping prefix; one written inside the mapping does not.
        // Both become a mapping relative path here.
        if (!prefix.empty() && candidate.compare(0, prefix.size(), prefix) == 0 &&
            (candidate.size() == prefix.size() || candidate[prefix.size()] == '/')) {
            candidate = trim_slashes(candidate.substr(prefix.size()));
        }
        if (candidate.empty()) {
            continue;
        }
        result.push_back(candidate);
    }
    std::sort(result.begin(), result.end());
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

bool is_excluded_path(const std::string& relative_path,
                      const std::vector<std::string>& normalized_exclusions) {
    std::string candidate = relative_path;
    replace_backslashes(candidate);
    candidate = trim_slashes(candidate);
    for (const std::string& exclusion : normalized_exclusions) {
        if (is_below_or_equal(candidate, exclusion)) {
            return true;
        }
    }
    return false;
}

Manifest collect_manifest(const std::string& root, const std::string& mapping_id,
                          const ManifestScanLimits& limits, const ManifestProgressFn& progress,
                          const ScanCancelFn& cancelled) {
    Manifest manifest;
    manifest.root = root;
    manifest.mapping_id = mapping_id;

    const fs::path root_path = path_from_utf8(root);
    std::error_code code;
    if (!fs::exists(root_path, code) || !fs::is_directory(root_path, code)) {
        manifest.errors.push_back("目录不存在或不是目录: " + root);
        return manifest;
    }

    struct Pending {
        fs::path absolute;
        std::string relative;
        std::size_t depth{0};
    };

    std::vector<Pending> queue;
    queue.push_back(Pending{root_path, std::string{}, 0});

    while (!queue.empty()) {
        if (cancelled && cancelled()) {
            manifest.truncated = true;
            manifest.errors.push_back("扫描已取消");
            break;
        }
        const Pending current = queue.back();
        queue.pop_back();

        if (current.depth > limits.max_depth) {
            manifest.truncated = true;
            manifest.errors.push_back("目录深度超过上限: " +
                                      (current.relative.empty() ? std::string(".") : current.relative));
            continue;
        }

        std::error_code iterate_code;
        fs::directory_iterator iterator(current.absolute, iterate_code);
        if (iterate_code) {
            if (manifest.errors.size() < limits.max_errors) {
                manifest.errors.push_back("无法读取目录: " +
                                          (current.relative.empty() ? root : current.relative));
            }
            continue;
        }

        for (const fs::directory_entry& entry : iterator) {
            if (cancelled && cancelled()) {
                manifest.truncated = true;
                manifest.errors.push_back("扫描已取消");
                return manifest;
            }
            const std::string name = path_to_utf8(entry.path().filename());
            const std::string relative = join_relative(current.relative, name);

            std::error_code status_code;
            const fs::file_status status = entry.symlink_status(status_code);
            if (status_code) {
                if (manifest.errors.size() < limits.max_errors) {
                    manifest.errors.push_back("无法读取状态: " + relative);
                }
                continue;
            }
            if (fs::is_symlink(status)) {
                // A symbolic link is a platform capability question, not file
                // content: the P3 rules transfer regular files only and report
                // the rest instead of following it out of the mapping.
                if (manifest.errors.size() < limits.max_errors) {
                    manifest.errors.push_back("跳过符号链接: " + relative);
                }
                continue;
            }
            if (fs::is_directory(status)) {
                if (path_is_excluded(relative)) {
                    ManifestExclusion exclusion;
                    exclusion.path = relative;
                    exclusion.reason = ManifestExclusionReason::kDefaultRule;
                    exclusion.rule = matched_rule_name(relative);
                    manifest.excluded.push_back(std::move(exclusion));
                    continue;
                }
                queue.push_back(Pending{entry.path(), relative, current.depth + 1});
                continue;
            }
            if (!fs::is_regular_file(status)) {
                continue;
            }

            std::error_code size_code;
            const std::uintmax_t size = entry.file_size(size_code);
            if (size_code) {
                if (manifest.errors.size() < limits.max_errors) {
                    manifest.errors.push_back("无法读取文件大小: " + relative);
                }
                continue;
            }
            if (size > limits.max_file_bytes) {
                if (manifest.errors.size() < limits.max_errors) {
                    manifest.errors.push_back("文件超过扫描上限: " + relative);
                }
                continue;
            }
            if (manifest.total_bytes + size > limits.max_total_bytes) {
                manifest.truncated = true;
                manifest.errors.push_back("总数据量超过扫描上限");
                break;
            }

            if (manifest.entries.size() >= limits.max_entries) {
                manifest.truncated = true;
                manifest.errors.push_back("条目数量超过上限");
                break;
            }
            ManifestEntry item;
            item.path = relative;
            item.size_bytes = static_cast<std::uint64_t>(size);
            item.mtime_ns = mtime_ns_of(entry);
            item.kind = ManifestEntryKind::kFile;

            std::string error;
            if (!hash_file(entry.path(), limits.max_file_bytes, &item.digest, &item.size_bytes,
                           &error, cancelled)) {
                if (manifest.errors.size() < limits.max_errors) {
                    manifest.errors.push_back(error);
                }
                continue;
            }

            manifest.total_bytes += item.size_bytes;
            manifest.entries.push_back(std::move(item));

            if (progress) {
                ManifestScanProgress update;
                update.visited = manifest.entries.size();
                update.current = relative;
                progress(update);
            }
        }
    }

    std::sort(manifest.entries.begin(), manifest.entries.end(),
              [](const ManifestEntry& left, const ManifestEntry& right) {
                  return left.path < right.path;
              });
    return manifest;
}

Manifest collect_mapping_manifest(const core::MappingRange& range, const std::string& root,
                                  const std::vector<std::string>& scope_exclusions,
                                  const core::PathRules& target_rules, const ManifestScanLimits& limits,
                                  const ManifestProgressFn& progress, const ScanCancelFn& cancelled) {
    Manifest manifest = collect_manifest(root, range.mapping_id, limits, progress, cancelled);

    std::vector<std::string> exclusions =
        normalized_exclusions(range.excluded_source, range.source_relative);
    for (const std::string& extra : normalized_exclusions(scope_exclusions, range.source_relative)) {
        exclusions.push_back(extra);
    }
    std::sort(exclusions.begin(), exclusions.end());
    exclusions.erase(std::unique(exclusions.begin(), exclusions.end()), exclusions.end());

    Manifest filtered;
    filtered.root = manifest.root;
    filtered.mapping_id = manifest.mapping_id;
    filtered.truncated = manifest.truncated;
    filtered.total_bytes = 0;
    filtered.excluded = manifest.excluded;

    for (const ManifestEntry& entry : manifest.entries) {
        if (is_excluded_path(entry.path, exclusions)) {
            ManifestExclusion exclusion;
            exclusion.path = entry.path;
            exclusion.reason = ManifestExclusionReason::kMappingExclusion;
            filtered.excluded.push_back(std::move(exclusion));
            continue;
        }
        const core::PathValidation validation = core::normalize_relative_path(entry.path, target_rules);
        if (!validation.ok()) {
            if (filtered.errors.size() < limits.max_errors) {
                filtered.errors.push_back("目标不兼容路径: " + entry.path);
            }
            continue;
        }
        filtered.total_bytes += entry.size_bytes;
        filtered.entries.push_back(entry);
    }

    std::sort(filtered.excluded.begin(), filtered.excluded.end(),
              [](const ManifestExclusion& left, const ManifestExclusion& right) {
                  return left.path < right.path;
              });

    for (const std::string& error : manifest.errors) {
        if (filtered.errors.size() >= limits.max_errors) {
            break;
        }
        filtered.errors.push_back(error);
    }
    return filtered;
}

}  // namespace stsync::desktop
