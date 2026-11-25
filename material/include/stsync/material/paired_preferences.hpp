#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace stsync::material {

enum class PairedPreferenceKind { kSettings, kOpenAiPreset };

// Versioned, canonical, connection-free wire data. nullopt means the
// document cannot be projected and must be held, never copied as raw bytes.
std::optional<std::string> project_paired_preferences(
    PairedPreferenceKind kind, std::string_view local);

// Replace only existing portable leaf values, keeping all other bytes local.
// Missing or differently shaped leaves are held until a schema supports that
// migration. The caller still owns stopped-writer, raw target CAS and readback.
std::optional<std::string> apply_paired_preferences(
    PairedPreferenceKind kind, std::string_view target, std::string_view portable);

}  // namespace stsync::material
