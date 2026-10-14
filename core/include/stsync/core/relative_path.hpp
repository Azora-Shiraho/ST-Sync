#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace stsync::core {

enum class PathIssue : std::uint8_t {
    kEmpty = 0,
    kAbsolute,
    kDriveLetter,
    kDevicePathPrefix,
    kTraversal,
    kCurrentDirectory,
    kEmptyComponent,
    kControlCharacter,
    kInvalidCharacter,
    kTrailingSpaceOrDot,
    kReservedName,
    kComponentTooLong,
    kPathTooLong,
    kInvalidUtf8,
    // Advisories: reported for the target compatibility preview, not blocking.
    kBackslashLiteral,
    kCombiningSequence,
    kNonAsciiCaseAmbiguity,
    kCaseCollision,
};

struct PathIssueRecord {
    PathIssue issue{PathIssue::kEmpty};
    std::string component;  // empty when the issue applies to the whole path
    std::string detail;
};

// Capability description of one side's file system. Both ends report their own
// rules; the peer's blocking issues are produced with the peer's rule set.
struct PathRules {
    bool case_sensitive{true};
    bool preserves_case{true};
    bool backslash_is_separator{false};
    bool forbids_trailing_space_or_dot{false};
    bool forbids_reserved_names{false};
    bool forbids_control_characters{true};
    std::size_t max_component_bytes{255};
    std::size_t max_path_bytes{4096};
    std::string invalid_characters;
    std::vector<std::string> reserved_names;     // base name before the first dot
    std::vector<std::string> reserved_prefixes;  // followed by a single digit

    static PathRules posix();
    static PathRules windows();
};

struct NormalizedPath {
    std::string value;  // '/'-separated, no leading, trailing or duplicate '/'
    std::vector<std::string> components;

    bool empty() const { return components.empty(); }
    std::string leaf() const;
    std::string parent() const;
    bool operator==(const NormalizedPath& other) const = default;
};

struct PathValidation {
    NormalizedPath path;
    std::vector<PathIssueRecord> blocking;
    std::vector<PathIssueRecord> advisories;

    bool ok() const { return blocking.empty(); }
    bool has_blocking(PathIssue issue) const;
    bool has_advisory(PathIssue issue) const;
};

// Normalizes a raw relative path and validates it against the target rules.
// Absolute paths, traversal and platform-forbidden names are blocking issues.
PathValidation normalize_relative_path(std::string_view raw, const PathRules& rules);

// Comparison key used for collision detection and baseline lookup.
std::string fold_for_comparison(std::string_view path, const PathRules& rules);

struct CaseCollision {
    std::string first;
    std::string second;
    std::string fold_key;
};

std::vector<CaseCollision> detect_case_collisions(const std::vector<std::string>& paths,
                                                  const PathRules& rules);

const char* to_string(PathIssue issue);

}  // namespace stsync::core