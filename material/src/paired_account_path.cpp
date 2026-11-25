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

bool local_only(std::string_view key) {
    return key.starts_with('.') || any(key, {"_storage", "secrets", "secrets.json", "credentials",
        "accounts", "tokens", "backups", "vectors", "thumbnails", "node_modules"});
}
}  // namespace

bool paired_account_handle(std::string_view handle) {
    // SillyTavern currently registers slugified handles. Treat an unrecognized
    // legacy form as held, not as proof of an account or an anonymous root.
    return !handle.empty() && handle.size() <= 255 && ascii_alnum(handle.front()) &&
        ascii_alnum(handle.back()) && std::all_of(handle.begin(), handle.end(),
            [](char ch) { return ascii_alnum(ch) || ch == '-'; }) && !local_only(handle);
}

std::optional<PairedAccountPath> paired_account_path(std::string_view logical) {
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
                    [](const auto& component) { return local_only(lower(component)); }))
        return result(Route::kPrivate);
    if (!paired_account_handle(account)) return result(Route::kHeld);
    const auto first = lower(path.path.components[2]);
    const auto last = lower(path.path.components.back());
    const auto size = path.path.components.size();
    const bool json = last.ends_with(".json");
    if (size == 3 && first == "settings.json") return result(Route::kSettings);
    if (size >= 4 && first == "openai settings" && json) return result(Route::kOpenAiPreset);
    if (size >= 4 && (first == "groups" || first == "group chats")) return result(Route::kGroup);
    if (size >= 4 && ((first == "characters" && last.ends_with(".png")) ||
         (first == "chats" && last.ends_with(".jsonl")) || (first == "worlds" && json) ||
         any(first, {"backgrounds", "user avatars"}) ||
         (first == "user" && size >= 5 && lower(path.path.components[3]) == "files")))
        return result(Route::kCopy);
    // Unknown configuration, extension material and executable content cannot
    // use the byte-copy lane based on the folder name alone.
    return result(Route::kHeld);
}

}  // namespace stsync::material
