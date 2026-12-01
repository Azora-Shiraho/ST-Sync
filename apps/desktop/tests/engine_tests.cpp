// Engine cases: profile, storage, scanning, scope classification and mapping.
//
// These run without a window: the engine layer is Qt free, so the DG1 rules are
// verifiable from a command line and the same cases can run on a build host
// without a desktop session.

#include <test_support.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "engine/directory_scan.hpp"
#include "engine/install_plan.hpp"
#include "engine/profile.hpp"
#include "engine/run_state.hpp"
#include "engine/profile_store.hpp"
#include "engine/scope_names.hpp"
#include "engine/tavern_content.hpp"
#include "engine/toolchain.hpp"

STSYNC_TEST(git_quoted_paths_decode_known_utf8_and_controls) {
    using stsync::desktop::decode_git_path;
    STSYNC_CHECK_EQ(decode_git_path("\"\\350\\257\\264\\346\\230\\216.txt\""),
                    std::string("说明.txt"));
    STSYNC_CHECK_EQ(decode_git_path("\"a\\t\\n\\r\\\\\\\"b\""),
                    std::string("a\t\n\r\\\"b"));
    STSYNC_CHECK_EQ(decode_git_path("a file.txt"), std::string("a file.txt"));
}

namespace {

namespace fs = std::filesystem;

using stsync::core::ContentClass;
using stsync::core::ExclusionReason;
using stsync::core::LayoutKind;
using stsync::core::LayoutMarker;
using stsync::core::MappingIssueKind;
using stsync::core::ScopeKind;
using stsync::desktop::path_from_utf8;
using stsync::desktop::path_to_utf8;
using stsync::desktop::Profile;
using stsync::desktop::ProfileIssueKind;
using stsync::desktop::ProfileStore;
using stsync::desktop::SyncMethod;
using stsync::desktop::TavernInstance;

// One temporary tree per case. The directory is removed afterwards, so a failing
// case cannot leave a fixture behind for the next run.
class TempTree {
public:
    explicit TempTree(const std::string& name) {
        std::error_code code;
        m_root = fs::temp_directory_path(code) / path_from_utf8("sts-desktop-test-" + name);
        fs::remove_all(m_root, code);
        fs::create_directories(m_root, code);
    }

    ~TempTree() {
        std::error_code code;
        fs::remove_all(m_root, code);
    }

    TempTree(const TempTree&) = delete;
    TempTree& operator=(const TempTree&) = delete;

    const fs::path& root() const { return m_root; }

    void write(const std::string& relative, const std::string& content) const {
        const fs::path file = m_root / path_from_utf8(relative);
        std::error_code code;
        fs::create_directories(file.parent_path(), code);
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        stream << content;
    }

    void make_directory(const std::string& relative) const {
        std::error_code code;
        fs::create_directories(m_root / path_from_utf8(relative), code);
    }

private:
    fs::path m_root;
};

// Writes the files an official SillyTavern checkout contains.
void write_tavern(const TempTree& tree, const std::string& prefix, const std::string& version) {
    tree.write(prefix + "/server.js", "// entry\n");
    tree.write(prefix + "/package.json",
               "{\n  \"name\": \"sillytavern\",\n  \"version\": \"" + version + "\"\n}\n");
    tree.write(prefix + "/config.yaml", "port: 8000\n");
    tree.write(prefix + "/public/index.html", "<html></html>\n");
    tree.write(prefix + "/data/default-user/settings.json", "{}\n");
}

Profile make_profile(const std::string& root) {
    Profile profile;
    profile.profile_id = "profile-1";
    profile.display_name = "测试资料空间";
    profile.data_space_root = root;
    profile.created_utc = "2026-10-15T00:00:00Z";
    profile.updated_utc = "2026-10-15T00:00:00Z";

    TavernInstance instance;
    instance.instance_id = "instance-1";
    instance.display_name = "SillyTavern";
    instance.relative_path = "酒馆/SillyTavern";
    instance.entry_relative_path = "server.js";
    instance.data_relative_path = "data";
    instance.version_hint = "1.19.0";
    instance.active = true;
    profile.instances.push_back(instance);

    profile.scope.kind = ScopeKind::kTavernOnly;
    profile.scope.tavern_relative_path = instance.relative_path;
    return profile;
}

// Builds one saved mapping. The core range is a separate argument, so a case
// reads like the profile file it produces.
stsync::desktop::ProfileMapping make_mapping(const std::string& mapping_id,
                                             const std::string& device_id,
                                             stsync::core::MappingRange range) {
    stsync::desktop::ProfileMapping mapping;
    mapping.mapping_id = mapping_id;
    mapping.device_id = device_id;
    mapping.device_name = "手机";
    mapping.range = std::move(range);
    mapping.range.mapping_id = mapping_id;
    return mapping;
}

}  // namespace

STSYNC_TEST(profile_json_round_trip_keeps_chinese_paths) {
    Profile profile = make_profile("D:/资料空间/酒馆资料 🎭");
    profile.mappings.push_back(make_mapping(
        "mapping-1", "device-phone",
        {"mapping-1", "酒馆/SillyTavern", "SillyTavern", {"data/_cache"}, {}, true}));

    const stsync::protocol::JsonValue value = stsync::desktop::profile_to_json(profile);
    const std::optional<Profile> parsed = stsync::desktop::profile_from_json(value);
    STSYNC_CHECK(parsed.has_value());
    if (!parsed.has_value()) {
        return;
    }
    STSYNC_CHECK_EQ(parsed->data_space_root, profile.data_space_root);
    STSYNC_CHECK_EQ(parsed->active_instance_id(), std::string("instance-1"));
    STSYNC_CHECK_EQ(parsed->instances.size(), static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(parsed->instances.front().relative_path, std::string("酒馆/SillyTavern"));
    STSYNC_CHECK_EQ(parsed->instances.front().sync_method, SyncMethod::kFileSync);
    STSYNC_CHECK_EQ(parsed->scope.kind, ScopeKind::kTavernOnly);
    STSYNC_CHECK_EQ(parsed->scope.tavern_relative_path, std::string("酒馆/SillyTavern"));
    STSYNC_CHECK_EQ(parsed->mappings.size(), static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(parsed->mappings.front().device_id, std::string("device-phone"));
    STSYNC_CHECK_EQ(parsed->mappings.front().range.excluded_source.size(),
                    static_cast<std::size_t>(1));

    // The canonical writer must be byte stable, so a stored profile does not show
    // up as changed when nothing changed.
    const std::string first = stsync::protocol::write_canonical(value);
    const std::string second =
        stsync::protocol::write_canonical(stsync::desktop::profile_to_json(*parsed));
    STSYNC_CHECK_EQ(first, second);
}

STSYNC_TEST(profile_json_rejects_unknown_schema) {
    const auto parsed = stsync::protocol::parse_json("{\"schema_version\":9}");
    STSYNC_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        STSYNC_CHECK(!stsync::desktop::profile_from_json(*parsed).has_value());
    }
}

STSYNC_TEST(profile_validation_reports_blocking_issues) {
    Profile profile = make_profile("relative/space");
    const stsync::desktop::ProfileReport report = stsync::desktop::validate_profile(profile);
    STSYNC_CHECK(!report.ok());
    const auto has = [&report](ProfileIssueKind kind) {
        return std::any_of(report.blocking.begin(), report.blocking.end(),
                           [kind](const stsync::desktop::ProfileIssue& issue) {
                               return issue.kind == kind;
                           });
    };
    STSYNC_CHECK(has(ProfileIssueKind::kRootNotAbsolute));

    // A profile without an active instance is not usable.
    Profile second = make_profile("D:/space");
    second.instances.front().active = false;
    STSYNC_CHECK(!stsync::desktop::validate_profile(second).ok());

    // A non-default target rule set must not turn the same profile into a pass.
    Profile third = make_profile("D:/space");
    third.instances.front().entry_relative_path.clear();
    STSYNC_CHECK(!stsync::desktop::validate_profile(third).ok());

    // The valid profile stays valid.
    Profile fourth = make_profile("D:/space");
    const stsync::desktop::ProfileReport clean = stsync::desktop::validate_profile(fourth);
    STSYNC_CHECK(clean.ok());
}

STSYNC_TEST(profile_validation_reports_nested_mapping_as_blocking) {
    Profile profile = make_profile("D:/space");
    profile.mappings.push_back(make_mapping(
        "parent", "device",
        {"parent", "酒馆", "SillyTavern", {}, {}, true}));
    profile.mappings.push_back(make_mapping(
        "child", "device",
        {"child", "酒馆/角色卡", "SillyTavern/characters", {}, {}, true}));
    const stsync::desktop::ProfileReport report = stsync::desktop::validate_profile(profile);
    STSYNC_CHECK(!report.ok());
    const bool nested = std::any_of(report.mapping_blocking.begin(), report.mapping_blocking.end(),
                                    [](const stsync::core::MappingIssue& issue) {
                                        return issue.kind ==
                                               MappingIssueKind::kSourceNestedNotExcluded;
                                    });
    STSYNC_CHECK(nested);
}

STSYNC_TEST(relative_path_helpers_handle_utf8_and_reject_escapes) {
    const std::string root = "D:/资料空间/酒馆";
    const std::string joined = stsync::desktop::resolve_relative(root, "子目录/文件.txt");
    STSYNC_CHECK(joined.find("子目录") != std::string::npos);

    STSYNC_CHECK(!stsync::desktop::is_safe_relative_path(""));
    STSYNC_CHECK(!stsync::desktop::is_safe_relative_path("../outside"));
    STSYNC_CHECK(!stsync::desktop::is_safe_relative_path("C:/absolute"));
    STSYNC_CHECK(!stsync::desktop::is_safe_relative_path("/rooted"));
    STSYNC_CHECK(!stsync::desktop::is_safe_relative_path("a/../b"));
    STSYNC_CHECK(stsync::desktop::is_safe_relative_path("酒馆/SillyTavern"));
    STSYNC_CHECK(stsync::desktop::is_safe_relative_path("a/b/c.txt"));

    // Round trip through the filesystem type must preserve a non ASCII name.
    const std::string emoji = "角色卡 🎭.png";
    STSYNC_CHECK_EQ(path_to_utf8(path_from_utf8(emoji)), emoji);
}

STSYNC_TEST(scope_names_cover_every_persisted_enum) {
    STSYNC_CHECK_EQ(std::string(stsync::desktop::scope_kind_id(ScopeKind::kTavernOnly)),
                    std::string("tavern_only"));
    STSYNC_CHECK_EQ(std::string(stsync::desktop::sync_method_id(SyncMethod::kGitSource)),
                    std::string("git_source"));
    STSYNC_CHECK(stsync::desktop::parse_scope_kind("whole_material_space").has_value());
    STSYNC_CHECK(stsync::desktop::parse_scope_kind("tavern").has_value());
    STSYNC_CHECK(!stsync::desktop::parse_scope_kind("nonsense").has_value());
    const auto tavern_with_extras = stsync::desktop::parse_scope_kind("tavern_with_extras");
    STSYNC_CHECK(tavern_with_extras.has_value());
    STSYNC_CHECK_EQ(tavern_with_extras.value(), ScopeKind::kTavernWithExtras);

    for (const ProfileIssueKind kind :
         {ProfileIssueKind::kEmptyRoot, ProfileIssueKind::kRootNotAbsolute, ProfileIssueKind::kNoInstance,
          ProfileIssueKind::kDuplicateInstanceId, ProfileIssueKind::kInstanceOutsideRoot,
          ProfileIssueKind::kInvalidInstancePath, ProfileIssueKind::kActiveInstanceMissing,
          ProfileIssueKind::kActiveInstanceNotUnique, ProfileIssueKind::kScopeRootMissing,
          ProfileIssueKind::kMissingMappingDevice, ProfileIssueKind::kMappingValidationFailed}) {
        const std::string id = stsync::desktop::profile_issue_id(kind);
        STSYNC_CHECK(!id.empty());
        STSYNC_CHECK(id != "unknown");
    }
    for (const ExclusionReason reason :
         {ExclusionReason::kSyncMetadata, ExclusionReason::kSyncReport, ExclusionReason::kGitWorktree,
          ExclusionReason::kRebuildableCache, ExclusionReason::kDependencyTree}) {
        STSYNC_CHECK(!stsync::desktop::label_for_exclusion_reason(reason).empty());
    }
}

STSYNC_TEST(tavern_content_paths_are_classified_from_the_mapped_user_root) {
    using stsync::desktop::TavernContentKind;
    using stsync::desktop::classify_tavern_content;
    using stsync::desktop::is_supported_tavern_deployment_path;
    STSYNC_CHECK_EQ(classify_tavern_content("data/default-user/chats/Alice/20261026.jsonl"),
                    TavernContentKind::kChat);
    STSYNC_CHECK_EQ(classify_tavern_content("default-user/worlds/Forest.json"),
                    TavernContentKind::kWorldbook);
    STSYNC_CHECK_EQ(classify_tavern_content("default-user/QuickReplies/Default.json"),
                    TavernContentKind::kPreset);
    STSYNC_CHECK_EQ(classify_tavern_content("default-user/settings.json"),
                    TavernContentKind::kSettings);
    STSYNC_CHECK_EQ(classify_tavern_content("characters/Hero.png"),
                    TavernContentKind::kCharacter);
    STSYNC_CHECK_EQ(classify_tavern_content("public/scripts/extensions/example/index.js"),
                    TavernContentKind::kOther);
    STSYNC_CHECK(is_supported_tavern_deployment_path("presets/Default.json"));
    STSYNC_CHECK(is_supported_tavern_deployment_path("QuickReplies/Default.json"));
    STSYNC_CHECK(is_supported_tavern_deployment_path("user/files/notes.txt"));
    STSYNC_CHECK(is_supported_tavern_deployment_path("user/files/nested/notes.dat"));
    STSYNC_CHECK(!is_supported_tavern_deployment_path("presets/Default.txt"));
    STSYNC_CHECK(!is_supported_tavern_deployment_path("user/files/../settings.json"));
    STSYNC_CHECK(!is_supported_tavern_deployment_path("user/files/.stsync/state.json"));
    STSYNC_CHECK(!is_supported_tavern_deployment_path("extensions/example/settings.json"));
    STSYNC_CHECK(!is_supported_tavern_deployment_path("data/default-user/presets/Default.json"));
}

STSYNC_TEST(directory_scan_finds_tavern_markers_and_reads_manifest) {
    TempTree tree("scan-markers");
    write_tavern(tree, "SillyTavern", "1.19.0");
    tree.write("SillyTavern/node_modules/left-pad/index.js", "module.exports = 1;\n");
    tree.write("SillyTavern/.git/HEAD", "ref: refs/heads/release\n");

    stsync::desktop::ScanOptions options;
    options.limits.max_depth = 6;
    const stsync::desktop::ScanResult scan =
        stsync::desktop::scan_directory_tree(tree.root(), options);
    STSYNC_CHECK(scan.ok());
    STSYNC_CHECK(scan.directories.size() >= static_cast<std::size_t>(3));

    const std::vector<stsync::core::DirectoryObservation> observations =
        stsync::desktop::to_directory_observations(scan);
    const auto contains = [](const std::vector<LayoutMarker>& markers, LayoutMarker marker) {
        return std::find(markers.begin(), markers.end(), marker) != markers.end();
    };
    const auto tavern = std::find_if(
        observations.begin(), observations.end(), [](const stsync::core::DirectoryObservation& item) {
            return item.relative_path == "SillyTavern";
        });
    STSYNC_CHECK(tavern != observations.end());
    if (tavern == observations.end()) {
        return;
    }
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kServerEntry));
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kOfficialPackage));
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kPackageManifest));
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kPublicAssets));
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kDataRoot));
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kDefaultUser));
    STSYNC_CHECK(contains(tavern->markers, LayoutMarker::kConfigFile));
    STSYNC_CHECK_EQ(tavern->package_name, std::string("sillytavern"));
    STSYNC_CHECK_EQ(tavern->version, std::string("1.19.0"));

    // The core must recognize the instance without help from the directory name.
    stsync::core::DetectOptions detect_options;
    const stsync::core::DetectionResult detection =
        stsync::core::detect_tavern_layout(observations, detect_options);
    STSYNC_CHECK(detection.ok());
    STSYNC_CHECK(detection.primary() != nullptr);
    if (detection.primary() != nullptr) {
        STSYNC_CHECK_EQ(detection.primary()->relative_path, std::string("SillyTavern"));
        STSYNC_CHECK_EQ(detection.primary()->kind, LayoutKind::kTavernDirect);
    }

    // Managed directories are reported as skipped instead of being descended into.
    const bool skipped_dependency =
        std::any_of(scan.notes.begin(), scan.notes.end(), [](const stsync::desktop::ScanNote& note) {
            return note.kind == stsync::desktop::ScanNoteKind::kSkippedManaged &&
                   note.relative_path.find("node_modules") != std::string::npos;
        });
    STSYNC_CHECK(skipped_dependency);
}

// A directory the process may not read must be reported as unreadable with a
// note, and must never look like an empty directory: the sync plan would take an
// empty directory for content that is simply not there. The case uses a denied
// ACL because that is the situation a real installation hits, and it is skipped
// when the ACL could not be applied (a non elevated share, or a non Windows
// host).
STSYNC_TEST(directory_scan_reports_a_denied_directory) {
#if !defined(_WIN32)
    return;
#else
    TempTree tree("scan-denied");
    write_tavern(tree, "SillyTavern", "1.19.0");
    tree.write("SillyTavern/private/secret.txt", "hidden\n");

    const std::string command = "icacls \"" + path_to_utf8(tree.root() / path_from_utf8("SillyTavern/private")) +
                                "\" /deny *S-1-1-0:(RX) >nul 2>&1";
    if (std::system(command.c_str()) != 0) {
        return;  // the environment refused the ACL: nothing to assert here
    }

    stsync::desktop::ScanOptions options;
    options.limits.max_depth = 6;
    const stsync::desktop::ScanResult scan =
        stsync::desktop::scan_directory_tree(tree.root(), options);

    // Restore access before the tree is removed by the destructor.
    const std::string restore = "icacls \"" +
                                path_to_utf8(tree.root() / path_from_utf8("SillyTavern/private")) +
                                "\" /remove:d *S-1-1-0 >nul 2>&1";
    std::system(restore.c_str());

    const stsync::desktop::ScannedDirectory* denied = nullptr;
    for (const stsync::desktop::ScannedDirectory& directory : scan.directories) {
        if (directory.relative_path == "SillyTavern/private") {
            denied = &directory;
        }
    }
    STSYNC_CHECK(denied != nullptr);
    if (denied == nullptr) {
        return;
    }
    STSYNC_CHECK(!denied->readable);
    STSYNC_CHECK(!denied->unreadable_reason.empty());
    const bool noted = std::any_of(
        scan.notes.begin(), scan.notes.end(), [](const stsync::desktop::ScanNote& note) {
            return note.kind == stsync::desktop::ScanNoteKind::kUnreadable &&
                   note.relative_path == "SillyTavern/private";
        });
    STSYNC_CHECK(noted);

    // The core turns the note into a detection note, so the interface can show
    // why a directory was left out.
    const std::vector<stsync::core::DirectoryObservation> observations =
        stsync::desktop::to_directory_observations(scan);
    for (const stsync::core::DirectoryObservation& observation : observations) {
        if (observation.relative_path == "SillyTavern/private") {
            STSYNC_CHECK(!observation.readable);
        }
    }
    STSYNC_CHECK(scan.unreadable_count() >= static_cast<std::size_t>(1));
#endif
}

STSYNC_TEST(directory_scan_reports_missing_root_and_cancels) {
    TempTree tree("scan-edge");
    write_tavern(tree, "inner/SillyTavern", "1.19.0");

    const stsync::desktop::ScanResult missing =
        stsync::desktop::scan_directory_tree(tree.root() / "definitely-missing");
    STSYNC_CHECK(!missing.ok());
    STSYNC_CHECK(!missing.root_readable);
    STSYNC_CHECK(!missing.notes.empty());

    // A cancel request stops the walk and is reported as such.
    stsync::desktop::ScanOptions options;
    options.cancelled = [] { return true; };
    const stsync::desktop::ScanResult cancelled =
        stsync::desktop::scan_directory_tree(tree.root(), options);
    STSYNC_CHECK(cancelled.cancelled);
    STSYNC_CHECK_EQ(cancelled.directories.size(), static_cast<std::size_t>(0));

    // Progress is reported for the root before any directory is read.
    std::vector<std::string> visited;
    stsync::desktop::ScanOptions progressed;
    progressed.limits.max_depth = 6;
    progressed.progress = [&visited](const std::string& relative, std::size_t) {
        visited.push_back(relative);
        return true;
    };
    const stsync::desktop::ScanResult walked =
        stsync::desktop::scan_directory_tree(tree.root(), progressed);
    STSYNC_CHECK(!walked.cancelled);
    STSYNC_CHECK(!visited.empty());
    STSYNC_CHECK_EQ(visited.front(), std::string());
}

STSYNC_TEST(scope_planning_separates_managed_content_from_user_content) {
    const std::vector<std::string> paths{
        "SillyTavern/server.js",
        "SillyTavern/package.json",
        "SillyTavern/data/default-user/settings.json",
        "SillyTavern/node_modules/left-pad/index.js",
        "SillyTavern/.git/HEAD",
        "SillyTavern/_sync-report/report.txt",
        "SillyTavern/.stsync/tasks.json",
        "SillyTavern/data/_cache/thumb.png",
        "角色卡/泽诺比娅.png",
        "世界书/设定.json",
        "预设/默认.json",
    };

    stsync::core::SyncScope tavern_only;
    tavern_only.kind = ScopeKind::kTavernOnly;
    tavern_only.tavern_relative_path = "SillyTavern";
    const stsync::core::ScopePlan tavern_plan =
        stsync::core::plan_scope(tavern_only, paths, stsync::core::default_exclusion_rules());
    STSYNC_CHECK(tavern_plan.managed_program >= static_cast<std::size_t>(2));
    STSYNC_CHECK(tavern_plan.user_content >= static_cast<std::size_t>(1));
    STSYNC_CHECK(tavern_plan.excluded >= static_cast<std::size_t>(3));
    STSYNC_CHECK(tavern_plan.outside >= static_cast<std::size_t>(3));

    const auto class_of = [&tavern_plan](const std::string& path) {
        for (const stsync::core::ScopeEntry& entry : tavern_plan.entries) {
            if (entry.relative_path == path) {
                return entry.content;
            }
        }
        return ContentClass::kOutsideScope;
    };
    STSYNC_CHECK_EQ(class_of("SillyTavern/server.js"), ContentClass::kManagedProgram);
    STSYNC_CHECK_EQ(class_of("SillyTavern/data/default-user/settings.json"),
                    ContentClass::kUserContent);
    STSYNC_CHECK_EQ(class_of("SillyTavern/node_modules/left-pad/index.js"),
                    ContentClass::kExcluded);
    STSYNC_CHECK_EQ(class_of("SillyTavern/.git/HEAD"), ContentClass::kExcluded);
    STSYNC_CHECK_EQ(class_of("SillyTavern/_sync-report/report.txt"), ContentClass::kExcluded);
    STSYNC_CHECK_EQ(class_of("SillyTavern/.stsync/tasks.json"), ContentClass::kExcluded);
    STSYNC_CHECK_EQ(class_of("角色卡/泽诺比娅.png"), ContentClass::kOutsideScope);

    stsync::core::SyncScope with_extras = tavern_only;
    with_extras.kind = ScopeKind::kTavernWithExtras;
    with_extras.extras = {"角色卡"};
    const stsync::core::ScopePlan extras_plan =
        stsync::core::plan_scope(with_extras, paths, stsync::core::default_exclusion_rules());
    STSYNC_CHECK(extras_plan.included() > tavern_plan.included());

    stsync::core::SyncScope whole;
    whole.kind = ScopeKind::kWholeMaterialSpace;
    const stsync::core::ScopePlan whole_plan =
        stsync::core::plan_scope(whole, paths, stsync::core::default_exclusion_rules());
    STSYNC_CHECK_EQ(whole_plan.outside, static_cast<std::size_t>(0));

    const std::string summary = stsync::desktop::describe_scope_plan(tavern_plan);
    STSYNC_CHECK(summary.find("受管理程序") != std::string::npos);
}

STSYNC_TEST(profile_scope_uses_the_recorded_scope) {
    Profile profile = make_profile("D:/space");
    profile.scope.kind = ScopeKind::kTavernWithExtras;
    profile.scope.tavern_relative_path = "酒馆/SillyTavern";
    profile.scope.extras = {"角色卡"};

    const std::vector<std::string> paths{"酒馆/SillyTavern/server.js",
                                         "酒馆/SillyTavern/data/default-user/x.json",
                                         "角色卡/甲.png", "角色卡/乙.png"};
    const stsync::core::ScopePlan plan = stsync::desktop::plan_profile_scope(profile, paths);
    STSYNC_CHECK_EQ(plan.outside, static_cast<std::size_t>(0));
    STSYNC_CHECK(plan.included() >= static_cast<std::size_t>(4));
}

STSYNC_TEST(profile_store_round_trip_and_backup_recovery) {
    TempTree tree("store");
    const fs::path file = tree.root() / "profile.json";
    ProfileStore store(file);

    STSYNC_CHECK(!store.exists());
    stsync::desktop::StoreResult missing;
    STSYNC_CHECK(!store.load(&missing).has_value());
    STSYNC_CHECK(missing.error.has_value());
    STSYNC_CHECK_EQ(missing.error.value(), stsync::desktop::StoreErrorKind::kMissing);

    Profile first = make_profile("D:/资料空间/一号");
    STSYNC_CHECK(store.save(first).ok);
    STSYNC_CHECK(store.exists());
    const std::optional<stsync::desktop::LoadedProfile> loaded = store.load();
    STSYNC_CHECK(loaded.has_value());
    if (loaded.has_value()) {
        STSYNC_CHECK(!loaded->recovered_from_backup);
        STSYNC_CHECK_EQ(loaded->profile.data_space_root, first.data_space_root);
    }

    // A second save keeps the first revision as the backup.
    Profile second = make_profile("D:/资料空间/二号");
    STSYNC_CHECK(store.save(second).ok);
    STSYNC_CHECK(fs::exists(store.backup_file()));

    // Corrupting the main file must fall back to the previous revision.
    {
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        stream << "{ this is not json";
    }
    const std::optional<stsync::desktop::LoadedProfile> recovered = store.load();
    STSYNC_CHECK(recovered.has_value());
    if (recovered.has_value()) {
        STSYNC_CHECK(recovered->recovered_from_backup);
        STSYNC_CHECK_EQ(recovered->profile.data_space_root, first.data_space_root);
        STSYNC_CHECK(!recovered->issues.empty());
    }

    STSYNC_CHECK(store.remove().ok);
    STSYNC_CHECK(!store.exists());
    STSYNC_CHECK(!fs::exists(store.backup_file()));
}

STSYNC_TEST(toolchain_locates_explicit_program_and_reports_version) {
    TempTree tree("toolchain");
    const std::string script = "版本 1.2.3\n";
    tree.write("工具.cmd", "@echo off\r\necho " + script);

    stsync::desktop::ToolQuery query;
    query.kind = stsync::desktop::ToolKind::kCustom;
    query.explicit_path = path_to_utf8(tree.root() / path_from_utf8("工具.cmd"));
    query.file_names = {"工具.cmd"};
    const stsync::desktop::ToolInfo found = stsync::desktop::locate_tool(query);
    STSYNC_CHECK(found.ok());
    STSYNC_CHECK_EQ(found.origin, stsync::desktop::ToolOrigin::kExplicit);

    // A missing tool reports no executable instead of failing.
    stsync::desktop::ToolQuery missing;
    missing.kind = stsync::desktop::ToolKind::kGit;
    missing.path_directories = {path_to_utf8(tree.root())};
    missing.known_locations = {tree.root()};
    const stsync::desktop::ToolInfo absent = stsync::desktop::locate_tool(missing);
    STSYNC_CHECK(!absent.ok());

    // The environment builder only adds the settings that were provided.
    const auto environment = stsync::desktop::build_tool_environment(
        "http://127.0.0.1:7890", "https://registry.example/", "https://mirror.example/");
    STSYNC_CHECK(environment.size() >= static_cast<std::size_t>(5));
    STSYNC_CHECK(stsync::desktop::build_tool_environment({}, {}, {}).empty());

    // npm must never resolve to the PowerShell script: CreateProcess cannot start
    // it, so the dependency stage would fail with "cannot start program" on a
    // machine that has npm installed.
    for (const std::string& name : stsync::desktop::default_file_names(stsync::desktop::ToolKind::kNpm)) {
        STSYNC_CHECK(name.find(".ps1") == std::string::npos);
    }
    const auto npm_names = stsync::desktop::default_file_names(stsync::desktop::ToolKind::kNpm);
    const bool has_cmd = std::find(npm_names.begin(), npm_names.end(), std::string("npm.cmd")) !=
                         npm_names.end();
    STSYNC_CHECK(has_cmd);
}

#ifdef _WIN32
STSYNC_TEST(toolchain_reads_unicode_environment_path_in_order) {
    TempTree tree("unicode-environment-path");
    tree.write("中文运行库/stsync-path-probe.exe", "first");
    tree.write("fallback/stsync-path-probe.exe", "second");
    struct RestorePath {
        std::wstring value;
        RestorePath() {
            wchar_t* original = nullptr;
            std::size_t len = 0;
            if (_wdupenv_s(&original, &len, L"PATH") == 0 && original != nullptr) {
                value = original;
                std::free(original);
            }
        }
        ~RestorePath() { _wputenv_s(L"PATH", value.c_str()); }
    } restore;
    const auto first = tree.root() / path_from_utf8("中文运行库");
    const auto second = tree.root() / "fallback";
    const std::wstring path = first.wstring() + L";" + second.wstring();
    STSYNC_CHECK(_wputenv_s(L"PATH", path.c_str()) == 0);
    stsync::desktop::ToolQuery query;
    query.kind = stsync::desktop::ToolKind::kCustom;
    query.file_names = {"stsync-path-probe.exe"};
    const auto found = stsync::desktop::locate_tool(query);
    STSYNC_CHECK(found.ok());
    STSYNC_CHECK_EQ(found.origin, stsync::desktop::ToolOrigin::kSystemPath);
    STSYNC_CHECK(found.executable == first / "stsync-path-probe.exe");
    query.bundled_roots = {second};
    const auto bundled = stsync::desktop::locate_tool(query);
    STSYNC_CHECK_EQ(bundled.origin, stsync::desktop::ToolOrigin::kBundled);
    STSYNC_CHECK(bundled.executable == second / "stsync-path-probe.exe");
}
#endif

STSYNC_TEST(install_plan_orders_stages_and_reports_missing_tools) {
    TempTree tree("install-plan");
    stsync::desktop::InstallRequest request;
    request.source = stsync::desktop::InstallSource::kOfficialGit;
    request.instance_id = "instance-1";
    request.instance_directory = tree.root() / "missing" / "SillyTavern";
    request.data_space_root = tree.root() / "missing";
    request.branch = "release";

    stsync::desktop::InstallTools no_tools;
    const stsync::desktop::InstallPlan blocked = stsync::desktop::plan_install(request, no_tools, false, false);
    STSYNC_CHECK(!blocked.ok());
    STSYNC_CHECK(blocked.blockers.size() >= static_cast<std::size_t>(3));

    stsync::desktop::InstallTools tools;
    tools.git.executable = path_from_utf8("C:/tools/git.exe");
    tools.node.executable = path_from_utf8("C:/tools/node.exe");
    tools.npm.executable = path_from_utf8("C:/tools/npm.exe");
    const stsync::desktop::InstallPlan plan =
        stsync::desktop::plan_install(request, tools, false, false);
    STSYNC_CHECK(plan.ok());

    // Every step of the plan follows the documented stage order. A stage that a
    // source does not need (a fresh checkout has no version alignment) is
    // legitimately absent, so presence is checked per source rather than for the
    // whole stage list.
    const std::vector<stsync::desktop::InstallStage> order =
        stsync::desktop::install_stage_order();
    std::size_t previous = 0;
    for (const stsync::desktop::InstallStep& step : plan.steps) {
        const auto position = std::find(order.begin(), order.end(), step.stage) - order.begin();
        STSYNC_CHECK(position < static_cast<std::ptrdiff_t>(order.size()));
        STSYNC_CHECK(static_cast<std::size_t>(position) >= previous);
        previous = static_cast<std::size_t>(position);
    }
    STSYNC_CHECK(plan.find(stsync::desktop::InstallStage::kFetchSource) != nullptr);
    STSYNC_CHECK(plan.find(stsync::desktop::InstallStage::kPrepareDependencies) != nullptr);
    STSYNC_CHECK(plan.find(stsync::desktop::InstallStage::kValidate) != nullptr);
    STSYNC_CHECK(plan.find(stsync::desktop::InstallStage::kRecordProfile) != nullptr);

    const stsync::desktop::InstallStep* fetch =
        plan.find(stsync::desktop::InstallStage::kFetchSource);
    STSYNC_CHECK(fetch != nullptr);
    if (fetch != nullptr) {
        STSYNC_CHECK(fetch->kind == stsync::desktop::InstallStepKind::kCommand);
        STSYNC_CHECK_EQ(fetch->arguments.front(), std::string("clone"));
    }

    // A takeover of an existing directory never downloads, and it is recordable
    // without Node: the missing component only limits what can run afterwards.
    // The directory has to exist, which is exactly what the takeover check says.
    stsync::desktop::InstallRequest takeover = request;
    takeover.source = stsync::desktop::InstallSource::kExistingDirectory;
    const stsync::desktop::InstallTools git_only = [] {
        stsync::desktop::InstallTools tools;
        tools.git.executable = path_from_utf8("C:/tools/git.exe");
        return tools;
    }();

    stsync::desktop::InstallPlan missing_directory =
        stsync::desktop::plan_install(takeover, git_only, true, true);
    STSYNC_CHECK(!missing_directory.ok());
    const bool reported_missing = std::any_of(
        missing_directory.blockers.begin(), missing_directory.blockers.end(),
        [](const stsync::desktop::InstallBlocker& blocker) {
            return blocker.tool == "instance_directory" &&
                   blocker.requirement == stsync::desktop::ToolRequirement::kRequired;
        });
    STSYNC_CHECK(reported_missing);

    TempTree takeover_tree("install-plan-takeover");
    write_tavern(takeover_tree, "SillyTavern", "1.19.0");
    takeover.instance_directory = takeover_tree.root() / path_from_utf8("SillyTavern");
    const stsync::desktop::InstallPlan takeover_plan =
        stsync::desktop::plan_install(takeover, git_only, true, true);
    STSYNC_CHECK(takeover_plan.find(stsync::desktop::InstallStage::kFetchSource) == nullptr);
    STSYNC_CHECK(takeover_plan.ok());
    // Node and npm stay visible as limitations without blocking the takeover.
    const bool node_optional = std::any_of(
        takeover_plan.blockers.begin(), takeover_plan.blockers.end(),
        [](const stsync::desktop::InstallBlocker& blocker) {
            return blocker.tool == "node" &&
                   blocker.requirement == stsync::desktop::ToolRequirement::kOptional;
        });
    STSYNC_CHECK(node_optional);

    const std::vector<std::string> locked_arguments = stsync::desktop::dependency_arguments(true);
    const std::vector<std::string> unlocked_arguments =
        stsync::desktop::dependency_arguments(false);
    STSYNC_CHECK_EQ(locked_arguments.size(), static_cast<std::size_t>(3));
    STSYNC_CHECK_EQ(unlocked_arguments.size(), static_cast<std::size_t>(3));
    STSYNC_CHECK(!locked_arguments.empty() && locked_arguments.front() == "ci");
    STSYNC_CHECK(!unlocked_arguments.empty() && unlocked_arguments.front() == "install");

    const std::string stamp = "20261015T000000Z";
    const std::string backup_name = path_to_utf8(
        stsync::desktop::plan_backup_directory(path_from_utf8("C:/space/SillyTavern"), stamp).filename());
    const std::string staging_name = path_to_utf8(
        stsync::desktop::plan_staging_directory(path_from_utf8("C:/space/SillyTavern"), stamp).filename());
    STSYNC_CHECK(backup_name.find(".stsync-backup-") == 0);
    STSYNC_CHECK(staging_name.find(".stsync-staging-") == 0);
}

STSYNC_TEST(install_mirror_field_is_consumed_without_rewriting_the_launcher_repository) {
    using namespace stsync::desktop;
    TempTree tree("mirror-plan");
    InstallRequest request;
    request.instance_id = "mirror";
    request.source = InstallSource::kLauncherInstall;
    request.install_launcher = true;
    request.launcher_directory = tree.root() / "Launcher";
    request.instance_directory = request.launcher_directory / "SillyTavern";
    request.mirror_url = "file:///dedicated/st.git";
    InstallTools tools;
    tools.git.executable = path_from_utf8("git.exe");
    const auto plan = plan_install(request, tools, false, false);
    const auto* fetch = plan.find(InstallStage::kFetchSource);
    const auto* launcher = plan.find(InstallStage::kFetchLauncher);
    STSYNC_CHECK(fetch != nullptr && launcher != nullptr);
    if (fetch && launcher) {
        const auto rewritten = std::find_if(fetch->environment.begin(), fetch->environment.end(),
            [](const auto& item) { return item.first == "GIT_CONFIG_KEY_0"; });
        STSYNC_CHECK(rewritten != fetch->environment.end());
        if (rewritten != fetch->environment.end()) {
            STSYNC_CHECK_EQ(rewritten->second, std::string("url.file:///dedicated/st.git.insteadOf"));
        }
        STSYNC_CHECK(std::none_of(launcher->environment.begin(), launcher->environment.end(),
            [](const auto& item) { return item.first == "GIT_CONFIG_KEY_0"; }));
    }
}

STSYNC_TEST(component_inventory_preserves_global_user_scopes_and_storage_limits) {
    using namespace stsync::desktop;
    TempTree tree("component-scopes");
    tree.write("public/scripts/extensions/third-party/noass/manifest.json",
               "{\"display_name\":\"NoAss\",\"version\":\"1.0.2\",\"js\":\"index.js\"}");
    tree.write("public/scripts/extensions/third-party/noass/index.js", "extension_settings");
    tree.write("data/user-1/extensions/noass/manifest.json", "{\"version\":\"2.0\"}");
    tree.write("data/user-1/extensions/noass/index.js", "indexedDB extension_settings");
    const auto report = scan_component_inventory(tree.root());
    STSYNC_CHECK(report.ok());
    STSYNC_CHECK_EQ(report.components.size(), std::size_t{2});
    if (report.components.size() == 2) {
        STSYNC_CHECK(report.components[0].scope == ComponentScope::kGlobalExtension);
        STSYNC_CHECK(report.components[1].scope == ComponentScope::kUserExtension);
        STSYNC_CHECK_EQ(report.components[0].box_name, std::string("NoAss"));
        STSYNC_CHECK(report.components[0].capability == ComponentCapability::kFileCoverageOnly);
        STSYNC_CHECK(report.components[1].capability == ComponentCapability::kAdaptationRequired);
        STSYNC_CHECK(!report.components[0].has_git);
    }
}

STSYNC_TEST(install_component_preparation_requires_opt_in_and_keeps_directory_blockers) {
    using namespace stsync::desktop;
    TempTree tree("component-consent");
    InstallRequest request;
    request.instance_id = "component-test";
    request.instance_directory = tree.root() / "new-tavern";
    request.data_space_root = tree.root();
    STSYNC_CHECK(!plan_install(request, {}, false, false).ok());
    request.prepare_missing_tools = true;
#if defined(_WIN32)
    STSYNC_CHECK(plan_install(request, {}, false, false).ok());
#else
    STSYNC_CHECK(!plan_install(request, {}, false, false).ok());
#endif
    request.instance_directory.clear();
    STSYNC_CHECK(!plan_install(request, {}, false, false).ok());
}

STSYNC_TEST(npm_invocation_rejects_incomplete_shims_without_shell_fallback) {
    using namespace stsync::desktop;
    TempTree tree("npm-shim-resolution");
    ToolInfo npm;
    ToolInfo node;
    npm.executable = tree.root() / "npm.CMD";
    node.executable = tree.root() / "node.exe";
    std::ofstream(npm.executable) << "@echo should-not-run";
    const auto incomplete = resolve_npm_invocation(npm, node, true);
    STSYNC_CHECK(!incomplete.ok());
    STSYNC_CHECK(incomplete.executable.empty());
    STSYNC_CHECK(incomplete.error.find("npm-cli.js") != std::string::npos);
    STSYNC_CHECK(incomplete.error.find("PATH") != std::string::npos);
    std::filesystem::create_directories(tree.root() / "node_modules/npm/bin/npm-cli.js");
    STSYNC_CHECK(!resolve_npm_invocation(npm, node, true).ok());
    std::filesystem::remove(tree.root() / "node_modules/npm/bin/npm-cli.js");
    std::ofstream(tree.root() / "node_modules/npm/bin/npm-cli.js") << "fixture";
    STSYNC_CHECK(!resolve_npm_invocation(npm, {}, true).ok());
    node.executable = tree.root() / "node.cmd";
    STSYNC_CHECK(!resolve_npm_invocation(npm, node, true).ok());
    const auto posix = resolve_npm_invocation(npm, {}, false);
    STSYNC_CHECK(posix.ok());
    STSYNC_CHECK(posix.executable == npm.executable);
}

STSYNC_TEST(npm_missing_is_unresolvable_even_when_plan_allows_recording) {
    using namespace stsync::desktop;
    TempTree tree("npm-missing-verification-gate");
    InstallRequest request;
    request.instance_id = "npm-missing";
    request.instance_directory = tree.root() / "not-created";
    request.data_space_root = tree.root();
    InstallTools tools;
    tools.git.executable = tree.root() / "git.exe";
    tools.node.executable = tree.root() / "node.exe";
    const auto plan = plan_install(request, tools, false, false);
    // Ordinary planning permits optional tools. Verification must additionally
    // gate source mutation on successful npm resolution, not just plan.ok().
    STSYNC_CHECK(plan.ok());
    STSYNC_CHECK(!resolve_npm_invocation(tools.npm, tools.node, true).ok());
    STSYNC_CHECK(!resolve_npm_invocation(tools.npm, tools.node, false).ok());
    STSYNC_CHECK(!std::filesystem::exists(request.instance_directory));
}

STSYNC_TEST(npm_invocation_rechecks_cli_for_each_preparation) {
    using namespace stsync::desktop;
    TempTree tree("npm-recheck");
    const auto cli = tree.root() / "node_modules/npm/bin/npm-cli.js";
    std::filesystem::create_directories(cli.parent_path());
    ToolInfo npm;
    ToolInfo node;
    npm.executable = tree.root() / "npm.cmd";
    node.executable = tree.root() / "node.exe";
    STSYNC_CHECK(std::ofstream(npm.executable) << "@exit /b 99\r\n");
    STSYNC_CHECK(std::ofstream(cli) << "fixture");
    STSYNC_CHECK(resolve_npm_invocation(npm, node, true).ok());
    STSYNC_CHECK(std::filesystem::remove(cli));
    const auto retry = resolve_npm_invocation(npm, node, true);
    STSYNC_CHECK(!retry.ok());
    STSYNC_CHECK(retry.executable.empty());
    STSYNC_CHECK(retry.prefix_arguments.empty());
    STSYNC_CHECK(std::filesystem::is_regular_file(npm.executable));
}

STSYNC_TEST(npm_invocation_keeps_nonstandard_paths_as_literal_arguments) {
    using namespace stsync::desktop;
    TempTree tree("npm-literal-paths");
    const auto npm_root = tree.root() / path_from_utf8("中文 npm & %PATH% ! (custom)");
    const auto node_root = tree.root() / "separate node";
    std::filesystem::create_directories(npm_root / "node_modules/npm/bin");
    std::filesystem::create_directories(node_root);
    const auto cli = npm_root / "node_modules/npm/bin/npm-cli.js";
    std::ofstream(cli) << "fixture";
    ToolInfo npm;
    ToolInfo node;
    npm.executable = npm_root / "npm.cmd";
    node.executable = node_root / "node.exe";
    const auto invocation = resolve_npm_invocation(npm, node, true);
    STSYNC_CHECK(invocation.ok());
    STSYNC_CHECK(invocation.executable == node.executable);
    STSYNC_CHECK_EQ(invocation.prefix_arguments.size(), std::size_t{1});
    STSYNC_CHECK_EQ(invocation.prefix_arguments.front(), path_to_utf8(cli));
    npm.executable = npm_root / "npm.EXE";
    const auto native = resolve_npm_invocation(npm, {}, true);
    STSYNC_CHECK(native.ok());
    STSYNC_CHECK(native.executable == npm.executable);
    STSYNC_CHECK(native.prefix_arguments.empty());
}

#if defined(_WIN32)
STSYNC_TEST(install_plan_reports_incomplete_npm_shim_as_required_blocker) {
    using namespace stsync::desktop;
    TempTree tree("npm-incomplete-plan");
    InstallTools tools;
    tools.git.executable = tree.root() / "git.exe";
    tools.node.executable = tree.root() / "node.exe";
    tools.npm.executable = tree.root() / "npm.cmd";
    InstallRequest request;
    STSYNC_CHECK(std::ofstream(tools.npm.executable) << "@exit /b 99\r\n");
    request.instance_id = "npm-blocked";
    request.instance_directory = tree.root();
    request.data_space_root = tree.root();
    const auto plan = plan_install(request, tools, false, false);
    STSYNC_CHECK(!plan.ok());
    STSYNC_CHECK(std::any_of(plan.blockers.begin(), plan.blockers.end(), [](const auto& blocker) {
        return blocker.tool == "npm" && blocker.requirement == ToolRequirement::kRequired;
    }));
    STSYNC_CHECK(plan.find(InstallStage::kPrepareDependencies)->executable.empty());
    Command command;
    command.executable = tools.npm.executable;
    const auto result = run_command_capture(command);
    STSYNC_CHECK(!result.started);
    STSYNC_CHECK(!result.failure.empty());
}
#endif

#if defined(_WIN32)
STSYNC_TEST(install_managed_npm_uses_node_without_shell_and_scoped_path) {
    using namespace stsync::desktop;
    TempTree tree("managed-npm");
    std::filesystem::create_directories(tree.root() / "node_modules/npm/bin");
    std::ofstream(tree.root() / "node_modules/npm/bin/npm-cli.js") << "fixture";
    InstallTools tools;
    tools.git.executable = tree.root() / "git.exe";
    tools.node.executable = tree.root() / "node.exe";
    tools.npm.executable = tree.root() / "npm.cmd";
    InstallRequest request;
    request.instance_id = "npm-test";
    request.instance_directory = tree.root();
    request.data_space_root = tree.root();
    const auto plan = plan_install(request, tools, false, false);
    const auto* step = plan.find(InstallStage::kPrepareDependencies);
    STSYNC_CHECK(step != nullptr);
    STSYNC_CHECK(step->executable == tools.node.executable);
    STSYNC_CHECK_EQ(step->arguments.front(), path_to_utf8(tree.root() / "node_modules/npm/bin/npm-cli.js"));
    STSYNC_CHECK(std::any_of(step->environment.begin(), step->environment.end(),
        [](const auto& variable) { return variable.first == "PATH"; }));
}
#endif

STSYNC_TEST(install_workspace_cancel_stops_before_starting_git) {
    using namespace stsync::desktop;
    InstallRequest request;
    ToolInfo git;
    git.executable = path_from_utf8("must-not-execute-git");
    int polls = 0;
    const auto state = inspect_git_workspace(request, git, [&]() { ++polls; return true; });
    STSYNC_CHECK(!state.inspected);
    STSYNC_CHECK_EQ(state.error, std::string("工作区检查已取消。"));
    STSYNC_CHECK_EQ(polls, 1);
}

STSYNC_TEST(maintenance_stop_version_does_not_adopt_a_later_manual_stop) {
    using namespace stsync::desktop;
    RunIntentState running;
    running.intent = RunIntent::kRunning;
    running.intent_version = 10;
    const auto expected = apply_intent(running, RunIntent::kStopped, false);
    STSYNC_CHECK_EQ(expected.intent_version, std::uint64_t{11});
    const auto manual = apply_intent(expected, RunIntent::kStopped, true);
    STSYNC_CHECK(manual.intent_version != expected.intent_version);
    STSYNC_CHECK(!manual.wants_running());
    const auto already_stopped = apply_intent(expected, RunIntent::kStopped, false);
    STSYNC_CHECK_EQ(already_stopped.intent_version, expected.intent_version);
}
