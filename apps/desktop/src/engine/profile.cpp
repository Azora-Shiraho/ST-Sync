#include "engine/profile.hpp"

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <set>

#include "engine/scope_names.hpp"
#include "engine/toolchain.hpp"
#include "stsync/core/relative_path.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

using protocol::JsonArray;
using protocol::JsonObject;
using protocol::JsonValue;

std::string join_relative(const std::string& root, const std::string& relative_path) {
    if (relative_path.empty()) {
        return path_to_utf8(path_from_utf8(root).lexically_normal());
    }
    const fs::path base = path_from_utf8(root);
    const fs::path relative = path_from_utf8(relative_path);
    return path_to_utf8((base / relative).lexically_normal());
}

// Removes a leading separator and folds duplicated separators so stored paths
// compare with the core's normalized form.
std::string canonical_relaxed(const std::string& raw) {
    std::string text;
    text.reserve(raw.size());
    bool previous_separator = true;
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

bool is_absolute_like(const std::string& raw) {
    if (raw.empty()) {
        return false;
    }
    if (raw.size() >= 2 && raw[1] == ':') {
        return true;  // drive letter
    }
    if (raw.size() >= 2 && (raw[0] == '\\' || raw[0] == '/')) {
        return true;  // root relative or UNC
    }
    return false;
}

bool has_traversal(const std::string& raw) {
    const std::string text = canonical_relaxed(raw);
    std::size_t start = 0;
    while (start <= text.size()) {
        const std::size_t end = text.find('/', start);
        const std::string component = end == std::string::npos
                                          ? text.substr(start)
                                          : text.substr(start, end - start);
        if (component == "..") {
            return true;
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return false;
}

std::string now_utc() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return buffer;
}

JsonObject mapping_to_object(const ProfileMapping& mapping) {
    JsonObject object;
    object.emplace_back("mapping_id", JsonValue::string(mapping.mapping_id));
    object.emplace_back("device_id", JsonValue::string(mapping.device_id));
    object.emplace_back("device_name", JsonValue::string(mapping.device_name));
    object.emplace_back("source_relative", JsonValue::string(mapping.range.source_relative));
    object.emplace_back("target_relative", JsonValue::string(mapping.range.target_relative));
    JsonArray excluded_source;
    for (const std::string& path : mapping.range.excluded_source) {
        excluded_source.push_back(JsonValue::string(path));
    }
    object.emplace_back("excluded_source", JsonValue::array(std::move(excluded_source)));
    JsonArray excluded_target;
    for (const std::string& path : mapping.range.excluded_target) {
        excluded_target.push_back(JsonValue::string(path));
    }
    object.emplace_back("excluded_target", JsonValue::array(std::move(excluded_target)));
    object.emplace_back("enabled", JsonValue::boolean(mapping.range.enabled));
    return object;
}

std::vector<std::string> read_string_array(const JsonValue* value) {
    std::vector<std::string> result;
    if (value == nullptr || !value->is_array()) {
        return result;
    }
    for (const JsonValue& item : value->as_array()) {
        result.emplace_back(item.as_string());
    }
    return result;
}

}  // namespace

const TavernInstance* Profile::active_instance() const {
    const TavernInstance* found = nullptr;
    int active_count = 0;
    for (const TavernInstance& instance : instances) {
        if (instance.active) {
            found = &instance;
            ++active_count;
        }
    }
    return active_count == 1 ? found : nullptr;
}

const TavernInstance* Profile::find_instance(const std::string& instance_id) const {
    for (const TavernInstance& instance : instances) {
        if (instance.instance_id == instance_id) {
            return &instance;
        }
    }
    return nullptr;
}

std::string Profile::active_instance_id() const {
    const TavernInstance* instance = active_instance();
    return instance != nullptr ? instance->instance_id : std::string();
}

const char* to_string(ProfileIssueKind kind) {
    return profile_issue_id(kind);
}

std::string resolve_relative(const std::string& root, const std::string& relative_path) {
    return join_relative(root, relative_path);
}

std::optional<std::string> relative_inside(const std::string& root, const std::string& absolute) {
    if (root.empty() || absolute.empty()) {
        return std::nullopt;
    }
    const fs::path base = fs::weakly_canonical(path_from_utf8(root));
    const fs::path target = fs::weakly_canonical(path_from_utf8(absolute));
    std::error_code error;
    const fs::path relative = fs::relative(target, base, error);
    if (error) {
        return std::nullopt;
    }
    std::string text = path_to_utf8(relative);
    if (text.empty() || text == ".") {
        return std::string();
    }
    if (text.rfind("..", 0) == 0) {
        return std::nullopt;
    }
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

bool is_safe_relative_path(const std::string& relative_path) {
    if (relative_path.empty()) {
        return false;
    }
    if (is_absolute_like(relative_path)) {
        return false;
    }
    if (has_traversal(relative_path)) {
        return false;
    }
    return core::normalize_relative_path(relative_path, core::PathRules::windows()).ok();
}

ProfileReport validate_profile(const Profile& profile, const core::PathRules& target_rules) {
    ProfileReport report;

    if (profile.data_space_root.empty()) {
        report.blocking.push_back({ProfileIssueKind::kEmptyRoot, {},
                                   "档案没有记录资料空间根目录，请先选择目录。"});
    } else {
        const fs::path root = path_from_utf8(profile.data_space_root);
        if (!root.is_absolute()) {
            report.blocking.push_back({ProfileIssueKind::kRootNotAbsolute, profile.data_space_root,
                                       "资料空间根目录必须是绝对路径。"});
        }
    }

    if (profile.instances.empty()) {
        report.blocking.push_back(
            {ProfileIssueKind::kNoInstance, {}, "档案中没有酒馆实例，请重新检测目录。"});
    }

    std::set<std::string> ids;
    for (const TavernInstance& instance : profile.instances) {
        if (instance.instance_id.empty()) {
            report.blocking.push_back({ProfileIssueKind::kDuplicateInstanceId, instance.relative_path,
                                       "实例身份为空，无法稳定引用该实例。"});
        } else if (!ids.insert(instance.instance_id).second) {
            report.blocking.push_back({ProfileIssueKind::kDuplicateInstanceId,
                                       instance.relative_path,
                                       "实例身份重复：" + instance.instance_id + "。"});
        }

        if (instance.relative_path.empty()) {
            report.blocking.push_back({ProfileIssueKind::kInstanceOutsideRoot, {},
                                       "实例路径为空，不能指向资料空间根目录本身。"});
        } else {
            if (is_absolute_like(instance.relative_path)) {
                report.blocking.push_back({ProfileIssueKind::kInstanceOutsideRoot,
                                           instance.relative_path,
                                           "实例路径必须是相对资料空间的路径。"});
            } else if (!is_safe_relative_path(instance.relative_path)) {
                report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath,
                                           instance.relative_path,
                                           "实例路径包含非法或越界成分。"});
            }
        }

        if (instance.entry_relative_path.empty()) {
            report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath,
                                       instance.relative_path,
                                       "实例没有记录启动入口，无法运行或核对版本。"});
        } else if (is_absolute_like(instance.entry_relative_path) ||
                   has_traversal(instance.entry_relative_path)) {
            report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath,
                                       instance.entry_relative_path,
                                       "启动入口必须是实例目录内的相对路径。"});
        }

        if (!instance.data_relative_path.empty() &&
            (is_absolute_like(instance.data_relative_path) ||
             has_traversal(instance.data_relative_path))) {
            report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath,
                                       instance.data_relative_path,
                                       "资料根必须是资料空间内的相对路径。"});
        }
    }

    int active_count = 0;
    for (const TavernInstance& instance : profile.instances) {
        if (instance.active) {
            ++active_count;
        }
    }
    if (!profile.instances.empty() && active_count == 0) {
        report.blocking.push_back(
            {ProfileIssueKind::kActiveInstanceMissing, {}, "档案没有指定活动实例。"});
    } else if (active_count > 1) {
        report.blocking.push_back(
            {ProfileIssueKind::kActiveInstanceNotUnique, {}, "档案指定了多个活动实例。"});
    }

    if (profile.scope.kind != core::ScopeKind::kWholeMaterialSpace) {
        if (profile.scope.tavern_relative_path.empty()) {
            report.blocking.push_back(
                {ProfileIssueKind::kScopeRootMissing, {}, "同步范围没有记录酒馆相对路径。"});
        } else if (!is_safe_relative_path(profile.scope.tavern_relative_path)) {
            report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath,
                                       profile.scope.tavern_relative_path,
                                       "同步范围中的酒馆路径非法。"});
        }
    }

    std::error_code root_ec;
    const std::filesystem::path root_path =
        !profile.data_space_root.empty() ? path_from_utf8(profile.data_space_root) : std::filesystem::path{};
    const std::filesystem::path canonical_root =
        !root_path.empty() && std::filesystem::exists(root_path, root_ec)
            ? std::filesystem::weakly_canonical(root_path, root_ec)
            : std::filesystem::path{};

    for (const std::string& extra : profile.scope.extras) {
        if (!is_safe_relative_path(extra)) {
            report.blocking.push_back(
                {ProfileIssueKind::kInvalidInstancePath, extra, "附加目录路径非法。"});
            continue;
        }
        if (!canonical_root.empty()) {
            const std::filesystem::path resolved = path_from_utf8(resolve_relative(profile.data_space_root, extra));
            // Walk every component under data_space_root to reject symlinks/junctions and root escapes.
            std::filesystem::path cursor = root_path;
            bool has_symlink = false;
            const auto rel_norm = core::normalize_relative_path(extra, core::PathRules::windows());
            for (const std::string& comp : rel_norm.path.components) {
                cursor /= path_from_utf8(comp);
                std::error_code st_ec;
                const auto st = std::filesystem::symlink_status(cursor, st_ec);
                if (!st_ec && std::filesystem::is_symlink(st)) {
                    has_symlink = true;
                    break;
                }
            }
            if (has_symlink) {
                report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath, extra,
                                           "附加目录包含符号链接，已拒绝以防越界。"});
                continue;
            }
            std::error_code canon_ec;
            const auto canon_extra = std::filesystem::weakly_canonical(resolved, canon_ec);
            if (!canon_ec) {
                const auto rel_back = canon_extra.lexically_relative(canonical_root);
                const bool escapes = rel_back.empty() || rel_back.is_absolute() ||
                                     (*rel_back.begin() == std::filesystem::path(".."));
                if (escapes) {
                    report.blocking.push_back({ProfileIssueKind::kInvalidInstancePath, extra,
                                               "附加目录实际路径越出资料空间根目录。"});
                }
            }
        }
    }

    std::set<std::string> mapping_ids;
    for (const ProfileMapping& mapping : profile.mappings) {
        if (mapping.device_id.empty()) {
            report.blocking.push_back({ProfileIssueKind::kMissingMappingDevice,
                                       mapping.range.source_relative,
                                       "映射没有记录对端设备身份。"});
        }
        if (!mapping_ids.insert(mapping.mapping_id).second) {
            report.blocking.push_back({ProfileIssueKind::kMappingValidationFailed,
                                       mapping.range.source_relative,
                                       "映射身份重复：" + mapping.mapping_id + "。"});
        }
    }

    const core::MappingValidation validation = core::validate_mappings(mapping_ranges(profile),
                                                                      target_rules);
    report.mapping_blocking = validation.blocking;
    report.mapping_advisories = validation.advisories;
    if (!validation.ok()) {
        report.blocking.push_back({ProfileIssueKind::kMappingValidationFailed, {},
                                   "映射校验未通过，请先修正阻塞问题。"});
    }

    return report;
}

core::ScopePlan plan_profile_scope(const Profile& profile,
                                   const std::vector<std::string>& relative_paths) {
    return core::plan_scope(profile.scope, relative_paths, core::default_exclusion_rules());
}

std::vector<core::MappingRange> mapping_ranges(const Profile& profile) {
    std::vector<core::MappingRange> ranges;
    ranges.reserve(profile.mappings.size());
    for (const ProfileMapping& mapping : profile.mappings) {
        ranges.push_back(mapping.range);
    }
    return ranges;
}

protocol::JsonValue profile_to_json(const Profile& profile) {
    JsonObject root;
    root.emplace_back("schema_version", JsonValue::integer(profile.schema_version));
    root.emplace_back("profile_id", JsonValue::string(profile.profile_id));
    root.emplace_back("display_name", JsonValue::string(profile.display_name));
    root.emplace_back("data_space_root", JsonValue::string(profile.data_space_root));
    root.emplace_back("launcher_root", JsonValue::string(profile.launcher_root));
    root.emplace_back("created_utc", JsonValue::string(profile.created_utc));
    root.emplace_back("updated_utc", JsonValue::string(profile.updated_utc));

    JsonArray instances;
    for (const TavernInstance& instance : profile.instances) {
        JsonObject object;
        object.emplace_back("instance_id", JsonValue::string(instance.instance_id));
        object.emplace_back("display_name", JsonValue::string(instance.display_name));
        object.emplace_back("relative_path", JsonValue::string(instance.relative_path));
        object.emplace_back("entry_relative_path",
                            JsonValue::string(instance.entry_relative_path));
        object.emplace_back("data_relative_path", JsonValue::string(instance.data_relative_path));
        object.emplace_back("version_hint", JsonValue::string(instance.version_hint));
        object.emplace_back("launcher_relative_path",
                            JsonValue::string(instance.launcher_relative_path));
        object.emplace_back("branch", JsonValue::string(instance.branch));
        object.emplace_back("commit", JsonValue::string(instance.commit));
        object.emplace_back("sync_method", JsonValue::string(sync_method_id(instance.sync_method)));
        object.emplace_back("active", JsonValue::boolean(instance.active));
        instances.push_back(JsonValue::object(std::move(object)));
    }
    root.emplace_back("instances", JsonValue::array(std::move(instances)));

    JsonObject scope;
    scope.emplace_back("kind", JsonValue::string(scope_kind_id(profile.scope.kind)));
    scope.emplace_back("tavern_relative_path",
                       JsonValue::string(profile.scope.tavern_relative_path));
    JsonArray extras;
    for (const std::string& extra : profile.scope.extras) {
        extras.push_back(JsonValue::string(extra));
    }
    scope.emplace_back("extras", JsonValue::array(std::move(extras)));
    JsonArray exclusions;
    for (const std::string& exclusion : profile.scope.exclusions) {
        exclusions.push_back(JsonValue::string(exclusion));
    }
    scope.emplace_back("exclusions", JsonValue::array(std::move(exclusions)));
    root.emplace_back("scope", JsonValue::object(std::move(scope)));

    JsonArray mappings;
    for (const ProfileMapping& mapping : profile.mappings) {
        mappings.push_back(JsonValue::object(mapping_to_object(mapping)));
    }
    root.emplace_back("mappings", JsonValue::array(std::move(mappings)));

    return JsonValue::object(std::move(root));
}

std::optional<Profile> profile_from_json(const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }

    const JsonValue* schema = value.find("schema_version");
    const std::int64_t schema_version = schema != nullptr ? schema->as_int(0) : 0;
    if (schema_version <= 0 || schema_version > 1) {
        return std::nullopt;
    }

    Profile profile;
    profile.schema_version = static_cast<int>(schema_version);
    const auto read_string = [&value](const char* key) -> std::string {
        const JsonValue* field = value.find(key);
        return field != nullptr && field->is_string() ? std::string(field->as_string())
                                                      : std::string();
    };

    profile.profile_id = read_string("profile_id");
    profile.display_name = read_string("display_name");
    profile.data_space_root = read_string("data_space_root");
    profile.launcher_root = read_string("launcher_root");
    profile.created_utc = read_string("created_utc");
    profile.updated_utc = read_string("updated_utc");

    if (const JsonValue* instances = value.find("instances");
        instances != nullptr && instances->is_array()) {
        for (const JsonValue& item : instances->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            TavernInstance instance;
            const auto read = [&item](const char* key) -> std::string {
                const JsonValue* field = item.find(key);
                return field != nullptr && field->is_string() ? std::string(field->as_string())
                                                              : std::string();
            };
            instance.instance_id = read("instance_id");
            instance.display_name = read("display_name");
            instance.relative_path = read("relative_path");
            instance.entry_relative_path = read("entry_relative_path");
            instance.data_relative_path = read("data_relative_path");
            instance.version_hint = read("version_hint");
            instance.launcher_relative_path = read("launcher_relative_path");
            instance.branch = read("branch");
            instance.commit = read("commit");
            if (const JsonValue* method = item.find("sync_method");
                method != nullptr && method->is_string()) {
                if (const auto parsed = parse_sync_method(method->as_string())) {
                    instance.sync_method = *parsed;
                }
            }
            if (const JsonValue* active = item.find("active"); active != nullptr) {
                instance.active = active->as_bool(false);
            }
            if (instance.instance_id.empty()) {
                continue;
            }
            profile.instances.push_back(std::move(instance));
        }
    }

    if (const JsonValue* scope = value.find("scope"); scope != nullptr && scope->is_object()) {
        if (const JsonValue* kind = scope->find("kind"); kind != nullptr && kind->is_string()) {
            if (const auto parsed = parse_scope_kind(kind->as_string())) {
                profile.scope.kind = *parsed;
            }
        }
        if (const JsonValue* tavern = scope->find("tavern_relative_path");
            tavern != nullptr && tavern->is_string()) {
            profile.scope.tavern_relative_path = tavern->as_string();
        }
        profile.scope.extras = read_string_array(scope->find("extras"));
        profile.scope.exclusions = read_string_array(scope->find("exclusions"));
    }

    if (const JsonValue* mappings = value.find("mappings");
        mappings != nullptr && mappings->is_array()) {
        for (const JsonValue& item : mappings->as_array()) {
            if (!item.is_object()) {
                continue;
            }
            ProfileMapping mapping;
            const auto read = [&item](const char* key) -> std::string {
                const JsonValue* field = item.find(key);
                return field != nullptr && field->is_string() ? std::string(field->as_string())
                                                              : std::string();
            };
            mapping.mapping_id = read("mapping_id");
            mapping.device_id = read("device_id");
            mapping.device_name = read("device_name");
            mapping.range.mapping_id = mapping.mapping_id;
            mapping.range.source_relative = read("source_relative");
            mapping.range.target_relative = read("target_relative");
            mapping.range.excluded_source = read_string_array(item.find("excluded_source"));
            mapping.range.excluded_target = read_string_array(item.find("excluded_target"));
            if (const JsonValue* enabled = item.find("enabled"); enabled != nullptr) {
                mapping.range.enabled = enabled->as_bool(true);
            }
            profile.mappings.push_back(std::move(mapping));
        }
    }

    if (profile.updated_utc.empty()) {
        profile.updated_utc = now_utc();
    }
    if (profile.created_utc.empty()) {
        profile.created_utc = profile.updated_utc;
    }
    return profile;
}

}  // namespace stsync::desktop
