#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

#include "stsync/core/content.hpp"

namespace stsync::desktop {

// Display-only, never a sync identity or an instruction to change references.
struct TavernObjectSummary {
    bool recognized{false};
    std::string title;
    std::string detail;
};

struct TavernSummaryBudget {
    std::size_t remaining_bytes{16 * 1024 * 1024};
    std::size_t remaining_files{128};
};
inline constexpr std::size_t kTavernSummaryMaxFileBytes = 2 * 1024 * 1024;

bool supports_tavern_summary(std::string_view relative_path);
TavernObjectSummary summarize_tavern_bytes(std::string_view relative_path, std::string_view bytes);
// Reads only a regular, non-symlink file below the supplied root, within budget.
// A summary is published only when bytes exactly match the manifest snapshot.
TavernObjectSummary read_tavern_summary(const std::filesystem::path& root,
    std::string_view relative_path, const core::EntrySnapshot& observed, TavernSummaryBudget& budget);

}  // namespace stsync::desktop
