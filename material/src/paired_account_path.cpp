#include "stsync/material/paired_account_path.hpp"

#include <algorithm>
#include <string>

#include "stsync/core/relative_path.hpp"

namespace stsync::material {
namespace {
bool ascii_alnum(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'); }

std::string lower(std::string_view value) {
    std::string result(value);
    for (auto& ch : result) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return result;
}

bool any(std::string_view value, std::initializer_list<std::string_view> list) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

bool local_only(std::string_view key, bool include_cache) {
    if (include_cache) {
        return key == ".stsync";
    }
    return key.starts_with('.') ||
           any(key, {"_storage", "backups", "vectors", "thumbnails", "node_modules"});
}
}  // namespace

bool paired_account_handle(std::string_view handle) {
    // SillyTavern currently registers slugified handles. Treat an unrecognized
    // legacy form as held, not as proof of an account or an anonymous root.
    return !handle.empty() && handle.size() <= 255 && ascii_alnum(handle.front()) &&
        ascii_alnum(handle.back()) && std::all_of(handle.begin(), handle.end(),
            [](char ch) { return ascii_alnum(ch) || ch == '-'; }) && !local_only(handle, false);
}

std::optional<PairedAccountPath> paired_account_path(std::string_view logical, bool include_cache) {
    if (!logical.starts_with("data/")) return std::nullopt;
    const auto path = core::normalize_relative_path(logical, core::PathRules::windows());
    if (!path.ok() || path.path.value != logical || path.path.components.size() < 3) return std::nullopt;
    const auto rest = logical.substr(5);
    const auto offset = rest.find('/');
    const auto account = rest.substr(0, offset);
    const auto relative = rest.substr(offset + 1);
    using Route = PairedMaterialRoute;
    const auto result = [&](Route route) { return PairedAccountPath{logical, account, relative, route}; };
    if (std::any_of(path.path.components.begin() + 1, path.path.components.end(),
                    [include_cache](const auto& component) { return local_only(lower(component), include_cache); }))
        return result(Route::kPrivate);
    if (!paired_account_handle(account)) return result(Route::kHeld);
    const auto first = lower(path.path.components[2]);
    const auto size = path.path.components.size();
    if (size >= 4 && (first == "groups" || first == "group chats")) return result(Route::kGroup);
    // All remaining non-cache account files (including settings.json with custom appearance &
    // extension settings, openai settings presets, secrets.json, extensions, themes,
    // characters, chats, worlds, user files) sync intact over the encrypted LAN copy lane.
    return result(Route::kCopy);
}

}  // namespace stsync::material
