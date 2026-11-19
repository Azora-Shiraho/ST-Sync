#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace stsync::desktop {
// A task marker, not a URL and never a stored Git remote.
// 2026-11-19: provider's public release ref matched upstream
// 06bde939fb1e9c4c8d8641d810f0a916b5bce127. No clone verification performed.
// Provider advertises daily synchronization; a newer upstream ref may be absent.
inline constexpr std::string_view kBuiltinGitMirror = "builtin:gitee-st-v1";

inline std::optional<std::string> builtin_git_mirror(std::string_view official) {
    struct Entry { std::string_view official; std::string_view mirror; };
    static constexpr Entry entries[] = {
        {"https://github.com/SillyTavern/SillyTavern",
         "https://gitee.com/mirrors/sillytavern.git"},
        {"https://github.com/SillyTavern/SillyTavern.git",
         "https://gitee.com/mirrors/sillytavern.git"},
    };
    for (const auto& entry : entries)
        if (official == entry.official) return std::string(entry.mirror);
    // No prefix, host-wide, case-folding or arbitrary/custom URL rewrite.
    // Launcher is intentionally absent until repository/ref integrity is checked.
    return std::nullopt;
}
}  // namespace stsync::desktop
