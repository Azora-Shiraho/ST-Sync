#pragma once

// Directory profile: the persistent description of one material space.
//
// A profile records where the material space is, which instance is active, the
// sync scope and the mapping set. Instances are relative to the material space
// so the profile keeps its meaning when the space moves. This module is
// platform independent and Qt free, so profiles, scope planning and mapping
// validation can be tested without a window, and the same model can be reused by
// the Android host later.
//
// Layer split (see apps/desktop/README.md):
//   engine   readable on every platform, no Qt, no window
//   runtime  Qt and operating-system services (processes, event loop)
//   ui       pages and dialogs

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "stsync/core/sync_mapping.hpp"
#include "stsync/core/sync_scope.hpp"
#include "stsync/core/tavern_layout.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::desktop {

// How an instance is kept at the right program version. The enum values are part
// of the stored profile: keep the numbers when adding a method.
enum class SyncMethod : std::uint8_t {
    kFileSync = 0,  // no repository: program content is synchronized as files
    kGitSource = 1, // managed checkout, aligned by commit
};

// One tavern installation inside the material space.
struct TavernInstance {
    std::string instance_id;    // stable identity, never reused
    std::string display_name;   // leaf name hint for the interface
    std::string relative_path;  // relative to the material space root, '/' separated
    std::string entry_relative_path;  // run entry relative to the instance root
    std::string data_relative_path;   // user data root, empty when unknown
    std::string version_hint;
    std::string launcher_relative_path;  // optional launcher that owns the instance
    std::string branch{"release"};
    std::string commit;  // version identity of managed program content
    SyncMethod sync_method{SyncMethod::kFileSync};
    bool active{false};
};

// A saved mapping: the core mapping range plus the device it relates to.
struct ProfileMapping {
    std::string mapping_id;
    std::string device_id;
    std::string device_name;
    core::MappingRange range;
};

struct Profile {
    int schema_version{1};
    std::string profile_id;
    std::string display_name;
    std::string data_space_root;  // absolute path, stored as UTF-8
    std::string launcher_root;    // relative to the material space, may be empty
    std::string created_utc;
    std::string updated_utc;

    std::vector<TavernInstance> instances;
    core::SyncScope scope;
    std::vector<ProfileMapping> mappings;

    // The active instance, or nullptr when the profile has none yet.
    const TavernInstance* active_instance() const;
    const TavernInstance* find_instance(const std::string& instance_id) const;
    // Empty when nothing is missing.
    std::string active_instance_id() const;
};

// Validation of a profile as a whole: identity, layout, scope and mapping set.
// Core mapping rules stay in stsync::core; this report only adds the checks that
// need the profile around them.
enum class ProfileIssueKind : std::uint8_t {
    kEmptyRoot = 0,
    kRootNotAbsolute,
    kNoInstance,
    kDuplicateInstanceId,
    kInstanceOutsideRoot,
    kInvalidInstancePath,
    kActiveInstanceMissing,
    kActiveInstanceNotUnique,
    kScopeRootMissing,
    kMissingMappingDevice,
    kMappingValidationFailed,
};

const char* to_string(ProfileIssueKind kind);

struct ProfileIssue {
    ProfileIssueKind kind{ProfileIssueKind::kEmptyRoot};
    std::string path;   // offending relative path when the issue has one
    std::string detail; // human readable, Simplified Chinese
};

struct ProfileReport {
    std::vector<ProfileIssue> blocking;
    std::vector<core::MappingIssue> mapping_blocking;
    std::vector<core::MappingIssue> mapping_advisories;

    bool ok() const { return blocking.empty() && mapping_blocking.empty(); }
};

// Validates identity, paths and scope; mapping rules come from the core.
ProfileReport validate_profile(const Profile& profile,
                               const core::PathRules& target_rules = core::PathRules{});

// Scope entries for every recorded path of the material space. The caller
// supplies relative paths (from a directory scan), the core classifies them.
core::ScopePlan plan_profile_scope(const Profile& profile,
                                   const std::vector<std::string>& relative_paths);

// Mapping ranges of the profile, in stored order.
std::vector<core::MappingRange> mapping_ranges(const Profile& profile);

// Joins a relative path onto the material space root with the platform
// separator. An empty relative path returns the root itself.
std::string resolve_relative(const std::string& root, const std::string& relative_path);

// Relative path of `absolute` inside `root`, '/'-separated and without a leading
// separator. Returns std::nullopt when `absolute` is not inside `root`.
std::optional<std::string> relative_inside(const std::string& root, const std::string& absolute);

// Rejects relative paths that leave the space or carry a drive or UNC prefix,
// matching the rule set used for mapping roots.
bool is_safe_relative_path(const std::string& relative_path);

// JSON form used by the profile file. Encoding writes schema_version and every
// field; decoding accepts missing optional fields.
protocol::JsonValue profile_to_json(const Profile& profile);
// Returns std::nullopt when the document is not a profile of a known schema.
std::optional<Profile> profile_from_json(const protocol::JsonValue& value);

}  // namespace stsync::desktop
