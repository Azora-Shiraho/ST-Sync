#include "stsync/material/paired_inventory.hpp"

#include <algorithm>
#include <map>
#include <set>

#include "stsync/core/relative_path.hpp"
#include "stsync/material/paired_preferences.hpp"

namespace stsync::material {
namespace {
std::string fold(std::string_view p) {
    return core::fold_for_comparison(p, core::PathRules::windows());
}
bool private_path(std::string_view p, bool include_cache) {
    while (!p.empty()) {
        const auto index = p.find('/');
        const auto part = fold(p.substr(0, index));
        if (include_cache) {
            if (part == ".stsync") return true;
        } else {
            if (part.starts_with('.') || part == "_storage" || part == "backups" ||
                part == "vectors" || part == "thumbnails" || part == "node_modules") return true;
        }
        if (index == p.npos) break;
        p.remove_prefix(index + 1);
    }
    return false;
}
}  // namespace

PairedInventoryResult assemble_paired_inventory(
    bool complete, const std::vector<std::string>& matchedAccounts,
    const std::vector<PairedInventoryObservation>& observations,
    const PairedInventoryReaders& readers,
    bool include_cache) {
    using E = PairedInventoryError;
    using R = PairedMaterialRoute;
    if (!complete || !readers.readContentId || !readers.readPrivateDocument || !readers.stillCurrent)
        return {{}, E::kIncomplete};
    if (observations.size() > 50'000 || matchedAccounts.size() > 4096) return {{}, E::kBound};
    std::set<std::string, std::less<>> accounts;
    for (const auto& owner : matchedAccounts)
        if (!paired_account_handle(owner) || !accounts.insert(owner).second) return {{}, E::kUnsafeName};
    PairedInventory result;
    std::set<std::string> seen;
    std::set<std::string> nodes;
    std::map<std::string, std::pair<std::string, bool>, std::less<>> folded;
    std::uint64_t bytes = 0;
    for (const auto& observation : observations) {
        if (!readers.stillCurrent()) return {{}, E::kChanged};
        if (observation.kind == PairedInventoryObservation::Kind::kUnknown) return {{}, E::kIncomplete};
        if (!seen.insert(observation.rootRelativePath).second) return {{}, E::kUnsafeName};
        const auto normalized = core::normalize_relative_path(observation.rootRelativePath, core::PathRules::windows());
        if (!normalized.ok() || normalized.path.value != observation.rootRelativePath ||
            normalized.path.value.size() > 4091) return {{}, E::kUnsafeName};
        if (private_path(observation.rootRelativePath, include_cache)) continue;
        const auto& components = normalized.path.components;
        const bool regular = observation.kind == PairedInventoryObservation::Kind::kRegular;
        std::string prefix;
        for (std::size_t i=0; i<components.size(); ++i) {
            if (i) prefix += '/';
            prefix += components[i];
            if (nodes.insert(prefix).second && nodes.size() > 50'000) return {{}, E::kBound};
            const bool directory = i + 1 < components.size() || !regular;
            const auto [item, fresh] = folded.try_emplace(fold(prefix), prefix, directory);
            if (!fresh && (item->second.first != prefix || item->second.second != directory))
                return {{}, E::kUnsafeName};
        }
        if (!regular) continue;  // scan attests directories, not redirects/special files
        // SillyTavern stores its session-signing key at the data root. Keep it device-local.
        if (!include_cache && observation.rootRelativePath == "cookie-secret.txt") continue;
        const auto path = "data/" + observation.rootRelativePath;
        const auto route = paired_account_path(path, include_cache);
        if (!route || route->route == R::kHeld || !accounts.contains(route->account)) {
            ++result.held;
            continue;
        }
        if (route->route == R::kPrivate) continue;
        std::optional<core::ContentId> id;
        if (route->route == R::kSettings || route->route == R::kOpenAiPreset) {
            const auto raw = readers.readPrivateDocument(*route);
            if (!raw) return {{}, E::kChanged};
            const auto kind = route->route == R::kSettings
                ? PairedPreferenceKind::kSettings : PairedPreferenceKind::kOpenAiPreset;
            const auto projected = project_paired_preferences(kind, *raw);
            if (!projected) {
                ++result.held;
                continue;
            }
            id = core::ContentId{projected->size(), core::ContentDigest::from_bytes(*projected), 0};
        } else {
            id = readers.readContentId(*route);
        }
        if (!id || !id->has_identity()) return {{}, E::kChanged};
        if (result.entries.size() >= 4096 || id->size_bytes > 8ull * 1024 * 1024 * 1024 ||
            id->size_bytes > 64ull * 1024 * 1024 * 1024 - bytes) return {{}, E::kBound};
        bytes += id->size_bytes;
        result.entries.push_back({path, *id, route->route});
    }
    if (!readers.stillCurrent()) return {{}, E::kChanged};
    std::sort(result.entries.begin(), result.entries.end(),
        [](const auto& x, const auto& y) { return x.path < y.path; });
    return {std::move(result), E::kNone};
}

}  // namespace stsync::material
