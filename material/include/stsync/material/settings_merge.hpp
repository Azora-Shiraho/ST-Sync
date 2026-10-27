#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stsync::material {

enum class SettingsSide {
    kTarget,
    kIncoming,
};

struct SettingsResolution {
    std::string path;
    SettingsSide side{SettingsSide::kTarget};
};

struct SettingsConflict {
    std::string path;
    std::optional<std::string> baseline_json;
    std::optional<std::string> target_json;
    std::optional<std::string> incoming_json;
    std::optional<SettingsSide> resolution;
};

struct SettingsMergeResult {
    bool valid{false};
    bool ready{false};
    std::string merged_json;
    std::string error;
    std::vector<SettingsConflict> conflicts;
    std::vector<std::string> preserved_target_fields;
};

// Merges shared fields against their last common snapshot. Device preferences
// and credentials remain from the target; unknown fields remain in the merged
// JSON. Extension namespaces are treated as complete values when both sides
// changed them. Unresolved conflicts retain the target value in the preview.
SettingsMergeResult merge_tavern_settings(
    std::string_view baseline_json, std::string_view target_json,
    std::string_view incoming_json,
    const std::vector<SettingsResolution>& resolutions = {});

const char* to_string(SettingsSide side);

}  // namespace stsync::material
