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

template<typename Contains>
std::string renamed_target(const std::string& path, const Contains& contains);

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
bool read_identity(const std::string& absolute, std::uint64_t* size_bytes, std::string* digest,
                   const ScanCancelFn& cancelled, const std::function<void()>& progress) {
    if (cancelled && cancelled()) return false;
    std::error_code code;
    const fs::path path = path_from_utf8(absolute);
    if (!fs::is_regular_file(fs::symlink_status(path, code)) || code) {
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
        if (cancelled && cancelled()) return false;
        if (progress) progress();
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
    for (const Manifest* side : {&local, &remote}) {
        for (const ManifestExclusion& exclusion : side->excluded) {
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

    // Manifest vectors may be unsorted and contain duplicate paths. Index each
    // immutable input for this build only, preserving find()'s first match.
    std::map<std::string, const ManifestEntry*> local_entries, remote_entries;
    for (const auto& entry : local.entries) local_entries.emplace(entry.path, &entry);
    for (const auto& entry : remote.entries) remote_entries.emplace(entry.path, &entry);
    const auto lookup = [](const auto& entries, const std::string& path) {
        const auto found = entries.find(path);
        return found == entries.end() ? nullptr : found->second;
    };
    session.items.reserve(paths.size());
    for (const std::string& path : paths) {
        SyncItem item;
        item.path = path;

        const ManifestEntry* local_entry = lookup(local_entries, path);
        const ManifestEntry* remote_entry = lookup(remote_entries, path);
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
    std::map<std::string, const core::PlanEntry*> planned_entries;
    for (const auto& entry : session.plan.entries) planned_entries.emplace(entry.path, &entry);
    for (SyncItem& item : session.items) {
        const auto found = planned_entries.find(item.path);
        if (found != planned_entries.end()) {
            item.entry = *found->second;
        }
        if (item.needs_target_name) {
            item.entry.peer_path = renamed_target(item.path, [&](const std::string& candidate) {
                return paths.contains(candidate);
            });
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
                         const std::string& target_root, std::string& detail,
                         const ScanCancelFn& cancelled, const std::function<void()>& progress) {
    // Bind the complete observation, including the destination. A push must not
    // overwrite content that appeared or changed after the user reviewed it.
    const auto check_snapshot = [&](const core::EntrySnapshot& snapshot,
                                    const std::string& root, const std::string& relative) {
        const auto path = resolve_item_path(root, relative);
        if (snapshot.is_present()) {
            std::uint64_t size = 0;
            std::string digest;
            return read_identity(path, &size, &digest, cancelled, progress) &&
                   content_matches(snapshot.content, size, digest);
        }
        std::error_code error;
        const auto status = fs::symlink_status(path_from_utf8(path), error);
        return (!error && !fs::exists(status)) || error == std::errc::no_such_file_or_directory;
    };
    if (!check_snapshot(item.states.local, source_root, item.path)) {
        detail = "预览后本端内容变化或无法核对: " + item.path;
        return false;
    }
    if (cancelled && cancelled()) return false;
    if (!check_snapshot(item.states.remote, target_root, item.path)) {
        detail = "预览后对端内容变化或无法核对: " + item.path;
        return false;
    }
    if (item.entry.decision == core::DecisionChoice::kKeepBothRenamed &&
        !item.entry.peer_path.empty()) {
        const auto& destination = core::effective_action(item.entry) == core::SyncAction::kCopyRemoteToLocal
                                      ? source_root : target_root;
        if (!check_snapshot(core::EntrySnapshot::absent(), destination, item.entry.peer_path)) {
            detail = "保留副本的目标名称已被占用: " + item.entry.peer_path;
            return false;
        }
    }
    return true;
}

std::size_t verify_preview(SyncSession& session, const std::string& source_root,
                           const std::string& target_root,
                           const VerifyPreviewProgressFn& progress, const ScanCancelFn& cancelled) {
    std::size_t changed = 0;
    std::size_t visited = 0;
    for (SyncItem& item : session.items) {
        if (cancelled && cancelled()) break;
        ++visited;
        if (item.managed_program) continue;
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
        const auto report = [&] { if (progress) progress(visited - 1, session.items.size(), item.path); };
        report();
        const bool unchanged = verify_preview_item(item, source_root, target_root, detail, cancelled, report);
        if (cancelled && cancelled()) break;
        if (!unchanged) {
            item.changed_since_preview = true;
            item.change_detail = detail;
            ++changed;
        }
    }
    if (progress) progress(visited, session.items.size(), {});
    return changed;
}

namespace {

// Build per-operation indexes because SyncSession's public vectors may be
// replaced or reordered by callers. No cached pointers outlive the operation.
struct DecisionIndex {
    std::map<std::string, SyncItem*> items;
    std::map<std::string, core::PlanEntry*> entries;
    bool unique{true};

    explicit DecisionIndex(SyncSession& session) {
        std::set<std::string> keys;
        for (SyncItem& item : session.items)
            unique = items.emplace(item.path, &item).second && unique;
        for (core::PlanEntry& entry : session.plan.entries) {
            unique = entries.emplace(entry.path, &entry).second && unique;
            unique = keys.insert(entry.decision_key).second && unique;
        }
        for (const auto& [path, item] : items) {
            const auto entry = entries.find(path);
            if (entry != entries.end() &&
                item->entry.judgement.action != entry->second->judgement.action) unique = false;
        }
    }

    void refresh(SyncSession& session) const {
        core::refresh_protection(session.plan);
        session.plan.summary = core::summarize(session.plan.entries);
        // First-path lookup matches the old nested loop even for duplicate paths.
        for (SyncItem& item : session.items) {
            const auto entry = entries.find(item.path);
            if (entry != entries.end()) item.entry = *entry->second;
        }
    }
};

// Preserve core's first-key and sequential failure behavior for ambiguous,
// hand-built sessions. The item/plan mirror is indexed even on this slow path.
bool decide_ambiguous(SyncSession& session, const DecisionIndex& index,
                      const SyncRenameDecision& request, core::DecisionChoice choice) {
    const auto item = index.items.find(request.path);
    if (item == index.items.end()) return false;
    bool applied = false;
    for (core::PlanEntry& entry : session.plan.entries) {
        if (entry.path != request.path) continue;
        const std::string peer_path = request.target_name.empty() ? entry.peer_path : request.target_name;
        if (!core::apply_decision(session.plan, entry.decision_key, choice, peer_path)) return false;
        applied = true;
        item->second->entry = entry;
    }
    if (applied) index.refresh(session);
    return applied;
}

std::size_t apply_decisions(SyncSession& session, const std::vector<SyncRenameDecision>& requests,
                            core::DecisionChoice choice, bool batch) {
    if (requests.empty()) return 0;
    DecisionIndex index(session);
    if (!index.unique) {
        std::size_t applied = 0;
        for (const auto& request : requests) {
            const auto item = index.items.find(request.path);
            if (batch && item != index.items.end() && !core::is_conflict(item->second->entry) &&
                choice != core::DecisionChoice::kSkip) continue;
            if (decide_ambiguous(session, index, request, choice)) ++applied;
        }
        return applied;
    }

    // Reuse the complete core single-entry policy without repeatedly refreshing
    // the full plan. This preserves applied_from and repeated-selection counts.
    core::SyncPlan working;
    working.mapping_id = session.plan.mapping_id;
    working.copy_protection = session.plan.copy_protection;
    working.entries.resize(1);
    std::size_t applied = 0;
    for (const auto& request : requests) {
        const auto item = index.items.find(request.path);
        const auto entry = index.entries.find(request.path);
        if (item == index.items.end() || entry == index.entries.end()) continue;
        if (batch && !core::is_conflict(item->second->entry) &&
            choice != core::DecisionChoice::kSkip) continue;
        working.entries.front() = *entry->second;
        const auto& peer_path = request.target_name.empty() ? entry->second->peer_path : request.target_name;
        if (!core::apply_decision(working, working.entries.front().decision_key, choice, peer_path)) continue;
        *entry->second = working.entries.front();
        ++applied;
    }
    if (applied != 0) index.refresh(session);
    return applied;
}

template<typename Contains>
std::string renamed_target(const std::string& path, const Contains& contains) {
    const std::size_t slash = path.find_last_of('/');
    const std::string directory = slash == std::string::npos ? std::string{} : path.substr(0, slash + 1);
    const std::string leaf = slash == std::string::npos ? path : path.substr(slash + 1);
    const std::size_t dot = leaf.find_last_of('.');
    const std::string stem = dot == std::string::npos ? leaf : leaf.substr(0, dot);
    const std::string extension = dot == std::string::npos ? std::string{} : leaf.substr(dot);
    for (int index = 2; index < 1000; ++index) {
        const std::string candidate = directory + stem + " (" + std::to_string(index) + ")" + extension;
        if (!contains(candidate)) return candidate;
    }
    return directory + stem + " (copy)" + extension;
}

}  // namespace

bool decide(SyncSession& session, const std::string& path, core::DecisionChoice choice,
            const std::string& target_name) {
    return apply_decisions(session, {{path, target_name}}, choice, false) != 0;
}

std::size_t decide_batch(SyncSession& session, const std::vector<std::string>& paths,
                         core::DecisionChoice choice) {
    // A keep-both batch must explicitly carry a separate name for each path.
    if (choice == core::DecisionChoice::kKeepBothRenamed) return 0;
    std::vector<SyncRenameDecision> requests;
    requests.reserve(paths.size());
    for (const auto& path : paths) requests.push_back({path, {}});
    return apply_decisions(session, requests, choice, true);
}

std::size_t decide_batch_renamed(SyncSession& session,
                                const std::vector<SyncRenameDecision>& requests) {
    // Missing names are failures, not permission to reuse a prior target. Other
    // valid items still apply, just like the previous per-row GUI loop.
    std::vector<SyncRenameDecision> named;
    named.reserve(requests.size());
    for (const auto& request : requests)
        if (!request.target_name.empty()) named.push_back(request);
    return apply_decisions(session, named, core::DecisionChoice::kKeepBothRenamed, true);
}

std::vector<SyncRenameDecision> suggest_renamed_targets(const SyncSession& session,
                                                      const std::vector<std::string>& paths) {
    std::set<std::string> occupied;
    for (const auto& item : session.items) occupied.insert(item.path);
    std::vector<SyncRenameDecision> requests;
    requests.reserve(paths.size());
    for (const auto& path : paths) {
        requests.push_back({path, renamed_target(path, [&](const std::string& candidate) {
            return occupied.contains(candidate);
        })});
    }
    return requests;
}

std::string suggest_renamed_target(const SyncSession& session, const std::string& path) {
    return renamed_target(path, [&](const std::string& candidate) {
        return session.find(candidate) != nullptr;
    });
}

}  // namespace stsync::desktop
