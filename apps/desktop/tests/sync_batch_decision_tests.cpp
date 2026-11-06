#include "engine/sync_session.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <chrono>
#include <iomanip>
#include <random>
#include <sstream>

namespace stsync::desktop {
namespace {
using core::DecisionChoice;
using core::SyncAction;

// Frozen pre-optimization desktop implementation, not the new batch function.
bool reference_decide(SyncSession& session, const std::string& path, DecisionChoice choice,
                      const std::string& target_name = {}) {
    SyncItem* item = session.find(path);
    if (!item) return false;
    bool applied = false;
    for (auto& entry : session.plan.entries) {
        if (entry.path != path) continue;
        const std::string peer_path = target_name.empty() ? entry.peer_path : target_name;
        if (!core::apply_decision(session.plan, entry.decision_key, choice, peer_path)) return false;
        applied = true;
        item->entry = entry;
    }
    if (applied) {
        core::refresh_protection(session.plan);
        session.plan.summary = core::summarize(session.plan.entries);
        for (auto& candidate : session.items) {
            for (const auto& entry : session.plan.entries) {
                if (entry.path == candidate.path) { candidate.entry = entry; break; }
            }
        }
    }
    return applied;
}

std::size_t reference_batch(SyncSession& session, const std::vector<std::string>& paths,
                            DecisionChoice choice) {
    if (choice == DecisionChoice::kKeepBothRenamed) return 0;
    std::size_t applied = 0;
    for (const auto& path : paths) {
        const auto* item = session.find(path);
        if (item && !core::is_conflict(item->entry) && choice != DecisionChoice::kSkip) continue;
        if (reference_decide(session, path, choice)) ++applied;
    }
    return applied;
}

void put(std::ostream& stream, const core::Judgement& value) {
    stream << int(value.action) << ',' << int(value.direction) << ',' << int(value.local_change)
           << ',' << int(value.remote_change) << ',' << std::quoted(value.reason_code)
           << ',' << value.requires_decision << ',' << value.merge_available
           << ',' << value.retains_both_copies << ';';
}
void put(std::ostream& stream, const core::EntrySnapshot& value) {
    stream << int(value.state) << ',' << value.content.size_bytes << ',' << value.content.mtime_ns
           << ',' << int(value.content.digest.algorithm) << ',' << std::quoted(value.content.digest.hex) << ';';
}
void put(std::ostream& stream, const core::PlanEntry& value) {
    stream << std::quoted(value.path); put(stream, value.judgement);
    stream << int(value.decision) << ',' << int(value.protection) << ','
           << std::quoted(value.decision_key) << ',' << std::quoted(value.peer_path) << ','
           << std::quoted(value.applied_from) << ';';
}
std::string fingerprint(const SyncSession& session) {
    std::ostringstream out;
    out << std::quoted(session.mapping_id) << std::quoted(session.device_pair)
        << std::quoted(session.source_root) << std::quoted(session.target_root)
        << session.target_readable << std::quoted(session.plan.mapping_id)
        << int(session.plan.copy_protection);
    const auto& s = session.plan.summary;
    out << s.total << ',' << s.push << ',' << s.pull << ',' << s.deletes << ',' << s.confirmations
        << ',' << s.conflicts << ',' << s.pending_decisions << ',' << s.skipped << ',' << s.executable;
    for (const auto& entry : session.plan.entries) put(out, entry);
    for (const auto& item : session.items) {
        out << std::quoted(item.path) << std::quoted(item.states.path);
        put(out, item.states.baseline); put(out, item.states.local); put(out, item.states.remote);
        put(out, item.judgement); put(out, item.entry);
        out << item.managed_program << item.needs_target_name << item.changed_since_preview
            << std::quoted(item.change_detail) << item.local_summary.recognized
            << std::quoted(item.local_summary.title) << std::quoted(item.local_summary.detail)
            << item.remote_summary.recognized << std::quoted(item.remote_summary.title)
            << std::quoted(item.remote_summary.detail);
    }
    for (const auto& p : session.problems) out << std::quoted(p.path) << std::quoted(p.detail);
    for (const auto& p : session.excluded) out << std::quoted(p);
    return out.str();
}

SyncSession synthetic_session(std::size_t count, bool mixed = true) {
    SyncSession session;
    session.mapping_id = "synthetic-mapping"; session.device_pair = "synthetic-pair";
    session.source_root = "synthetic-local"; session.target_root = "synthetic-remote";
    session.problems.push_back({"untouched", "display-only"}); session.excluded.push_back("excluded");
    const auto content = [](const std::string& bytes) {
        core::ContentId value;
        value.size_bytes = bytes.size(); value.digest = core::ContentDigest::from_bytes(bytes);
        value.mtime_ns = 987654321;
        return core::EntrySnapshot::present(value);
    };
    const auto old = content("old"), local = content("local"), remote = content("remote");
    for (std::size_t index = 0; index < count; ++index) {
        SyncItem item;
        item.path = "characters/item-" + std::to_string(index) + ".png";
        item.states = {item.path, old, local, remote};
        switch (mixed ? index % 10 : 0) {
            case 1: item.states.baseline = core::EntrySnapshot::unknown(); break;
            case 2: item.states.local = core::EntrySnapshot::absent(); break;
            case 3: item.states.remote = core::EntrySnapshot::absent(); break;
            case 4: item.states.local = old; item.states.remote = core::EntrySnapshot::absent(); break;
            case 5: item.states.remote = old; item.states.local = core::EntrySnapshot::absent(); break;
            case 6: item.states.remote = old; break;
            case 7: item.states.local = old; break;
            case 8: item.states.remote = local; break;
            case 9: item.states.local = item.states.remote = core::EntrySnapshot::absent(); break;
            default: break;
        }
        item.judgement = core::judge_item(item.states);
        item.entry.path = item.path; item.entry.judgement = item.judgement;
        item.entry.decision_key = "path:" + item.path;
        item.entry.peer_path = index % 3 == 0 ? "old-target-" + std::to_string(index) : "";
        item.entry.applied_from = "preserved-origin-" + std::to_string(index);
        item.managed_program = index % 7 == 0; item.changed_since_preview = index % 8 == 0;
        item.change_detail = "preserve-preview-recheck";
        item.needs_target_name = item.judgement.action == SyncAction::kConflictSameName;
        item.local_summary = {true, "local-title", "local-detail"};
        item.remote_summary = {true, "remote-title", "remote-detail"};
        session.plan.entries.push_back(item.entry); session.items.push_back(item);
    }
    core::PlanOptions options;
    options.protection = core::ProtectionFlag::kRequiresSaveConfirm | core::ProtectionFlag::kStageAndVerify;
    session.plan = core::build_plan(session.mapping_id, std::move(session.plan.entries), options);
    for (std::size_t i = 0; i < count; ++i) {
        session.items[i].entry = session.plan.entries[i];
        // Match the real builder: uncommitted name suggestions exist only on items.
        if (session.items[i].needs_target_name) session.items[i].entry.peer_path = "item-only-suggestion";
    }
    return session;
}

void compare_batch(SyncSession& actual, SyncSession& expected, const std::vector<std::string>& paths,
                   DecisionChoice choice) {
    const auto expected_count = reference_batch(expected, paths, choice);
    STSYNC_CHECK_EQ(decide_batch(actual, paths, choice), expected_count);
    STSYNC_CHECK(fingerprint(actual) == fingerprint(expected));
}

STSYNC_TEST(sync_batch_decisions_matches_legacy_all_choices_and_repeated_paths) {
    const std::vector<DecisionChoice> choices{DecisionChoice::kKeepLocal, DecisionChoice::kKeepRemote,
        DecisionChoice::kSkip, DecisionChoice::kUnresolved, DecisionChoice::kKeepBothRenamed};
    for (const auto choice : choices) {
        auto actual = synthetic_session(60), expected = actual;
        std::vector<std::string> paths{"missing"};
        for (std::size_t i = 0; i < actual.items.size(); ++i) {
            if (i % 3 == 0) continue;
            paths.push_back(actual.items[i].path);
            paths.push_back(actual.items[i].path);
        }
        compare_batch(actual, expected, paths, choice);
        for (const auto next : choices) compare_batch(actual, expected, paths, next);
    }
}

STSYNC_TEST(sync_batch_decisions_matches_legacy_empty_invalid_unordered_and_ambiguous) {
    for (int variant = 0; variant < 9; ++variant) {
        auto actual = synthetic_session(20);
        switch (variant) {
            case 0: std::reverse(actual.items.begin(), actual.items.end()); break;
            case 1: std::reverse(actual.plan.entries.begin(), actual.plan.entries.end()); break;
            case 2: actual.items.push_back(actual.items.front()); break;
            case 3: actual.plan.entries.push_back(actual.plan.entries.front()); break;
            case 4: actual.plan.entries[1].decision_key = actual.plan.entries[0].decision_key; break;
            case 5: actual.items[1].entry.judgement.action = SyncAction::kNone; break;
            case 6: actual.items.pop_back(); break;
            case 7: actual.plan.entries.pop_back(); break;
            case 8: actual.plan.entries[1].decision_key.clear(); break;
        }
        auto expected = actual;
        compare_batch(actual, expected, {}, DecisionChoice::kSkip);
        compare_batch(actual, expected, {"missing"}, DecisionChoice::kSkip);
        std::vector<std::string> paths;
        for (const auto& item : actual.items) paths.push_back(item.path);
        paths.push_back("characters/item-19.png");
        compare_batch(actual, expected, paths, DecisionChoice::kKeepLocal);
        compare_batch(actual, expected, paths, DecisionChoice::kSkip);
    }
}

STSYNC_TEST(sync_batch_decisions_random_sequences_preserve_full_identity) {
    std::mt19937 random(20261105);
    auto actual = synthetic_session(75), expected = actual;
    for (int sequence = 0; sequence < 100; ++sequence) {
        std::vector<std::string> paths;
        for (int count = 0; count < 30; ++count) paths.push_back("characters/item-" + std::to_string(random() % 90) + ".png");
        compare_batch(actual, expected, paths, static_cast<DecisionChoice>(random() % 5));
    }
}

STSYNC_TEST(sync_single_decisions_matches_legacy_all_choices_and_ambiguous_identities) {
    for (int variant = 0; variant < 10; ++variant) {
        auto actual = synthetic_session(30);
        switch (variant) {
            case 0: std::reverse(actual.items.begin(), actual.items.end()); break;
            case 1: std::reverse(actual.plan.entries.begin(), actual.plan.entries.end()); break;
            case 2: actual.items.push_back(actual.items.front()); break;
            case 3: actual.plan.entries.push_back(actual.plan.entries.front()); break;
            case 4: actual.plan.entries[1].decision_key = actual.plan.entries[0].decision_key; break;
            case 5: actual.items[1].entry.judgement.action = SyncAction::kNone; break;
            case 6: actual.items.pop_back(); break;
            case 7: actual.plan.entries.pop_back(); break;
            case 8: actual.plan.entries[1].decision_key.clear(); break;
            default: break;
        }
        auto expected = actual;
        for (const auto choice : {DecisionChoice::kKeepLocal, DecisionChoice::kKeepRemote,
                DecisionChoice::kKeepBothRenamed, DecisionChoice::kSkip, DecisionChoice::kUnresolved}) {
            for (std::size_t i = 0; i < 32; ++i) {
                const auto path = "characters/item-" + std::to_string(i) + ".png";
                const auto target = i % 2 ? "copy-" + std::to_string(i) + ".png" : "";
                STSYNC_CHECK_EQ(decide(actual, path, choice, target), reference_decide(expected, path, choice, target));
                STSYNC_CHECK(fingerprint(actual) == fingerprint(expected));
            }
        }
    }
}

STSYNC_TEST(sync_named_decisions_preserve_per_item_targets_partial_failures_and_identity) {
    for (int variant = 0; variant < 5; ++variant) {
        auto actual = synthetic_session(60);
        if (variant == 1) std::reverse(actual.items.begin(), actual.items.end());
        if (variant == 2) std::reverse(actual.plan.entries.begin(), actual.plan.entries.end());
        if (variant == 3) actual.plan.entries[1].decision_key = actual.plan.entries[0].decision_key;
        if (variant == 4) actual.items.push_back(actual.items.front());
        auto expected = actual;
        std::vector<SyncRenameDecision> requests{{"missing", "missing-copy"}};
        for (std::size_t i = 0; i < 60; ++i) {
            requests.push_back({"characters/item-" + std::to_string(i) + ".png",
                                i % 7 ? "copies/individual-" + std::to_string(i) : ""});
        }
        requests.push_back({requests[1].path, "explicit-second-name"});
        requests.push_back({requests[1].path, "explicit-final-name"});
        std::size_t count = 0;
        for (const auto& request : requests) {
            if (!request.target_name.empty() && reference_decide(expected, request.path,
                    DecisionChoice::kKeepBothRenamed, request.target_name)) ++count;
        }
        STSYNC_CHECK_EQ(decide_batch_renamed(actual, requests), count);
        STSYNC_CHECK(fingerprint(actual) == fingerprint(expected));
        const auto unchanged = fingerprint(actual);
        STSYNC_CHECK_EQ(decide_batch_renamed(actual, {{requests[1].path, ""}, {"missing", "name"}}), 0u);
        STSYNC_CHECK(fingerprint(actual) == unchanged);
    }
}

STSYNC_TEST(sync_named_decisions_suggestions_match_legacy_collisions_and_fallback) {
    auto session = synthetic_session(1, false);
    for (int index = 2; index < 1000; ++index) {
        SyncItem item;
        item.path = "cards/hero (" + std::to_string(index) + ").png";
        session.items.push_back(std::move(item));
    }
    const std::vector<std::string> paths{"cards/hero.png", "cards/hero.png", "cards/hero (2).png",
        "characters/item-0.png", "无扩展名", "folder/.hidden", "folder/a.b.c"};
    const auto requests = suggest_renamed_targets(session, paths);
    STSYNC_CHECK_EQ(requests.size(), paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i) {
        STSYNC_CHECK_EQ(requests[i].path, paths[i]);
        STSYNC_CHECK_EQ(requests[i].target_name, suggest_renamed_target(session, paths[i]));
    }
    STSYNC_CHECK_EQ(requests.front().target_name, std::string("cards/hero (copy).png"));
}

STSYNC_TEST(sync_decision_paths_targeted_scaling) {
    using clock = std::chrono::steady_clock;
    for (const std::size_t count : {1000u, 10000u, 30000u}) {
        auto actual = synthetic_session(count, false), expected = actual;
        const auto path = actual.items.back().path;
        auto start = clock::now();
        STSYNC_CHECK(reference_decide(expected, path, DecisionChoice::kKeepRemote));
        const auto old_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        start = clock::now();
        STSYNC_CHECK(decide(actual, path, DecisionChoice::kKeepRemote));
        const auto single_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        STSYNC_CHECK(fingerprint(actual) == fingerprint(expected));
        std::vector<std::string> paths;
        for (const auto& item : actual.items) paths.push_back(item.path);
        start = clock::now();
        const auto requests = suggest_renamed_targets(actual, paths);
        const auto naming_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        start = clock::now();
        STSYNC_CHECK_EQ(decide_batch_renamed(actual, requests), count);
        const auto named_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        STSYNC_CHECK_EQ(actual.pending_count(), 0u);
        STSYNC_CHECK_EQ(actual.executable_count(), count);
        STSYNC_CHECK_EQ(actual.plan.summary.push, count);
        STSYNC_CHECK_EQ(actual.plan.summary.deletes, 0u);
        for (std::size_t i = 0; i < count; ++i) {
            const auto& item = actual.items[i];
            STSYNC_CHECK_EQ(item.path, paths[i]);
            STSYNC_CHECK_EQ(item.entry.peer_path, requests[i].target_name);
            STSYNC_CHECK_EQ(item.entry.decision, DecisionChoice::kKeepBothRenamed);
            STSYNC_CHECK_EQ(item.entry.protection, actual.plan.copy_protection);
            STSYNC_CHECK_EQ(item.entry.applied_from, "preserved-origin-" + std::to_string(i));
            STSYNC_CHECK_EQ(item.change_detail, "preserve-preview-recheck");
            STSYNC_CHECK_EQ(item.local_summary.title, "local-title");
        }
        std::cout << "decision_paths N=" << count << " K=" << count
                  << " legacy_single_ms=" << old_ms << " single_ms=" << single_ms
                  << " naming_ms=" << naming_ms << " named_batch_ms=" << named_ms << '\n';
    }
    for (const std::size_t count : {50u, 100u, 200u, 400u}) {
        auto actual = synthetic_session(count, false), expected = actual;
        std::vector<std::string> paths;
        for (const auto& item : actual.items) paths.push_back(item.path);
        auto start = clock::now();
        for (const auto& path : paths)
            STSYNC_CHECK(reference_decide(expected, path, DecisionChoice::kKeepBothRenamed,
                                          suggest_renamed_target(expected, path)));
        const auto old_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        start = clock::now();
        STSYNC_CHECK_EQ(decide_batch_renamed(actual, suggest_renamed_targets(actual, paths)), count);
        const auto new_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        STSYNC_CHECK(fingerprint(actual) == fingerprint(expected));
        std::cout << "named_batch_reference N=" << count << " legacy_ms=" << old_ms
                  << " indexed_ms=" << new_ms << '\n';
    }
}

STSYNC_TEST(sync_batch_decisions_large_synthetic_scaling) {
    using clock = std::chrono::steady_clock;
    for (const std::size_t count : {1000u, 10000u, 50000u, 100000u}) {
        auto actual = synthetic_session(count, false);
        std::vector<std::string> paths;
        for (const auto& item : actual.items) paths.push_back(item.path);
        const auto begin = clock::now();
        STSYNC_CHECK_EQ(decide_batch(actual, paths, DecisionChoice::kKeepLocal), count);
        const auto elapsed = std::chrono::duration<double, std::milli>(clock::now() - begin).count();
        STSYNC_CHECK_EQ(actual.plan.summary.total, count);
        STSYNC_CHECK_EQ(actual.plan.summary.push, count);
        STSYNC_CHECK_EQ(actual.plan.summary.executable, count);
        STSYNC_CHECK_EQ(actual.plan.summary.pending_decisions, 0u);
        STSYNC_CHECK_EQ(actual.plan.summary.deletes, 0u);
        for (std::size_t i = 0; i < count; ++i) {
            STSYNC_CHECK_EQ(actual.items[i].entry.path, paths[i]);
            STSYNC_CHECK_EQ(actual.items[i].entry.decision, DecisionChoice::kKeepLocal);
            STSYNC_CHECK_EQ(actual.items[i].entry.protection, actual.plan.copy_protection);
            STSYNC_CHECK_EQ(actual.items[i].entry.applied_from, "preserved-origin-" + std::to_string(i));
            STSYNC_CHECK_EQ(actual.items[i].states.local.content.digest.hex,
                            actual.items.front().states.local.content.digest.hex);
        }
        std::cout << "batch_scaling optimized N=" << count << " K=" << paths.size()
                  << " elapsed_ms=" << elapsed << '\n';
    }
}

STSYNC_TEST(sync_batch_decisions_reference_scaling) {
    using clock = std::chrono::steady_clock;
    for (const std::size_t count : {200u, 400u, 800u, 1600u}) {
        auto actual = synthetic_session(count, false), expected = actual;
        std::vector<std::string> paths;
        for (const auto& item : actual.items) paths.push_back(item.path);
        const auto start = clock::now();
        STSYNC_CHECK_EQ(reference_batch(expected, paths, DecisionChoice::kKeepLocal), count);
        const auto old_ms = std::chrono::duration<double, std::milli>(clock::now() - start).count();
        const auto begin = clock::now();
        STSYNC_CHECK_EQ(decide_batch(actual, paths, DecisionChoice::kKeepLocal), count);
        const auto new_ms = std::chrono::duration<double, std::milli>(clock::now() - begin).count();
        STSYNC_CHECK(fingerprint(actual) == fingerprint(expected));
        std::cout << "batch_scaling reference N=" << count << " K=" << paths.size()
                  << " legacy_ms=" << old_ms << " optimized_ms=" << new_ms << '\n';
    }
}
}  // namespace
}  // namespace stsync::desktop
