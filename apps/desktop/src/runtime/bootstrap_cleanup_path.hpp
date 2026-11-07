#pragma once

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace stsync::desktop::detail {

// Used only after the snapshot's canonical root, owner and entry type checks.
// Extended syntax avoids the Win32 MAX_PATH limit without changing settings.
inline std::optional<std::wstring> bootstrap_windows_extended_path(std::wstring path) {
    std::replace(path.begin(), path.end(), L'/', L'\\');
    const bool extended = path.starts_with(L"\\\\?\\");
    std::wstring_view rest(path);
    if (extended) rest.remove_prefix(4);
    bool unc = false;
    if (extended && rest.starts_with(L"UNC\\")) { unc = true; rest.remove_prefix(4); }
    else if (!extended && rest.starts_with(L"\\\\")) { unc = true; rest.remove_prefix(2); }
    else if (rest.size() < 3 || rest[1] != L':' || rest[2] != L'\\' ||
             !((rest[0] >= L'A' && rest[0] <= L'Z') || (rest[0] >= L'a' && rest[0] <= L'z'))) return std::nullopt;
    if (unc) {
        const auto server_end = rest.find(L'\\');
        if (server_end == std::wstring_view::npos || server_end == 0 || server_end + 1 == rest.size() ||
            rest[server_end + 1] == L'\\') return std::nullopt;
    }
    // Extended paths do not normalize dot components. Do not reinterpret a
    // relative or device path, or change the target by dropping normalization.
    auto components = unc ? rest : rest.substr(3);
    while (!components.empty()) {
        const auto end = components.find(L'\\');
        const auto component = components.substr(0, end);
        if (component.empty() || component.back() == L'.' || component.back() == L' ' ||
            component.find(L':') != std::wstring_view::npos)
            return std::nullopt;
        if (end == std::wstring_view::npos) break;
        components.remove_prefix(end + 1);
    }
    if (extended) return path;
    return unc ? std::wstring(L"\\\\?\\UNC\\") + std::wstring(rest) : std::wstring(L"\\\\?\\") + path;
}

inline std::optional<std::filesystem::path> bootstrap_cleanup_permissions_path(const std::filesystem::path& path) {
#if defined(_WIN32)
    const auto extended = bootstrap_windows_extended_path(path.native());
    if (!extended) return std::nullopt;
    return std::filesystem::path(*extended);
#else
    return path;
#endif
}

} // namespace stsync::desktop::detail
