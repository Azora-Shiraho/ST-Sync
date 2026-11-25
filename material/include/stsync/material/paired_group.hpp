#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/core/content.hpp"

namespace stsync::material {

using PairedGroupCatalog = std::map<std::string, core::ContentId, std::less<>>;
struct PairedGroupMember {
    std::string path;  // Full, account-qualified wire key.
    std::optional<core::ContentId> targetBefore;
    core::ContentId selected;
    bool write{false};
};

// Derives the complete ordered member plan from one selected group. All
// catalogs contain verified observations; targetComplete must establish real
// absence. Persist the returned plan before applying any member.
std::optional<std::vector<PairedGroupMember>> plan_paired_group(
    std::string_view definition, std::string_view json,
    const PairedGroupCatalog& selectedSource, const PairedGroupCatalog& target,
    const PairedGroupCatalog& staged, bool targetComplete);

}  // namespace stsync::material
