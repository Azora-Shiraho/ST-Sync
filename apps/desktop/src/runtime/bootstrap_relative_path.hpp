#pragma once

#include <filesystem>
#include <string>

namespace stsync::desktop::detail {

// Filesystem paths use native separators; index paths use the generic syntax.
// Do not replace backslash bytes: on POSIX those can be literal filename bytes
// and must remain visible to the existing wire-path rejection checks.
inline std::string bootstrap_relative_path_utf8(const std::filesystem::path& path,
                                                const std::filesystem::path& root) {
    const auto relative = path.lexically_relative(root).generic_u8string();
    return std::string(relative.begin(), relative.end());
}

} // namespace stsync::desktop::detail
