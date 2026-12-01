#include "stsync/material/paired_group.hpp"

#include <set>

#include "stsync/material/group_bundle.hpp"
#include "stsync/material/paired_account_path.hpp"
#include "stsync/core/utf8.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::material {

std::optional<std::vector<PairedGroupMember>> plan_paired_group(
    std::string_view definition, std::string_view json, const PairedGroupCatalog& selectedSource,
    const PairedGroupCatalog& target, const PairedGroupCatalog& staged, bool targetComplete) {
    const auto path = paired_account_path(definition);
    if (!targetComplete || !path || path->route != PairedMaterialRoute::kGroup ||
        !path->relative.starts_with("groups/") || !path->relative.ends_with(".json") ||
        path->relative.substr(7).find('/') != std::string_view::npos ||
        selectedSource.size() > 4096 || target.size() > 4096 || staged.size() > 4096 ||
        json.size() > 16 * 1024 * 1024 || !core::utf8::is_well_formed(json)) return std::nullopt;
    const auto record = protocol::parse_json(json, nullptr, {16 * 1024 * 1024, 64, 16 * 1024 * 1024});
    if (!record || !record->is_object()) return std::nullopt;
    for (const auto key : {"id", "chat_id"})
        if (const auto* item = record->find(key); item && !item->is_string()) return std::nullopt;
    if (const auto* items = record->find("chats"); items && !items->is_array()) return std::nullopt;
    const auto source = selectedSource.find(definition);
    const auto groupStage = staged.find(definition);
    const core::ContentId bytes{json.size(), core::ContentDigest::from_bytes(json), 0};
    if (source == selectedSource.end() || groupStage == staged.end() ||
        !source->second.same_content(bytes) || !groupStage->second.same_content(bytes)) return std::nullopt;

    std::vector<std::string> already, candidates;
    for (const auto& [full, desired] : selectedSource) {
        const auto item = paired_account_path(full);
        if (!item || item->account != path->account) continue;
        if (!desired.has_identity()) return std::nullopt;
        const auto dst = target.find(full);
        if (dst != target.end() && dst->second.same_content(desired)) {
            already.emplace_back(item->relative);
        } else if (const auto stagedFile = staged.find(full);
                   stagedFile != staged.end() && stagedFile->second.same_content(desired)) {
            candidates.emplace_back(item->relative);
        }
    }
    const auto plan = plan_group_bundle(path->relative, json, already, candidates);
    if (!plan.valid || !plan.ready) return std::nullopt;
    std::vector<PairedGroupMember> members;
    const auto prefix = std::string("data/") + std::string(path->account) + "/";
    std::set<std::string> seen;
    const auto append = [&](const std::string& full, bool write) {
        if (!seen.insert(full).second) return false;
        const auto expected = selectedSource.find(full);
        const auto current = target.find(full);
        if (expected == selectedSource.end() || !expected->second.has_identity() ||
            (current != target.end() && !current->second.has_identity())) return false;
        if (write) {
            const auto fromStage = staged.find(full);
            if (fromStage == staged.end() || !fromStage->second.same_content(expected->second)) return false;
        } else if (current == target.end() || !current->second.same_content(expected->second)) return false;
        auto before = current == target.end() ? std::nullopt : std::optional{current->second};
        members.push_back({full, before, expected->second, write});
        return true;
    };
    for (const auto& rel_path : plan.already_present_paths)
        if (!append(prefix + rel_path, false)) return std::nullopt;
    for (const auto& rel_path : plan.staged_paths) {
        const auto full = prefix + rel_path;
        if (full != definition && !append(full, true)) return std::nullopt;
    }
    if (!append(std::string(definition), true)) return std::nullopt;
    return members;
}

}  // namespace stsync::material
