// End-to-end pipeline over a real file system.
//
// Unlike the unit cases, this test creates two directories with actual files
// (Chinese and emoji names, a deep Chinese path, differing mtimes), scans them,
// judges every mapped path and builds a plan. It is the file-system level
// evidence for the shared judgement, protection and decision semantics.

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/core/content.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/plan.hpp"
#include "stsync/core/relative_path.hpp"
#include "test_support.hpp"

namespace {

namespace fs = std::filesystem;
using stsync::core::DecisionChoice;
using stsync::core::EntrySnapshot;
using stsync::core::ItemStates;
using stsync::core::JudgeOptions;
using stsync::core::PathRules;
using stsync::core::PlanEntry;
using stsync::core::ProtectionFlag;
using stsync::core::SyncPlan;

// The repository and build paths contain non-ASCII characters, so every path is
// built from UTF-8 explicitly.
fs::path to_path(const std::string& utf8) {
    return fs::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string to_utf8(const fs::path& path) {
    const std::u8string text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

bool write_bytes(const fs::path& file, std::string_view data) {
    std::error_code error;
    fs::create_directories(file.parent_path(), error);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(stream);
}

std::string read_bytes(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

EntrySnapshot snapshot_of(std::string_view data, std::uint64_t mtime_ns) {
    stsync::core::ContentId id;
    id.size_bytes = data.size();
    id.digest = stsync::core::ContentDigest::from_bytes(data);
    id.mtime_ns = mtime_ns;
    return EntrySnapshot::present(std::move(id));
}

struct ScannedTree {
    std::map<std::string, EntrySnapshot> entries;
};

// Mirrors what a real scan does: walk the tree, drop paths the target file
// system rejects, and describe every remaining file by size and digest.
ScannedTree scan_tree(const fs::path& root, const PathRules& rules, std::uint64_t mtime_ns) {
    ScannedTree tree;
    std::error_code error;
    for (fs::recursive_directory_iterator iterator(root, error), end; iterator != end;
         iterator.increment(error)) {
        if (error) {
            break;
        }
        if (!iterator->is_regular_file(error)) {
            continue;
        }
        const fs::path relative = fs::relative(iterator->path(), root, error);
        if (error) {
            break;
        }
        const std::string raw = to_utf8(relative);
        const stsync::core::PathValidation validation =
            stsync::core::normalize_relative_path(raw, rules);
        if (!validation.ok()) {
            continue;
        }
        const std::string data = read_bytes(iterator->path());
        stsync::core::ContentId id;
        id.size_bytes = data.size();
        id.digest = stsync::core::ContentDigest::from_bytes(data);
        id.mtime_ns = mtime_ns;
        tree.entries[validation.path.value] = EntrySnapshot::present(std::move(id));
    }
    return tree;
}

EntrySnapshot look_up(const ScannedTree& tree, const std::string& path) {
    const auto found = tree.entries.find(path);
    return found == tree.entries.end() ? EntrySnapshot::absent() : found->second;
}

const PlanEntry* find_entry(const SyncPlan& plan, const std::string& path) {
    for (const PlanEntry& entry : plan.entries) {
        if (entry.path == path) {
            return &entry;
        }
    }
    return nullptr;
}

std::string scenario_root() {
    return std::string(STSYNC_INTEGRATION_TMP_DIR) + "/dual-tree";
}

std::string action_of(const PlanEntry& entry) {
    return stsync::core::to_string(entry.judgement.action);
}

std::string decision_action_of(const PlanEntry& entry) {
    return stsync::core::to_string(stsync::core::effective_action(entry));
}

}  // namespace

STSYNC_TEST(scan_keeps_unicode_paths_and_ignores_mtime) {
    const fs::path root = to_path(scenario_root());
    std::error_code error;
    fs::remove_all(root, error);

    const fs::path local = root / to_path("本地");
    const fs::path remote = root / to_path("对端");
    const std::string card = "card-bytes-1";
    const std::string emoji_name = "聊天/长会话😀.jsonl";
    const std::string deep_name = "深度/目录/很长的中文目录名称/继续向下/再一层/最后的资料文件.json";

    STSYNC_CHECK(write_bytes(local / to_path("角色卡/爱丽丝.png"), card));
    STSYNC_CHECK(write_bytes(remote / to_path("角色卡/爱丽丝.png"), card));
    STSYNC_CHECK(write_bytes(local / to_path(emoji_name), "session-v2"));
    STSYNC_CHECK(write_bytes(remote / to_path(emoji_name), "session-v3"));
    STSYNC_CHECK(write_bytes(remote / to_path("世界书/共同.json"), "world-info-v1"));
    STSYNC_CHECK(write_bytes(remote / to_path("角色卡/鲍勃.png"), "bob-card"));
    STSYNC_CHECK(write_bytes(local / to_path(deep_name), "deep-bytes"));
    STSYNC_CHECK(write_bytes(remote / to_path(deep_name), "deep-bytes"));

    const PathRules windows = PathRules::windows();
    const ScannedTree local_tree = scan_tree(local, windows, 1000);
    const ScannedTree remote_tree = scan_tree(remote, windows, 9000);

    STSYNC_CHECK_EQ(local_tree.entries.size(), static_cast<std::size_t>(3));
    STSYNC_CHECK_EQ(remote_tree.entries.size(), static_cast<std::size_t>(5));

    // Unicode leaf names survive the scan unchanged and stay '/'-separated.
    STSYNC_CHECK(local_tree.entries.count(emoji_name) == 1);
    STSYNC_CHECK(local_tree.entries.count(deep_name) == 1);
    STSYNC_CHECK(local_tree.entries.count("角色卡/爱丽丝.png") == 1);
    for (const auto& item : local_tree.entries) {
        STSYNC_CHECK(item.first.find('\\') == std::string::npos);
        STSYNC_CHECK(item.second.is_present());
        STSYNC_CHECK(item.second.has_identity());
    }

    // Identical bytes with different modification times still compare equal.
    const EntrySnapshot local_card = look_up(local_tree, "角色卡/爱丽丝.png");
    const EntrySnapshot remote_card = look_up(remote_tree, "角色卡/爱丽丝.png");
    STSYNC_CHECK(local_card.content.same_content(remote_card.content));
    STSYNC_CHECK(local_card.content.mtime_ns != remote_card.content.mtime_ns);
    STSYNC_CHECK(stsync::core::same_observed_content(local_card, remote_card));
    STSYNC_CHECK(!local_card.content.same_content(look_up(remote_tree, "角色卡/鲍勃.png").content));

    // The deep Chinese path stays inside the path limits.
    const stsync::core::PathValidation deep =
        stsync::core::normalize_relative_path(deep_name, windows);
    STSYNC_CHECK(deep.ok());
    STSYNC_CHECK_EQ(deep.path.components.size(), static_cast<std::size_t>(6));
    STSYNC_CHECK_EQ(deep.path.leaf(), std::string("最后的资料文件.json"));

    fs::remove_all(root, error);
}

STSYNC_TEST(dual_tree_plan_matches_shared_semantics) {
    const fs::path root = to_path(scenario_root());
    std::error_code error;
    fs::remove_all(root, error);

    const fs::path local = root / to_path("本地");
    const fs::path remote = root / to_path("对端");
    const std::string card = "card-bytes-1";
    const std::string session_v1 = "session-v1";
    const std::string session_local = "session-v2";
    const std::string session_remote = "session-v3";
    const std::string shared = "world-info-v1";
    const std::string emoji_name = "聊天/长会话😀.jsonl";
    const std::string shared_name = "世界书/共同.json";
    const std::string card_name = "角色卡/爱丽丝.png";
    const std::string bob_name = "角色卡/鲍勃.png";

    STSYNC_CHECK(write_bytes(local / to_path(card_name), card));
    STSYNC_CHECK(write_bytes(remote / to_path(card_name), card));
    STSYNC_CHECK(write_bytes(local / to_path(emoji_name), session_local));
    STSYNC_CHECK(write_bytes(remote / to_path(emoji_name), session_remote));
    STSYNC_CHECK(write_bytes(remote / to_path(shared_name), shared));
    STSYNC_CHECK(write_bytes(remote / to_path(bob_name), "bob-card"));

    const PathRules windows = PathRules::windows();
    const ScannedTree local_tree = scan_tree(local, windows, 1000);
    const ScannedTree remote_tree = scan_tree(remote, windows, 2000);

    // Baseline recorded by an earlier confirmed sync.
    const EntrySnapshot card_base = snapshot_of(card, 500);
    const EntrySnapshot session_base = snapshot_of(session_v1, 500);
    const EntrySnapshot shared_base = snapshot_of(shared, 500);

    std::vector<PlanEntry> entries;
    const auto add = [&](const std::string& path, const EntrySnapshot& baseline) {
        ItemStates states;
        states.path = path;
        states.baseline = baseline;
        states.local = look_up(local_tree, path);
        states.remote = look_up(remote_tree, path);
        PlanEntry entry;
        entry.path = path;
        entry.judgement = stsync::core::judge_item(states, JudgeOptions{});
        entries.push_back(std::move(entry));
    };
    add(card_name, card_base);
    add(emoji_name, session_base);
    add(shared_name, shared_base);
    add(bob_name, EntrySnapshot::unknown());

    stsync::core::PlanOptions options;
    options.include_deletes = true;  // this scenario explicitly approves deletion propagation
    SyncPlan plan = stsync::core::build_plan("mapping-integration", entries, options);
    STSYNC_CHECK_EQ(plan.entries.size(), static_cast<std::size_t>(4));
    STSYNC_CHECK_EQ(plan.summary.conflicts, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.pending_decisions, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.executable, static_cast<std::size_t>(2));

    const PlanEntry* card_entry = find_entry(plan, card_name);
    const PlanEntry* session_entry = find_entry(plan, emoji_name);
    const PlanEntry* shared_entry = find_entry(plan, shared_name);
    const PlanEntry* bob_entry = find_entry(plan, bob_name);
    STSYNC_CHECK(card_entry != nullptr && session_entry != nullptr && shared_entry != nullptr &&
                 bob_entry != nullptr);
    if (card_entry == nullptr || session_entry == nullptr || shared_entry == nullptr ||
        bob_entry == nullptr) {
        fs::remove_all(root, error);
        return;
    }

    // Identical content is confirmed; a different modification time does not
    // matter. A confirmation writes nothing, so it carries no protection and is
    // not an executable step.
    STSYNC_CHECK_EQ(action_of(*card_entry), std::string("confirm_identical"));
    STSYNC_CHECK(!card_entry->judgement.requires_decision);
    STSYNC_CHECK(card_entry->protection == ProtectionFlag::kNone);

    // Both ends modified the chat file: a conflict that needs a decision.
    STSYNC_CHECK_EQ(action_of(*session_entry), std::string("conflict_content"));
    STSYNC_CHECK_EQ(stsync::core::to_string(session_entry->judgement.local_change),
                    std::string("modified"));
    STSYNC_CHECK_EQ(stsync::core::to_string(session_entry->judgement.remote_change),
                    std::string("modified"));
    STSYNC_CHECK(session_entry->judgement.requires_decision);
    STSYNC_CHECK(stsync::core::is_conflict(*session_entry));
    // An unresolved conflict is never executable and claims no protection,
    // because no action has been chosen yet.
    STSYNC_CHECK_EQ(decision_action_of(*session_entry), std::string("conflict_content"));
    STSYNC_CHECK(session_entry->protection == ProtectionFlag::kNone);

    // The local deletion propagates because the remote copy still matches the
    // confirmed baseline.
    STSYNC_CHECK_EQ(action_of(*shared_entry), std::string("propagate_delete_to_remote"));
    STSYNC_CHECK_EQ(stsync::core::to_string(shared_entry->judgement.direction),
                    std::string("to_remote"));
    STSYNC_CHECK_EQ(stsync::core::to_string(shared_entry->judgement.remote_change),
                    std::string("unchanged"));
    STSYNC_CHECK(!shared_entry->judgement.requires_decision);
    STSYNC_CHECK(stsync::core::has_flag(shared_entry->protection,
                                        ProtectionFlag::kRecycleBeforeDelete));

    // A file that only the remote side has, without trusted history, is copied
    // instead of being treated as a local deletion.
    STSYNC_CHECK_EQ(action_of(*bob_entry), std::string("copy_remote_to_local"));
    STSYNC_CHECK_EQ(bob_entry->judgement.reason_code, std::string("remote_only_unknown_history"));
    STSYNC_CHECK_EQ(stsync::core::to_string(bob_entry->judgement.direction),
                    std::string("to_local"));
    STSYNC_CHECK(!bob_entry->judgement.requires_decision);

    // The whole plan stays consistent with the recorded baseline.
    STSYNC_CHECK_EQ(plan.mapping_id, std::string("mapping-integration"));
    STSYNC_CHECK_EQ(plan.summary.deletes, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.pull, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.confirmations, static_cast<std::size_t>(1));

    // A batch decision touches the selected conflict only.
    const std::size_t applied = stsync::core::apply_batch_decision(
        plan, {session_entry->decision_key}, DecisionChoice::kKeepRemote);
    STSYNC_CHECK_EQ(applied, static_cast<std::size_t>(1));
    const PlanEntry* session_after = find_entry(plan, emoji_name);
    const PlanEntry* bob_after = find_entry(plan, bob_name);
    STSYNC_CHECK(session_after != nullptr && bob_after != nullptr);
    if (session_after == nullptr || bob_after == nullptr) {
        fs::remove_all(root, error);
        return;
    }
    STSYNC_CHECK_EQ(decision_action_of(*session_after), std::string("copy_remote_to_local"));
    STSYNC_CHECK(stsync::core::is_executable(*session_after));
    // Resolving the conflict into a copy brings the overwrite protection with
    // it: the local file is about to be replaced.
    STSYNC_CHECK(stsync::core::has_flag(session_after->protection,
                                        ProtectionFlag::kBackupBeforeOverwrite));
    STSYNC_CHECK(stsync::core::has_flag(session_after->protection,
                                        ProtectionFlag::kStageAndVerify));
    STSYNC_CHECK_EQ(plan.summary.pending_decisions, static_cast<std::size_t>(0));
    STSYNC_CHECK_EQ(plan.summary.pull, static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(plan.summary.executable, static_cast<std::size_t>(3));
    STSYNC_CHECK(bob_after->decision == DecisionChoice::kUnresolved);
    STSYNC_CHECK_EQ(decision_action_of(*bob_after), std::string("copy_remote_to_local"));

    fs::remove_all(root, error);
}