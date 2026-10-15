#include "engine/scope_names.hpp"

#include <array>
#include <utility>
#include <vector>

namespace stsync::desktop {
namespace {

// Stable identifiers: they are written into the profile, so their spelling is
// part of the stored format. The Simplified Chinese labels are what the
// interface shows; the identifiers are what the file keeps.

template <typename Enum>
struct NameEntry {
    Enum value;
    const char* id;
    const char* label;
};

constexpr std::array<NameEntry<SyncMethod>, 2> kSyncMethods{{
    {SyncMethod::kFileSync, "file_sync", "文件同步"},
    {SyncMethod::kGitSource, "git_source", "Git 版本对齐"},
}};

constexpr std::array<NameEntry<core::ScopeKind>, 3> kScopeKinds{{
    {core::ScopeKind::kTavernOnly, "tavern_only", "仅酒馆"},
    {core::ScopeKind::kTavernWithExtras, "tavern_with_extras", "酒馆与选定附加目录"},
    {core::ScopeKind::kWholeMaterialSpace, "whole_material_space", "整个资料空间"},
}};

constexpr std::array<NameEntry<core::ContentClass>, 4> kContentClasses{{
    {core::ContentClass::kOutsideScope, "outside_scope", "范围外"},
    {core::ContentClass::kManagedProgram, "managed_program", "受管理程序"},
    {core::ContentClass::kUserContent, "user_content", "用户内容"},
    {core::ContentClass::kExcluded, "excluded", "排除"},
}};

constexpr std::array<NameEntry<core::ScopeReason>, 7> kScopeReasons{{
    {core::ScopeReason::kNone, "none", "无"},
    {core::ScopeReason::kOutsideSelectedScope, "outside_selected_scope", "不在选定范围"},
    {core::ScopeReason::kTavernSource, "tavern_source", "酒馆程序"},
    {core::ScopeReason::kTavernData, "tavern_data", "酒馆资料"},
    {core::ScopeReason::kExtraMaterial, "extra_material", "附加资料"},
    {core::ScopeReason::kExclusionRule, "exclusion_rule", "命中排除规则"},
    {core::ScopeReason::kExtraExclusion, "extra_exclusion", "映射自带排除"},
}};

constexpr std::array<NameEntry<core::ExclusionReason>, 5> kExclusionReasons{{
    {core::ExclusionReason::kSyncMetadata, "sync_metadata", "同步任务元数据"},
    {core::ExclusionReason::kSyncReport, "sync_report", "同步报告"},
    {core::ExclusionReason::kGitWorktree, "git_worktree", "本地版本管理状态"},
    {core::ExclusionReason::kRebuildableCache, "rebuildable_cache", "可重建缓存"},
    {core::ExclusionReason::kDependencyTree, "dependency_tree", "依赖目录"},
}};

constexpr std::array<NameEntry<core::LayoutKind>, 5> kLayoutKinds{{
    {core::LayoutKind::kUnknown, "unknown", "未知"},
    {core::LayoutKind::kTavernDirect, "tavern_direct", "独立酒馆"},
    {core::LayoutKind::kTavernInLauncher, "tavern_in_launcher", "Launcher 内酒馆"},
    {core::LayoutKind::kLauncherRoot, "launcher_root", "Launcher 目录"},
    {core::LayoutKind::kMaterialSpace, "material_space", "资料空间"},
}};

constexpr std::array<NameEntry<core::LayoutMarker>, 15> kLayoutMarkers{{
    {core::LayoutMarker::kUnknown, "unknown", "未知"},
    {core::LayoutMarker::kServerEntry, "server_entry", "入口文件"},
    {core::LayoutMarker::kPackageManifest, "package_manifest", "软件包声明"},
    {core::LayoutMarker::kOfficialPackage, "official_package", "官方软件包"},
    {core::LayoutMarker::kPublicAssets, "public_assets", "服务资源"},
    {core::LayoutMarker::kDataRoot, "data_root", "资料根"},
    {core::LayoutMarker::kDefaultUser, "default_user", "默认用户目录"},
    {core::LayoutMarker::kConfigFile, "config_file", "运行配置"},
    {core::LayoutMarker::kDefaultConfig, "default_config", "配置模板"},
    {core::LayoutMarker::kGitWorktree, "git_worktree", "版本管理状态"},
    {core::LayoutMarker::kDependencyTree, "dependency_tree", "依赖目录"},
    {core::LayoutMarker::kLauncherScript, "launcher_script", "Launcher 脚本"},
    {core::LayoutMarker::kLauncherWindows, "launcher_windows", "Launcher 批处理入口"},
    {core::LayoutMarker::kSyncMetadata, "sync_metadata", "同步元数据"},
    {core::LayoutMarker::kSyncReport, "sync_report", "同步报告"},
}};

constexpr std::array<NameEntry<core::DetectionNote>, 4> kDetectionNotes{{
    {core::DetectionNote::kUnreadableDirectory, "unreadable_directory", "目录不可读"},
    {core::DetectionNote::kSkippedManagedDirectory, "skipped_managed_directory",
     "已跳过的管理目录"},
    {core::DetectionNote::kMissingEntry, "missing_entry", "缺少入口"},
    {core::DetectionNote::kMultipleCandidates, "multiple_candidates", "多个候选"},
}};

constexpr std::array<NameEntry<core::MappingIssueKind>, 9> kMappingIssues{{
    {core::MappingIssueKind::kEmptyMappingId, "empty_mapping_id", "映射身份为空"},
    {core::MappingIssueKind::kDuplicateMappingId, "duplicate_mapping_id", "映射身份重复"},
    {core::MappingIssueKind::kInvalidSource, "invalid_source", "来源根目录非法"},
    {core::MappingIssueKind::kInvalidTarget, "invalid_target", "目标根目录非法"},
    {core::MappingIssueKind::kDuplicateSourceRange, "duplicate_source_range", "来源范围重复"},
    {core::MappingIssueKind::kSourceNestedNotExcluded, "source_nested_not_excluded",
     "来源范围嵌套未排除"},
    {core::MappingIssueKind::kTargetCollision, "target_collision", "目标碰撞"},
    {core::MappingIssueKind::kTargetNestedNotExcluded, "target_nested_not_excluded",
     "目标范围嵌套未排除"},
    {core::MappingIssueKind::kTargetCaseCollision, "target_case_collision",
     "目标仅大小写不同"},
}};

constexpr std::array<NameEntry<ProfileIssueKind>, 11> kProfileIssues{{
    {ProfileIssueKind::kEmptyRoot, "empty_root", "资料空间根目录为空"},
    {ProfileIssueKind::kRootNotAbsolute, "root_not_absolute", "资料空间根目录不是绝对路径"},
    {ProfileIssueKind::kNoInstance, "no_instance", "档案中没有酒馆实例"},
    {ProfileIssueKind::kDuplicateInstanceId, "duplicate_instance_id", "实例身份重复"},
    {ProfileIssueKind::kInstanceOutsideRoot, "instance_outside_root", "实例不在资料空间内"},
    {ProfileIssueKind::kInvalidInstancePath, "invalid_instance_path", "实例相对路径非法"},
    {ProfileIssueKind::kActiveInstanceMissing, "active_instance_missing", "活动实例不存在"},
    {ProfileIssueKind::kActiveInstanceNotUnique, "active_instance_not_unique",
     "活动实例不唯一"},
    {ProfileIssueKind::kScopeRootMissing, "scope_root_missing", "同步范围根目录为空"},
    {ProfileIssueKind::kMissingMappingDevice, "missing_mapping_device", "映射缺少设备身份"},
    {ProfileIssueKind::kMappingValidationFailed, "mapping_validation_failed", "映射校验未通过"},
}};

template <typename Enum, std::size_t Size>
const NameEntry<Enum>* find_value(const std::array<NameEntry<Enum>, Size>& table, Enum value) {
    for (const NameEntry<Enum>& entry : table) {
        if (entry.value == value) {
            return &entry;
        }
    }
    return nullptr;
}

template <typename Enum, std::size_t Size>
std::optional<Enum> parse_id(const std::array<NameEntry<Enum>, Size>& table,
                             std::string_view text) {
    for (const NameEntry<Enum>& entry : table) {
        if (text == entry.id) {
            return entry.value;
        }
    }
    return std::nullopt;
}

template <typename Enum, std::size_t Size>
const char* label_of(const std::array<NameEntry<Enum>, Size>& table, Enum value,
                     const char* fallback) {
    const NameEntry<Enum>* entry = find_value(table, value);
    return entry != nullptr ? entry->label : fallback;
}

}  // namespace

const char* scope_kind_id(core::ScopeKind kind) {
    const NameEntry<core::ScopeKind>* entry = find_value(kScopeKinds, kind);
    return entry != nullptr ? entry->id : "unknown";
}

std::optional<core::ScopeKind> parse_scope_kind(std::string_view text) {
    // Accept the historical spellings short and whole for readability of hand
    // written profiles, but always write back the canonical identifier.
    if (text == "tavern") {
        return core::ScopeKind::kTavernOnly;
    }
    if (text == "material_space") {
        return core::ScopeKind::kWholeMaterialSpace;
    }
    return parse_id(kScopeKinds, text);
}

const char* sync_method_id(SyncMethod method) {
    const NameEntry<SyncMethod>* entry = find_value(kSyncMethods, method);
    return entry != nullptr ? entry->id : "file_sync";
}

std::optional<SyncMethod> parse_sync_method(std::string_view text) {
    return parse_id(kSyncMethods, text);
}

const char* profile_issue_id(ProfileIssueKind kind) {
    const NameEntry<ProfileIssueKind>* entry = find_value(kProfileIssues, kind);
    return entry != nullptr ? entry->id : "unknown";
}

std::string label_for_marker(core::LayoutMarker marker) {
    return label_of(kLayoutMarkers, marker, "未知标记");
}

std::string label_for_layout_kind(core::LayoutKind kind) {
    return label_of(kLayoutKinds, kind, "未知布局");
}

std::string label_for_detection_note(core::DetectionNote note) {
    return label_of(kDetectionNotes, note, "说明项");
}

std::string label_for_scope_kind(core::ScopeKind kind) {
    return label_of(kScopeKinds, kind, "未知范围");
}

std::string label_for_content_class(core::ContentClass kind) {
    return label_of(kContentClasses, kind, "未知分类");
}

std::string label_for_scope_reason(core::ScopeReason reason) {
    return label_of(kScopeReasons, reason, "未知依据");
}

std::string label_for_exclusion_reason(core::ExclusionReason reason) {
    return label_of(kExclusionReasons, reason, "未知排除原因");
}

std::string label_for_mapping_issue(core::MappingIssueKind kind) {
    return label_of(kMappingIssues, kind, "映射问题");
}

std::string label_for_profile_issue(ProfileIssueKind kind) {
    return label_of(kProfileIssues, kind, "档案问题");
}

std::string describe_scope_plan(const core::ScopePlan& plan) {
    std::string text;
    text += "受管理程序 ";
    text += std::to_string(plan.managed_program);
    text += " 项，用户内容 ";
    text += std::to_string(plan.user_content);
    text += " 项，排除 ";
    text += std::to_string(plan.excluded);
    text += " 项，范围外 ";
    text += std::to_string(plan.outside);
    text += " 项。";
    return text;
}

}  // namespace stsync::desktop
