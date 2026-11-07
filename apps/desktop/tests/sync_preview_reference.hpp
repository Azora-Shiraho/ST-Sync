#pragma once
// Frozen pre-index preview builder (4f2f01e), used only for differential tests.
#include "engine/sync_session.hpp"
#include "stsync/core/tavern_layout.hpp"
#include <algorithm>
#include <set>

namespace stsync::desktop::preview_reference {
core::EntrySnapshot snapshot_from_manifest(const Manifest& manifest, const ManifestEntry* entry) {
    (void)manifest;
    if (entry == nullptr) {
        return core::EntrySnapshot::absent();
    }
    core::ContentId content;
    content.size_bytes = entry->size_bytes;
    content.digest = core::ContentDigest::from_hex(entry->digest);
    content.mtime_ns = entry->mtime_ns;
    return core::EntrySnapshot::present(content);
}

core::EntrySnapshot snapshot_from_baseline(const core::Baseline& baseline, const std::string& path) {
    const core::BaselineEntry* entry = baseline.find(path);
    if (entry == nullptr) {
        return core::EntrySnapshot::unknown();
    }
    if (entry->state == core::EntryState::kDeleted) {
        return core::EntrySnapshot::absent();
    }
    return core::EntrySnapshot::present(entry->content);
}

SyncSession build_sync_session(const std::string& mapping_id, const std::string& device_pair,
                               const core::Baseline& baseline, const Manifest& local,
                               const Manifest& remote, const std::string& target_root,
                               const SyncSessionOptions& options) {
    SyncSession session;
    session.mapping_id = mapping_id;
    session.device_pair = device_pair;
    session.source_root = local.root;
    session.target_root = target_root;
    for (const Manifest* side : {&local, &remote}) {
        for (const auto& error : side->errors) session.problems.push_back({side->root, error});
        if (side->truncated) session.problems.push_back({side->root, "清单未完整读取"});
    }

    // Exclusions are reported as facts so the interface can explain why content
    // that exists on disk is not part of the preview. The local side carries the
    // rule names; the peer side is reported with the same shape.
    std::set<std::string> seen_exclusions;
    for (const Manifest& side : {local, remote}) {
        for (const ManifestExclusion& exclusion : side.excluded) {
            if (!seen_exclusions.insert(exclusion.path).second) {
                continue;
            }
            std::string line = exclusion.path;
            if (!exclusion.rule.empty()) {
                line += "（规则：" + exclusion.rule + "）";
            } else if (exclusion.reason == ManifestExclusionReason::kMappingExclusion) {
                line += "（映射排除项）";
            }
            session.excluded.push_back(std::move(line));
        }
    }

    std::set<std::string> paths;
    for (const ManifestEntry& entry : local.entries) {
        paths.insert(entry.path);
    }
    for (const ManifestEntry& entry : remote.entries) {
        paths.insert(entry.path);
    }
    for (const auto& [path, entry] : baseline.entries) {
        (void)entry;
        paths.insert(path);
    }
    std::vector<std::string> exclusions = options.excluded_paths;
    for (const Manifest* side : {&local, &remote}) {
        for (const auto& exclusion : side->excluded) exclusions.push_back(exclusion.path);
    }
    for (auto iterator = paths.begin(); iterator != paths.end();) {
        const bool excluded = core::is_excluded(*iterator, core::default_exclusion_rules()) ||
            std::any_of(exclusions.begin(), exclusions.end(), [&](const std::string& prefix) {
                return prefix.empty() || *iterator == prefix ||
                    iterator->rfind(prefix + "/", 0) == 0;
            });
        if (excluded) iterator = paths.erase(iterator);
        else ++iterator;
    }
    const std::vector<std::string> path_list(paths.begin(), paths.end());
    for (const auto& collision : core::detect_case_collisions(path_list, options.target_rules)) {
        session.problems.push_back({collision.first, "目标路径碰撞: " + collision.second});
    }
    for (const auto& path : paths) {
        const auto checked = core::normalize_relative_path(path, options.target_rules);
        for (const auto& issue : checked.blocking) session.problems.push_back({path, issue.detail});
    }

    std::vector<core::PlanEntry> plan_entries;
    plan_entries.reserve(paths.size());

    for (const std::string& path : paths) {
        SyncItem item;
        item.path = path;

        const ManifestEntry* local_entry = local.find(path);
        const ManifestEntry* remote_entry = remote.find(path);
        const bool managed = (local_entry != nullptr && local_entry->managed_program) ||
                             (remote_entry != nullptr && remote_entry->managed_program);
        item.managed_program = managed;

        item.states.path = path;
        item.states.baseline = snapshot_from_baseline(baseline, path);
        item.states.local = snapshot_from_manifest(local, local_entry);
        item.states.remote = snapshot_from_manifest(remote, remote_entry);
        item.judgement = core::judge_item(item.states, options.judge);

        core::PlanEntry entry;
        entry.path = path;
        entry.judgement = item.judgement;
        entry.decision_key = "path:" + path;
        item.entry = entry;

        if (item.judgement.action == core::SyncAction::kConflictSameName) {
            // Deriving a name needs the whole path set, so it happens after the
            // union is known.
            item.needs_target_name = true;
        }

        session.items.push_back(std::move(item));
    }

    std::sort(session.items.begin(), session.items.end(),
              [](const SyncItem& left, const SyncItem& right) { return left.path < right.path; });

    for (SyncItem& item : session.items) {
        plan_entries.push_back(item.entry);
    }

    session.plan = core::build_plan(mapping_id, std::move(plan_entries), options.plan);

    // Keep the plan entries and the items in step: the session reads the plan for
    // its summary, and the interface reads the items for their observations.
    for (SyncItem& item : session.items) {
        const core::PlanEntry* entry = nullptr;
        for (const core::PlanEntry& candidate : session.plan.entries) {
            if (candidate.path == item.path) {
                entry = &candidate;
                break;
            }
        }
        if (entry != nullptr) {
            item.entry = *entry;
        }
        if (item.needs_target_name) {
            item.entry.peer_path = suggest_renamed_target(session, item.path);
        }
    }

    if (options.block_on_path_advisories) {
        for (const SyncItem& item : session.items) {
            const core::PathValidation validation =
                core::normalize_relative_path(item.path, options.target_rules);
            for (const core::PathIssueRecord& advisory : validation.advisories) {
                SyncPreviewProblem problem;
                problem.path = item.path;
                problem.detail = "目标兼容提示: " + advisory.detail;
                session.problems.push_back(std::move(problem));
            }
        }
    }

    return session;
}

}  // namespace stsync::desktop::preview_reference
