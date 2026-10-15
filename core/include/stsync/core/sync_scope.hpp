#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "stsync/core/tavern_layout.hpp"

namespace stsync::core {

// Sync scope: which parts of a material space take part in a mapping.
//
// The three entries offered by the interface are the tavern only, the tavern
// plus selected extra directories, and the whole material space. Every path in
// scope is classified into one of two task families: managed program content,
// which is aligned by version, and user content, which is synchronized as files.
// Both ends and the preview therefore agree on what a scope contains and why a
// path is excluded. The file system is never touched here.

enum class ScopeKind : std::uint8_t {
    kTavernOnly = 0,
    kTavernWithExtras,
    kWholeMaterialSpace,
};

const char* to_string(ScopeKind kind);

enum class ContentClass : std::uint8_t {
    kOutsideScope = 0,
    kManagedProgram,  // version-aligned tavern source
    kUserContent,     // user data and extra material, synchronized as files
    kExcluded,        // in scope but excluded by a rule
};

const char* to_string(ContentClass content);

enum class ScopeReason : std::uint8_t {
    kNone = 0,
    kOutsideSelectedScope,
    kTavernSource,
    kTavernData,
    kExtraMaterial,
    kExclusionRule,
    kExtraExclusion,
};

const char* to_string(ScopeReason reason);

struct SyncScope {
    ScopeKind kind{ScopeKind::kTavernOnly};
    std::string tavern_relative_path;  // relative to the material space root
    std::vector<std::string> extras;   // selected extra directories
    // Extra exclusions on top of the default rules, for example a nested mapping
    // that is managed on its own.
    std::vector<std::string> exclusions;
};

struct ScopeEntry {
    std::string relative_path;
    ContentClass content{ContentClass::kOutsideScope};
    ScopeReason reason{ScopeReason::kNone};
    ExclusionReason exclusion{ExclusionReason::kSyncMetadata};
};

struct ScopePlan {
    std::vector<ScopeEntry> entries;  // in the order the caller listed the paths
    std::size_t managed_program{0};
    std::size_t user_content{0};
    std::size_t excluded{0};
    std::size_t outside{0};

    std::size_t included() const { return managed_program + user_content; }
};

// Classifies every path of the material space against one scope. Paths are
// relative to the material space root and use '/' or the native separator.
ScopePlan plan_scope(const SyncScope& scope, const std::vector<std::string>& paths,
                     const std::vector<ExclusionRule>& rules = default_exclusion_rules());

}  // namespace stsync::core