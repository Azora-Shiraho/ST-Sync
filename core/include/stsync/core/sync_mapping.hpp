#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/core/relative_path.hpp"

namespace stsync::core {

// Mapping validation for a device pair.
//
// A mapping records a stable identity and the two relative roots it relates
// inside the material spaces of both ends. Files are compared by their relative
// path inside the mapping, so two mappings must never manage the same actual
// file: a range nested in another range has to be excluded from the parent, and
// target roots must not collide. Higher layouts that map separate directories to
// different target directories stay valid because their ranges do not overlap.

struct MappingRange {
    std::string mapping_id;
    std::string source_relative;  // relative to the source material space root
    std::string target_relative;  // relative to the target material space root
    // Sub-ranges of this mapping that another mapping manages on its own.
    std::vector<std::string> excluded_source;
    std::vector<std::string> excluded_target;
    bool enabled{true};
};

enum class MappingIssueKind : std::uint8_t {
    kEmptyMappingId = 0,
    kDuplicateMappingId,
    kInvalidSource,
    kInvalidTarget,
    kDuplicateSourceRange,
    kSourceNestedNotExcluded,
    kTargetCollision,
    kTargetNestedNotExcluded,
    kTargetCaseCollision,
};

const char* to_string(MappingIssueKind kind);

struct MappingIssue {
    MappingIssueKind kind{MappingIssueKind::kEmptyMappingId};
    std::string mapping_id;
    std::string related_mapping_id;  // empty when the issue is local to one mapping
    std::string path;
    std::string detail;
};

struct MappingValidation {
    std::vector<MappingIssue> blocking;    // configuration must be corrected
    std::vector<MappingIssue> advisories;  // target compatibility hints for preview
    bool ok() const { return blocking.empty(); }
};

// Validates the mapping set against the target file system rules. Disabled
// mappings take part only in identity checks, so a relation can be prepared
// before it is enabled.
MappingValidation validate_mappings(const std::vector<MappingRange>& mappings,
                                    const PathRules& target_rules = PathRules{});

// True when both relative ranges describe the same directory or one contains the
// other.
bool ranges_overlap(std::string_view left, std::string_view right);

}  // namespace stsync::core