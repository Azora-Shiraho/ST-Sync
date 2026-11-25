#include "engine/paired_sync_plan.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <utility>

#include "stsync/core/judgement.hpp"
#include "stsync/core/relative_path.hpp"

namespace stsync::desktop {
namespace {

using Entries = std::map<std::string, core::EntrySnapshot, std::less<>>;
using Paths = std::set<std::string, std::less<>>;

PairedSyncPlan fail(std::string error, std::string path = {}) {
    return {{}, std::move(error), std::move(path)};
}

const core::PathRules& windowsRules() {
    static const auto rules = core::PathRules::windows();
    return rules;
}

bool validPath(const std::string& path) {
    if (path.size() > protocol::kMaxPathBytes) return false;
    const auto result = core::normalize_relative_path(path, windowsRules());
    return result.ok() && result.path.value == path;
}

bool addExclusions(const std::vector<std::string>& paths, Paths& result) {
    for (const auto& path : paths) {
        if (!validPath(path) || !result.insert(path).second) return false;
    }
    return true;
}

bool excluded(std::string_view path, const Paths& exclusions) {
    const auto folded = core::fold_for_comparison(path, windowsRules());
    const std::string_view key(folded);
    std::size_t offset = 0;
    do {
        offset = key.find('/', offset);
        if (exclusions.contains(key.substr(0, offset))) return true;
        if (offset != key.npos) ++offset;
    } while (offset != key.npos);
    return false;
}

// Treat each component prefix, not just whole paths, as a target name.
// Conservatively reject ASCII case collisions across the pair; real target
// path-equivalence (incl. Unicode) must also be checked at apply time.
class PortableNames {
public:
    bool add(std::string_view path) {
        std::size_t parent = 0;
        std::size_t offset = 0;
        for (;;) {
            const auto slash = path.find('/', offset);
            const bool directory = slash != path.npos;
            const auto component = path.substr(offset, directory ? slash - offset : path.npos);
            auto folded = core::fold_for_comparison(component, windowsRules());
            const auto [it, fresh] = names.try_emplace({parent, std::move(folded)},
                                                      Node{std::string(component), names.size() + 1,
                                                           directory});
            if (!fresh && (it->second.spelling != component || it->second.directory != directory))
                return false;
            if (!directory) return true;
            parent = it->second.id;
            offset = slash + 1;
        }
    }
private:
    struct Node {
        std::string spelling;
        std::size_t id;
        bool directory;
    };
    std::map<std::pair<std::size_t, std::string>, Node> names;
};

PairedSyncPlan collect(const PairedManifest& manifest, const PairedPlanLimits& limits,
                       const Paths& exclusions, Entries& entries, PortableNames& names) {
    std::uint64_t total = 0;
    for (const auto& entry : manifest.entries) {
        if (!validPath(entry.path)) return fail("invalid_manifest_path");
        if (excluded(entry.path, exclusions)) return fail("excluded_manifest_entry", entry.path);
        if (entry.size_bytes > limits.maxFileBytes || entry.size_bytes > limits.maxTotalBytes - total)
            return fail("manifest_size_limit", entry.path);
        total += entry.size_bytes;
        if (!entry.present || !entry.digest.starts_with("sha256:"))
            return fail("missing_content_identity", entry.path);
        auto digest = core::ContentDigest::from_hex(entry.digest.substr(7));
        if (!digest.valid()) return fail("missing_content_identity", entry.path);
        auto snapshot = core::EntrySnapshot::present(
            {entry.size_bytes, std::move(digest), entry.mtime_ns});
        if (!entries.try_emplace(entry.path, std::move(snapshot)).second)
            return fail("duplicate_manifest_entry", entry.path);
        if (!names.add(entry.path)) return fail("target_name_collision", entry.path);
    }
    return {};
}

core::EntrySnapshot observed(const Entries& entries, const std::string& path) {
    const auto found = entries.find(path);
    return found == entries.end() ? core::EntrySnapshot::absent() : found->second;
}

PairedPlanAction actionFor(const core::ItemStates& states) {
    using Action = core::SyncAction;
    using Plan = PairedPlanAction;
    switch (core::judge_item(states, {.allow_same_name_keep_both = false}).action) {
    case Action::kNone:
    case Action::kConfirmDeletion:
    case Action::kConfirmIdentical: return Plan::kUnchanged;
    case Action::kCopyRemoteToLocal: return Plan::kToPc;
    case Action::kCopyLocalToRemote: return Plan::kToPhone;
    case Action::kConflictContent:
    case Action::kConflictSameName: return Plan::kConflict;
    case Action::kPropagateDeleteToLocal:
    case Action::kPropagateDeleteToRemote:
    case Action::kConflictDeleteModify: return Plan::kHeldDeletion;
    }
    return Plan::kHeldDeletion;
}

}  // namespace

PairedManifest pairedManifestFromInventory(std::string rootId, std::string scopeId,
                                            const material::PairedInventoryResult& input) {
    PairedManifest result;
    result.rootId = std::move(rootId);
    result.scopeId = std::move(scopeId);
    if (!input.inventory || input.error != material::PairedInventoryError::kNone) return result;
    for (const auto& item : input.inventory->entries) {
        result.entries.push_back({item.path, true, item.portableIdentity.size_bytes,
            item.portableIdentity.digest.qualified(), item.portableIdentity.mtime_ns});
    }
    result.heldItems = input.inventory->held;
    result.portablePolicy = kPairedPortablePolicy;
    result.complete = true;
    return result;
}

PairedSyncPlan planPairedSync(const PairedPlanBinding& binding, const PairedManifest& local,
                              const PairedManifest& remote, const core::Baseline& baseline,
                              const PairedPlanLimits& limits) {
    if (binding.mappingId.empty() || binding.devicePair.empty() || binding.scopeId.empty() ||
        binding.localRootId.empty() || binding.remoteRootId.empty() ||
        local.rootId != binding.localRootId || remote.rootId != binding.remoteRootId ||
        local.scopeId != binding.scopeId || remote.scopeId != binding.scopeId)
        return fail("paired_binding_mismatch");
    if (!local.complete || !remote.complete) return fail("manifest_incomplete");
    if (baseline.mapping_id != binding.mappingId || baseline.device_pair != binding.devicePair ||
        baseline.scope_id != binding.scopeId)
        return fail("baseline_binding_mismatch");
    if (local.entries.size() > limits.maxEntries || remote.entries.size() > limits.maxEntries ||
        baseline.size() > limits.maxEntries || local.excludedPrefixes.size() > limits.maxEntries ||
        remote.excludedPrefixes.size() > limits.maxEntries)
        return fail("manifest_entry_limit");

    Paths exclusions, remoteExclusions, paths;
    if (!addExclusions(local.excludedPrefixes, exclusions) ||
        !addExclusions(remote.excludedPrefixes, remoteExclusions) ||
        exclusions != remoteExclusions)
        return fail("exclusion_scope_mismatch");

    Paths foldedExclusions;
    for (const auto& excludedPath : exclusions) {
        if (!foldedExclusions.insert(core::fold_for_comparison(excludedPath, windowsRules())).second)
            return fail("exclusion_scope_mismatch");
    }
    Entries localEntries, remoteEntries;
    PortableNames liveNames;
    auto localResult = collect(local, limits, foldedExclusions, localEntries, liveNames);
    if (!localResult.ok()) return localResult;
    auto remoteResult = collect(remote, limits, foldedExclusions, remoteEntries, liveNames);
    if (!remoteResult.ok()) return remoteResult;

    for (const auto& [path, _] : localEntries) paths.insert(path);
    for (const auto& [path, _] : remoteEntries) paths.insert(path);
    for (const auto& [path, item] : baseline.entries) {
        if (!validPath(path)) return fail("invalid_baseline_path");
        if (excluded(path, foldedExclusions)) return fail("excluded_baseline_entry", path);
        if (item.state != core::EntryState::kPresent && item.state != core::EntryState::kDeleted)
            return fail("missing_baseline_identity", path);
        if (item.state == core::EntryState::kPresent && !item.content.has_identity())
            return fail("missing_baseline_identity", path);
        if (item.revision > baseline.revision) return fail("invalid_baseline_revision", path);
        // Historical tombstones can coexist with newer directory structures.
        // Check target aliases on the live inventories, not historical names.
        if (item.state == core::EntryState::kPresent) paths.insert(path);
    }

    PairedSyncPlan result;
    result.items.reserve(paths.size());
    for (const auto& path : paths) {
        const core::ItemStates state{path, core::snapshot_from_baseline(baseline, path),
                                      observed(localEntries, path), observed(remoteEntries, path)};
        result.items.push_back({path, state.local, state.remote, actionFor(state)});
    }
    return result;
}

bool pairedProjectionFits(const PairedSyncPlan& plan, const core::Baseline& baseline,
    const std::function<bool(std::string_view)>& applies, const PairedPlanLimits& limits) {
    if (!plan.ok() || !applies || baseline.size() > limits.maxEntries) return false;
    struct Budget {
        std::size_t files = 0;
        std::uint64_t bytes = 0;
    } pc, phone;
    auto historyCount = baseline.size();
    const auto charge = [&limits](Budget& budget, const core::EntrySnapshot& snapshot) {
        if (!snapshot.has_identity()) return snapshot.state == core::EntryState::kDeleted;
        const auto size = snapshot.content.size_bytes;
        if (budget.files >= limits.maxEntries || size > limits.maxFileBytes ||
            size > limits.maxTotalBytes - budget.bytes) return false;
        ++budget.files;
        budget.bytes += size;
        return true;
    };
    for (const auto& item : plan.items) {
        const auto* local = &item.local;
        const auto* remote = &item.remote;
        if (applies(item.path)) {
            if (item.action == PairedPlanAction::kConflict) return false;
            if (item.action == PairedPlanAction::kToPc) local = remote;
            if (item.action == PairedPlanAction::kToPhone) remote = local;
        }
        if (!charge(pc, *local) || !charge(phone, *remote)) return false;
        if (core::same_observed_content(*local, *remote) && !baseline.find(item.path)) {
            if (historyCount >= limits.maxEntries) return false;
            ++historyCount;
        }
    }
    return true;
}

bool resolvePairedConflict(PairedSyncPlan& plan, std::string_view path, bool keepComputer) {
    if (!plan.ok()) return false;
    auto item = std::lower_bound(plan.items.begin(), plan.items.end(), path,
                                 [](const PairedPlannedItem& row, std::string_view key) {
                                     return row.path < key;
                                 });
    if (item == plan.items.end() || item->path != path || item->action != PairedPlanAction::kConflict ||
        !item->local.has_identity() || !item->remote.has_identity()) return false;
    item->action = keepComputer ? PairedPlanAction::kToPhone : PairedPlanAction::kToPc;
    return true;
}

}  // namespace stsync::desktop
