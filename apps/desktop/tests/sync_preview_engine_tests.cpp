#include "engine/sync_session.hpp"
#include "test_support.hpp"
#include "sync_preview_reference.hpp"
#include <iomanip>
#include <sstream>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <random>

namespace stsync::desktop {
namespace {
ManifestEntry entry(const std::string& path, char digest = 'a', bool managed = false) {
    return {path, 7, std::string(64, digest), 123, ManifestEntryKind::kFile, managed};
}

// Serialize every observation, judgement, plan, and diagnostic field affected
// by the builder. Quoting strings preserves boundaries for arbitrary paths.
std::string fingerprint(const SyncSession& session) {
    std::ostringstream out;
    const auto put = [&](const auto& value) {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_enum_v<T>) out << static_cast<int>(value);
        else if constexpr (std::is_same_v<T, std::string>) out << std::quoted(value);
        else out << value;
        out << ' ';
    };
    const auto state = [&](const core::EntrySnapshot& value) {
        put(value.state); put(value.content.size_bytes); put(value.content.digest.algorithm);
        put(value.content.digest.hex); put(value.content.mtime_ns);
    };
    const auto judgement = [&](const core::Judgement& value) {
        put(value.action); put(value.direction); put(value.local_change); put(value.remote_change);
        put(value.reason_code); put(value.requires_decision); put(value.merge_available);
        put(value.retains_both_copies);
    };
    const auto planEntry = [&](const core::PlanEntry& value) {
        put(value.path); judgement(value.judgement); put(value.decision); put(value.protection);
        put(value.decision_key); put(value.peer_path); put(value.applied_from);
    };
    put(session.mapping_id); put(session.device_pair); put(session.source_root);
    put(session.target_root); put(session.target_readable); put(session.plan.mapping_id);
    put(session.plan.copy_protection);
    const auto& summary = session.plan.summary;
    put(summary.total); put(summary.push); put(summary.pull); put(summary.deletes);
    put(summary.confirmations); put(summary.conflicts); put(summary.pending_decisions);
    put(summary.skipped); put(summary.executable);
    put(session.items.size());
    for (const auto& item : session.items) {
        put(item.path); put(item.states.path); state(item.states.baseline);
        state(item.states.local); state(item.states.remote); judgement(item.judgement);
        planEntry(item.entry); put(item.managed_program); put(item.needs_target_name);
        put(item.changed_since_preview); put(item.change_detail);
    }
    put(session.plan.entries.size());
    for (const auto& value : session.plan.entries) planEntry(value);
    put(session.problems.size());
    for (const auto& value : session.problems) { put(value.path); put(value.detail); }
    put(session.excluded.size());
    for (const auto& value : session.excluded) put(value);
    return out.str();
}

STSYNC_TEST(preview_build_matches_frozen_linear_reference) {
    std::mt19937 random(20261107);
    const std::vector<std::string> names = {"same.txt", "same (2).txt", "a.txt", "A.txt",
        "nested/file.txt", "omit/child.txt", ".git/config", "CON", "../invalid", "中文.txt"};
    for (int round = 0; round < 120; ++round) {
        Manifest local, remote;
        local.root = "local"; remote.root = "remote";
        core::Baseline baseline;
        for (const auto& name : names) {
            if (random() % 2) local.entries.push_back(entry(name, static_cast<char>('a' + random() % 6), random() % 2 != 0));
            if (random() % 2) remote.entries.push_back(entry(name, static_cast<char>('a' + random() % 6), random() % 2 != 0));
            if (random() % 2) baseline.entries[name] = {random() % 2 ? core::EntryState::kPresent : core::EntryState::kDeleted,
                {7, core::ContentDigest::from_hex(std::string(64, static_cast<char>('a' + random() % 6))), 456}, {}, 1};
        }
        // Ambiguous duplicate manifests must retain first-match behavior.
        local.entries.push_back(entry("same.txt", 'e', true));
        remote.entries.push_back(entry("same.txt", 'f'));
        std::shuffle(local.entries.begin(), local.entries.end(), random);
        std::shuffle(remote.entries.begin(), remote.entries.end(), random);
        if (round % 2) { local.errors = {"unreadable"}; remote.truncated = true; }
        if (round % 3) {
            local.excluded = {{"omit", ManifestExclusionReason::kMappingExclusion, ""}};
            remote.excluded = {{"omit", ManifestExclusionReason::kDefaultRule, "other"}};
        }
        SyncSessionOptions options;
        options.plan.include_deletes = round % 2 != 0;
        options.block_on_path_advisories = round % 3 != 0;
        options.judge.has_merge_capability = round % 2 != 0;
        options.judge.allow_same_name_keep_both = round % 3 != 0;
        if (round % 4 == 0) options.excluded_paths = {"nested"};
        if (round % 17 == 0) options.excluded_paths = {""};
        STSYNC_CHECK_EQ(fingerprint(build_sync_session("map", "pair", baseline, local, remote, "peer", options)),
            fingerprint(preview_reference::build_sync_session("map", "pair", baseline, local, remote, "peer", options)));
    }
}

STSYNC_TEST(preview_build_preserves_first_duplicate_unsorted_and_fresh_inputs) {
    Manifest local, remote;
    local.entries = {entry("z.txt"), entry("a.txt", 'b', true), entry("a.txt", 'c')};
    remote.entries = {entry("a.txt", 'b'), entry("a.txt", 'd', true)};
    auto session = build_sync_session("map", "pair", {}, local, remote, "peer");
    STSYNC_CHECK_EQ(session.items.size(), 2u);
    const auto& first = session.items.front();
    STSYNC_CHECK_EQ(first.path, std::string("a.txt"));
    STSYNC_CHECK_EQ(first.states.local.content.digest.hex, std::string(64, 'b'));
    STSYNC_CHECK_EQ(first.states.remote.content.digest.hex, std::string(64, 'b'));
    STSYNC_CHECK_EQ(first.states.local.content.mtime_ns, 123u);
    STSYNC_CHECK(first.managed_program);
    STSYNC_CHECK(first.judgement.action == core::SyncAction::kConfirmIdentical);
    // No cached pointer may survive a build or vector replacement.
    local.entries = {entry("fresh.txt", 'f')};
    remote.entries.clear();
    session = build_sync_session("map", "pair", {}, local, remote, "peer");
    STSYNC_CHECK_EQ(session.items.size(), 1u);
    STSYNC_CHECK_EQ(session.items.front().path, std::string("fresh.txt"));
}

STSYNC_TEST(preview_build_preserves_errors_exclusions_deletes_and_rename_occupancy) {
    Manifest local, remote;
    local.root = "local"; remote.root = "remote";
    local.errors = {"local-error"}; remote.errors = {"remote-error"};
    local.truncated = remote.truncated = true;
    local.entries = {entry("same.txt"), entry("same (2).txt"), entry("omit/child.txt"), entry(".git/config")};
    remote.entries = {entry("same.txt", 'b'), entry("gone.txt")};
    local.excluded = {{"omit", ManifestExclusionReason::kMappingExclusion, ""}};
    remote.excluded = {{"omit", ManifestExclusionReason::kDefaultRule, "other"}};
    core::Baseline baseline;
    baseline.entries["gone.txt"] = {core::EntryState::kPresent, {7, core::ContentDigest::from_hex(std::string(64, 'a')), 123}, {}, 1};
    const auto session = build_sync_session("map", "pair", baseline, local, remote, "peer");
    STSYNC_CHECK_EQ(session.problems.size(), 4u);
    STSYNC_CHECK_EQ(session.problems[0].detail, std::string("local-error"));
    STSYNC_CHECK_EQ(session.problems[2].detail, std::string("remote-error"));
    STSYNC_CHECK_EQ(session.excluded.size(), 1u);
    STSYNC_CHECK_EQ(session.excluded.front(), std::string("omit（映射排除项）"));
    STSYNC_CHECK_EQ(session.items.size(), 3u);
    const auto* conflict = session.find("same.txt");
    STSYNC_CHECK(conflict != nullptr);
    if (conflict) {
        STSYNC_CHECK(conflict->needs_target_name);
        STSYNC_CHECK_EQ(conflict->entry.peer_path, std::string("same (3).txt"));
        STSYNC_CHECK_EQ(conflict->entry.peer_path, suggest_renamed_target(session, conflict->path));
    }
    const auto* deleted = session.find("gone.txt");
    STSYNC_CHECK(deleted != nullptr);
    if (deleted) {
        STSYNC_CHECK(deleted->entry.decision == core::DecisionChoice::kSkip);
        STSYNC_CHECK(deleted->entry.protection == core::ProtectionFlag::kNone);
    }
}

STSYNC_TEST(preview_build_20k_paths_preserves_plan_and_reports_build_cost) {
    Manifest local, remote;
    for (int i = 0; i < 10000; ++i) {
        local.entries.push_back(entry("local-" + std::to_string(i) + ".txt"));
        remote.entries.push_back(entry("peer-" + std::to_string(i) + ".txt"));
    }
    std::mt19937 random(42);
    std::shuffle(local.entries.begin(), local.entries.end(), random);
    std::shuffle(remote.entries.begin(), remote.entries.end(), random);
    const auto started = std::chrono::steady_clock::now();
    const auto session = build_sync_session("map", "pair", {}, local, remote, "peer");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    STSYNC_CHECK_EQ(session.items.size(), 20000u);
    STSYNC_CHECK_EQ(session.plan.entries.size(), 20000u);
    STSYNC_CHECK_EQ(session.plan.summary.executable, 20000u);
    STSYNC_CHECK_EQ(session.plan.summary.push, 10000u);
    STSYNC_CHECK_EQ(session.plan.summary.pull, 10000u);
    for (std::size_t i = 0; i < session.items.size(); ++i) {
        const auto& item = session.items[i];
        const auto& plan = session.plan.entries[i];
        STSYNC_CHECK_EQ(item.path, plan.path);
        STSYNC_CHECK_EQ(item.entry.decision_key, plan.decision_key);
        STSYNC_CHECK(item.entry.protection == plan.protection);
        STSYNC_CHECK(item.entry.judgement.action == plan.judgement.action);
        const bool isLocal = item.path.starts_with("local-");
        STSYNC_CHECK(item.states.local.is_present() == isLocal);
        STSYNC_CHECK(item.states.remote.is_present() != isLocal);
        STSYNC_CHECK(item.entry.judgement.action == (isLocal ? core::SyncAction::kCopyLocalToRemote : core::SyncAction::kCopyRemoteToLocal));
    }
    // Report performance independently from functional assertions; no host-speed
    // dependent threshold substitutes for the Qt event-loop regression tests.
    std::cout << "[metric] preview_build_paths=20000 build_ms=" << elapsed << '\n';
}
}  // namespace
}  // namespace stsync::desktop
