#include "engine/sync_session.hpp"

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <system_error>
#include <vector>

#include "engine/toolchain.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

std::string join_absolute(const std::string& root, const std::string& relative) {
    if (relative.empty()) {
        return root;
    }
    if (root.empty()) {
        return relative;
    }
    const char last = root.back();
    if (last == '/' || last == '\\') {
        return root + relative;
    }
#if defined(_WIN32)
    return root + "\\" + relative;
#else
    return root + "/" + relative;
#endif
}

// Reads one file and returns its content identity. Used for the preview
// re-check, which must compare bytes and not only metadata.
bool read_identity(const std::string& absolute, std::uint64_t* size_bytes, std::string* digest) {
    std::error_code code;
    const fs::path path = path_from_utf8(absolute);
    if (!fs::is_regular_file(path, code)) {
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    core::Sha256 hasher;
    std::vector<char> buffer(1u << 20);
    std::uint64_t total = 0;
    while (stream) {
        stream.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = stream.gcount();
        if (got <= 0) {
            break;
        }
        hasher.update(buffer.data(), static_cast<std::size_t>(got));
        total += static_cast<std::uint64_t>(got);
    }
    if (stream.bad()) {
        return false;
    }
    *size_bytes = total;
    *digest = core::to_lower_hex(hasher.finish());
    return true;
}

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

bool content_matches(const core::ContentId& expected, std::uint64_t size_bytes,
                     const std::string& digest) {
    if (!expected.digest.valid()) {
        return false;
    }
    return expected.size_bytes == size_bytes && expected.digest.hex == digest;
}

// The absolute path a relative name resolves to inside one mapping root. Relative
// names always use '/' so a stored path keeps its meaning on the other platform.
std::string resolve_item_path(const std::string& root, const std::string& relative) {
    return join_absolute(root, relative);
}

}  // namespace

const SyncItem* SyncSession::find(const std::string& path) const {
    for (const SyncItem& item : items) {
        if (item.path == path) {
            return &item;
        }
    }
    return nullptr;
}

SyncItem* SyncSession::find(const std::string& path) {
    for (SyncItem& item : items) {
        if (item.path == path) {
            return &item;
        }
    }
    return nullptr;
}

std::size_t SyncSession::executable_count() const {
    return plan.summary.executable;
}

std::size_t SyncSession::pending_count() const {
    return plan.summary.pending_decisions;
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

SyncSession build_sync_session_from_scan(const core::MappingRange& mapping,
                                         const std::string& data_space_root,
                                         const core::Baseline& baseline, const Manifest& remote,
                                         const std::string& target_root,
                                         const SyncSessionOptions& options,
                                         const ManifestProgressFn& progress,
                                         const ScanCancelFn& cancelled,
                                         const std::string& device_pair) {
    const std::string local_root =
        mapping_absolute_root(data_space_root, mapping.source_relative);
    Manifest local = collect_mapping_manifest(mapping, local_root, {}, options.target_rules, {},
                                              progress, cancelled);
    return build_sync_session(mapping.mapping_id, device_pair, baseline, local, remote,
                              target_root, options);
}

bool verify_preview_item(const SyncItem& item, const std::string& source_root,
                         const std::string& target_root, std::string& detail) {
    // A confirmation is only valid while both ends still hold the content the
    // preview compared, so it is checked like an executable entry.
    const core::SyncAction action = item.entry.judgement.action;

    switch (action) {
        case core::SyncAction::kCopyLocalToRemote:
        case core::SyncAction::kConfirmIdentical:
        case core::SyncAction::kConflictContent:
        case core::SyncAction::kConflictSameName:
        case core::SyncAction::kConflictDeleteModify:
        case core::SyncAction::kNone: {
            // The source of a push is this end; a confirmation compares both.
            const core::ContentId& expected = item.states.local.content;
            if (!expected.has_identity()) {
                return true;  // nothing to read: no file can have changed
            }
            std::uint64_t size = 0;
            std::string digest;
            if (!read_identity(resolve_item_path(source_root, item.path), &size, &digest)) {
                detail = "预览后源文件消失: " + item.path;
                return false;
            }
            if (!content_matches(expected, size, digest)) {
                detail = "预览后源文件内容变化: " + item.path;
                return false;
            }
            if (action == core::SyncAction::kConfirmIdentical) {
                // The confirmation also has to hold on the peer side.
                if (item.states.remote.is_present()) {
                    std::uint64_t remote_size = 0;
                    std::string remote_digest;
                    if (!read_identity(resolve_item_path(target_root, item.path), &remote_size,
                                       &remote_digest) ||
                        !content_matches(item.states.remote.content, remote_size, remote_digest)) {
                        detail = "预览后对端内容变化: " + item.path;
                        return false;
                    }
                }
            }
            return true;
        }
        case core::SyncAction::kPropagateDeleteToRemote: {
            // The local end deleted the file. Its state is what will be applied,
            // so a new local file changes the plan.
            if (item.states.local.is_present()) {
                detail = "预览后源端重新出现内容: " + item.path;
                return false;
            }
            return true;
        }
        case core::SyncAction::kCopyRemoteToLocal: {
            const core::ContentId& expected = item.states.remote.content;
            if (!expected.has_identity()) {
                return true;
            }
            std::uint64_t size = 0;
            std::string digest;
            if (!read_identity(resolve_item_path(target_root, item.path), &size, &digest)) {
                detail = "预览后对端内容消失: " + item.path;
                return false;
            }
            if (!content_matches(expected, size, digest)) {
                detail = "预览后对端内容变化: " + item.path;
                return false;
            }
            return true;
        }
        case core::SyncAction::kPropagateDeleteToLocal: {
            // The target is deleted by this action, and the record says the peer
            // still had content at preview time. A change there means the plan is
            // no longer about the same situation.
            const core::ContentId& expected = item.states.remote.content;
            if (!expected.has_identity()) {
                return true;
            }
            std::uint64_t size = 0;
            std::string digest;
            if (!read_identity(resolve_item_path(target_root, item.path), &size, &digest)) {
                detail = "预览后对端内容消失: " + item.path;
                return false;
            }
            if (!content_matches(expected, size, digest)) {
                detail = "预览后对端内容变化: " + item.path;
                return false;
            }
            return true;
        }
    }
    return true;
}

std::size_t verify_preview(SyncSession& session, const std::string& source_root,
                           const std::string& target_root) {
    std::size_t changed = 0;
    for (SyncItem& item : session.items) {
        // An unresolved conflict has no plan yet, so there is nothing whose
        // source could be re-checked; it is re-checked once it is resolved.
        const core::SyncAction judgement_action = item.entry.judgement.action;
        const bool is_conflict_entry = core::is_conflict(item.entry);
        if (is_conflict_entry && item.entry.decision == core::DecisionChoice::kUnresolved) {
            continue;
        }
        if (item.entry.decision == core::DecisionChoice::kSkip) {
            continue;
        }
        if (judgement_action == core::SyncAction::kNone) {
            continue;
        }
        std::string detail;
        if (!verify_preview_item(item, source_root, target_root, detail)) {
            item.changed_since_preview = true;
            item.change_detail = detail;
            ++changed;
        }
    }
    return changed;
}

bool decide(SyncSession& session, const std::string& path, core::DecisionChoice choice,
            const std::string& target_name) {
    SyncItem* item = session.find(path);
    if (item == nullptr) {
        return false;
    }
    bool applied = false;
    for (core::PlanEntry& entry : session.plan.entries) {
        if (entry.path != path) {
            continue;
        }
        // decide() only accepts conflicts, which is exactly the rule that keeps a
        // batch from changing an independent addition.
        if (!core::is_conflict(entry)) {
            return false;
        }
        if (choice == core::DecisionChoice::kKeepBothRenamed && target_name.empty()) {
            if (entry.peer_path.empty()) {
                return false;
            }
        }
        if (applied) {
            continue;
        }
        entry.decision = choice;
        if (!target_name.empty()) {
            entry.peer_path = target_name;
        }
        applied = true;
        item->entry = entry;
    }
    if (applied) {
        core::refresh_protection(session.plan);
        session.plan.summary = core::summarize(session.plan.entries);
        // The protection of every item follows the plan, so the items stay a
        // faithful copy of what will run.
        for (SyncItem& candidate : session.items) {
            for (const core::PlanEntry& entry : session.plan.entries) {
                if (entry.path == candidate.path) {
                    candidate.entry = entry;
                    break;
                }
            }
        }
    }
    return applied;
}

std::size_t decide_batch(SyncSession& session, const std::vector<std::string>& paths,
                         core::DecisionChoice choice) {
    if (choice == core::DecisionChoice::kKeepBothRenamed) {
        // A duplicate name must be named per item, so a batch may not fill it in.
        return 0;
    }
    std::size_t applied = 0;
    for (const std::string& path : paths) {
        if (decide(session, path, choice, {})) {
            ++applied;
        }
    }
    return applied;
}

std::string suggest_renamed_target(const SyncSession& session, const std::string& path) {
    const std::size_t slash = path.find_last_of('/');
    const std::string directory = slash == std::string::npos ? std::string{} : path.substr(0, slash + 1);
    const std::string leaf = slash == std::string::npos ? path : path.substr(slash + 1);

    const std::size_t dot = leaf.find_last_of('.');
    const std::string stem = dot == std::string::npos ? leaf : leaf.substr(0, dot);
    const std::string extension = dot == std::string::npos ? std::string{} : leaf.substr(dot);

    for (int index = 2; index < 1000; ++index) {
        const std::string candidate =
            directory + stem + " (" + std::to_string(index) + ")" + extension;
        if (session.find(candidate) == nullptr) {
            return candidate;
        }
    }
    return directory + stem + " (copy)" + extension;
}

}  // namespace stsync::desktop
