#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace stsync::material {

struct GroupBundlePlan {
    bool valid{false};
    bool ready{false};
    std::string error;
    std::vector<std::string> staged_paths;
    std::vector<std::string> already_present_paths;
    std::vector<std::string> unresolved_references;
};

// Resolves SillyTavern group member and chat identifiers only against explicit
// target and staged path inventories. Ambiguous or missing references stay
// pending; this function never guesses from display names.
GroupBundlePlan plan_group_bundle(std::string_view group_path, std::string_view group_json,
                                 const std::vector<std::string>& target_paths,
                                 const std::vector<std::string>& staged_paths);

}  // namespace stsync::material
