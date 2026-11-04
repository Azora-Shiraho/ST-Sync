#include "engine/baseline_store.hpp"
#include "engine/executor.hpp"
#include "engine/manifest.hpp"
#include "engine/sync_session.hpp"
#include "engine/toolchain.hpp"
#include "stsync/core/sha256.hpp"
#include "test_support.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

STSYNC_TEST(mapping_absolute_root_preserves_root_prefixes) {
#if defined(_WIN32)
    const std::string separator = "\\";
#else
    const std::string separator = "/";
    STSYNC_CHECK_EQ(mapping_absolute_root("/", "data"), std::string("/data"));
    STSYNC_CHECK_EQ(mapping_absolute_root("/", ""), std::string("/"));
    STSYNC_CHECK_EQ(mapping_absolute_root("/tmp/space/", "/data/"),
                    std::string("/tmp/space/data"));
    STSYNC_CHECK(fs::path(mapping_absolute_root("/tmp/space", "data")).is_absolute());
#endif
    STSYNC_CHECK_EQ(mapping_absolute_root("C:\\space\\", "data"),
                    std::string("C:\\space") + separator + "data");
    STSYNC_CHECK_EQ(mapping_absolute_root("C:\\", "data"), std::string("C:\\data"));
    STSYNC_CHECK_EQ(mapping_absolute_root("C:\\", ""), std::string("C:\\"));
    STSYNC_CHECK_EQ(mapping_absolute_root("\\\\server\\share\\", "data"),
                    std::string("\\\\server\\share") + separator + "data");
    STSYNC_CHECK_EQ(mapping_absolute_root("", "/data/"), std::string("data"));
}


// Every case works in its own subtree of the build test directory. The names are
// ASCII so the cases themselves do not depend on the host encoding; the encoding
// rule has its own case in the directory scan tests.
fs::path case_root(const std::string& name) {
    const fs::path base = fs::path(STSYNC_DESKTOP_TEST_TMP_DIR) / "p3" / name;
    std::error_code code;
    fs::remove_all(base, code);
    fs::create_directories(base, code);
    return base;
}

void write_text(const fs::path& file, const std::string& text) {
    std::error_code code;
    fs::create_directories(file.parent_path(), code);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    stream << text;
}

std::string read_text(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::string text;
    stream.seekg(0, std::ios::end);
    text.resize(static_cast<std::size_t>(stream.tellg()));
    stream.seekg(0, std::ios::beg);
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    return text;
}

bool path_exists(const fs::path& path) {
    std::error_code code;
    return fs::exists(path, code);
}

// Ages a file in the clock last_write_time reports, so the retention policy can
// be checked without waiting.
void age_file(const fs::path& file, int days) {
    std::error_code code;
    const fs::file_time_type target =
        fs::file_time_type::clock::now() - std::chrono::hours(24 * days);
    fs::last_write_time(file, target, code);
}

// The two ends of one case.
//
// Content is where the mapped files actually are: two directories inside the
// case, mirroring a real deployment where the ends are different machines and
// therefore use the same mapping relative root. Each end keeps its sync metadata
// in its own material space, so a push cannot reach this end's content through
// the file system and a push followed by a pull stays a meaningful sequence.
struct Case {
    fs::path base;
    fs::path local_space;
    fs::path remote_space;
    fs::path local_content;
    fs::path remote_content;
    core::MappingRange range{};
    std::string task_stamp{"20261015T000000Z"};

    Case() {
        range.mapping_id = "mapping-1";
        range.source_relative = "Tavern";
        range.target_relative = "Tavern";
    }

    std::string mapping_id() const { return range.mapping_id; }
    std::string device_pair() const { return "pair-local-remote"; }

    // Absolute mapping roots, derived exactly the way the application derives
    // them: material space plus the mapping's relative root.
    std::string local_root() const {
        return mapping_absolute_root(path_to_utf8(local_space), range.source_relative);
    }
    std::string remote_root() const {
        return mapping_absolute_root(path_to_utf8(remote_space), range.target_relative);
    }
    std::string local_space_text() const { return path_to_utf8(local_space); }
    std::string remote_space_text() const { return path_to_utf8(remote_space); }

    fs::path local_file_dir() const { return path_from_utf8(local_root()); }
    fs::path remote_file_dir() const { return path_from_utf8(remote_root()); }
};

Case make_case(const std::string& name) {
    Case item;
    item.base = case_root(name);
    item.local_space = item.base / "local-space";
    item.remote_space = item.base / "remote-space";
    item.local_content = item.base / "local-content" / "Tavern";
    item.remote_content = item.base / "remote-content" / "Tavern";
    std::error_code code;
    fs::create_directories(item.local_content, code);
    fs::create_directories(item.remote_content, code);
    // Platform path normalization may differ from the host temp root. Reset the
    // actual isolated test mapping too, so repeated runs cannot inherit files.
    fs::remove_all(item.local_file_dir(), code);
    fs::remove_all(item.remote_file_dir(), code);
    fs::create_directories(item.local_file_dir(), code);
    fs::create_directories(item.remote_file_dir(), code);
    return item;
}

core::Baseline empty_baseline(const std::string& mapping_id, const std::string& device_pair) {
    core::Baseline baseline;
    baseline.mapping_id = mapping_id;
    baseline.device_pair = device_pair;
    return baseline;
}

SyncSession build(const Case& item, const core::Baseline& baseline) {
    Manifest local = collect_manifest(item.local_root(), item.mapping_id());
    Manifest remote = collect_manifest(item.remote_root(), item.mapping_id());
    return build_sync_session(item.mapping_id(), item.device_pair(), baseline, local, remote,
                              item.remote_root());
}

core::Baseline baseline_with(const std::string& mapping_id, const std::string& device_pair,
                             const std::string& path, const std::string& content) {
    core::Baseline baseline = empty_baseline(mapping_id, device_pair);
    core::BaselineEntry entry;
    entry.state = core::EntryState::kPresent;
    entry.content.size_bytes = content.size();
    entry.content.digest = core::ContentDigest::from_bytes(content);
    entry.last_task_id = "seed";
    entry.revision = 1;
    baseline.entries[path] = entry;
    baseline.revision = 1;
    return baseline;
}

const SyncItem* item_for(const SyncSession& session, const std::string& path) {
    return session.find(path);
}

std::size_t count_files(const fs::path& directory) {
    std::error_code code;
    std::size_t count = 0;
    if (!fs::is_directory(directory, code)) {
        return 0;
    }
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(directory, code)) {
        if (entry.is_regular_file()) {
            ++count;
        }
    }
    return count;
}

}  // namespace

STSYNC_TEST(p3_recovery_keeps_missing_backup_open_and_retention_preserves_it) {
    Case item = make_case("missing-backup");
    TxHeader header;
    header.task_id = "needs-attention";
    header.source_root = item.local_root();
    header.target_root = item.remote_root();
    const fs::path journal = tx_journal_path(item.remote_space, header.task_id);
    STSYNC_CHECK(append_tx_header(journal, header));
    TxEntry entry;
    entry.path = "cards/a.png";
    entry.phase = TxPhase::kBackedUp;
    const fs::path backup = tx_backup_root(item.remote_space, header.task_id) / "cards/a.png";
    entry.backup_path = path_to_utf8(backup);
    STSYNC_CHECK(append_tx_entry(journal, header, entry));
    const auto recovery = recover_transaction(item.remote_space, journal);
    STSYNC_CHECK(!recovery.consistent);
    STSYNC_CHECK(!recovery.finished);
    STSYNC_CHECK_EQ(find_unfinished_journals(item.remote_space).size(), std::size_t{1});
    write_text(backup, "old");
    age_file(backup, 90);
    RetentionPolicy policy;
    policy.backup_days = 0;
    policy.max_backup_tasks = 0;
    const auto retained = apply_retention(item.remote_space, policy);
    STSYNC_CHECK_EQ(retained.backups_removed, std::size_t{0});
    STSYNC_CHECK(path_exists(backup));
    const auto retried = recover_transaction(item.remote_space, journal);
    STSYNC_CHECK(retried.consistent && retried.finished);
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "cards/a.png"), std::string("old"));
}

STSYNC_TEST(p3_recovery_preserves_truncated_tail_and_blocks_corrupt_middle) {
    Case item = make_case("truncated-journal");
    TxHeader header;
    header.task_id = "truncated";
    header.source_root = item.local_root();
    header.target_root = item.remote_root();
    const auto journal = tx_journal_path(item.remote_space, header.task_id);
    STSYNC_CHECK(append_tx_header(journal, header));
    {
        std::ofstream stream(journal, std::ios::binary | std::ios::app);
        stream << "{\"phase\":";
    }
    const auto recovered = recover_transaction(item.remote_space, journal);
    STSYNC_CHECK(recovered.consistent && recovered.finished);
    STSYNC_CHECK(read_tx_journal(journal)->finished);
    fs::path incomplete = journal;
    incomplete += ".incomplete";
    STSYNC_CHECK(path_exists(incomplete));
    header.task_id = "corrupt";
    const auto corrupt = tx_journal_path(item.remote_space, header.task_id);
    STSYNC_CHECK(append_tx_header(corrupt, header));
    {
        std::ofstream stream(corrupt, std::ios::binary | std::ios::app);
        stream << "invalid-middle\n";
    }
    STSYNC_CHECK(append_tx_finish(corrupt, header, false, {}));
    const auto blocked = recover_transaction(item.remote_space, corrupt);
    STSYNC_CHECK(!blocked.consistent && !blocked.finished);
    STSYNC_CHECK_EQ(find_unfinished_journals(item.remote_space).size(), std::size_t{1});
}

STSYNC_TEST(p3_staging_failure_preserves_the_original_target) {
    Case item = make_case("staging-failure");
    write_text(item.local_file_dir() / "a.txt", "new");
    write_text(item.remote_file_dir() / "a.txt", "old");
    const auto baseline = baseline_with("mapping-1", item.device_pair(), "a.txt", "old");
    auto session = build_sync_session("mapping-1", item.device_pair(), baseline,
        collect_manifest(item.local_root(), "mapping-1"),
        collect_manifest(item.remote_root(), "mapping-1"), item.remote_root());
    const std::string task = "staging-failure";
    write_text(tx_staging_root(item.remote_space, task), "blocks staging directory");
    const auto result = execute_plan(plan_execution(session, task, item.local_root(), item.remote_root()),
                                     item.remote_space);
    STSYNC_CHECK(!result.ok);
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "a.txt"), std::string("old"));
    STSYNC_CHECK_EQ(read_text(tx_backup_root(item.remote_space, task) / "a.txt"), std::string("old"));
}

STSYNC_TEST(p3_manifest_reports_facts_and_skips_management_directories) {
    Case item = make_case("manifest");
    write_text(item.local_file_dir() / "cards" / "alice.png", "alice");
    write_text(item.local_file_dir() / "cards" / "bob.png", "bob");
    write_text(item.local_file_dir() / ".git" / "config", "gitdata");
    write_text(item.local_file_dir() / "node_modules" / "pkg" / "index.js", "module");
    write_text(item.local_file_dir() / ".stsync" / "baseline.json", "{}");

    const Manifest manifest = collect_manifest(item.local_root(), item.mapping_id());
    STSYNC_CHECK_EQ(manifest.entries.size(), std::size_t{2});
    STSYNC_CHECK(manifest.find("cards/alice.png") != nullptr);
    STSYNC_CHECK(manifest.find("cards/bob.png") != nullptr);
    STSYNC_CHECK(manifest.find(".git/config") == nullptr);
    STSYNC_CHECK(manifest.find("node_modules/pkg/index.js") == nullptr);
    STSYNC_CHECK(manifest.find(".stsync/baseline.json") == nullptr);
    STSYNC_CHECK_EQ(manifest.total_bytes, std::uint64_t{8});
    // The skipped directories are reported as facts so the preview can explain
    // why content on disk is not part of the plan.
    STSYNC_CHECK(!manifest.excluded.empty());
    STSYNC_CHECK_EQ(manifest.excluded.size(), std::size_t{3});

    const ManifestEntry* alice = manifest.find("cards/alice.png");
    STSYNC_CHECK(alice != nullptr);
    if (alice != nullptr) {
        STSYNC_CHECK_EQ(alice->digest, core::ContentDigest::from_bytes("alice").hex);
    }

    const Manifest missing = collect_manifest(path_to_utf8(item.base / "absent"),
                                             item.mapping_id());
    STSYNC_CHECK(!missing.ok());
}

STSYNC_TEST(p3_managed_program_is_not_deployed_by_the_file_executor) {
    Case item = make_case("managed-program");
    write_text(item.local_file_dir() / "server.js", "managed source");
    auto baseline = empty_baseline(item.mapping_id(), item.device_pair());
    auto session = build(item, baseline);
    STSYNC_CHECK(session.find("server.js") != nullptr);
    if (auto* source = session.find("server.js")) source->managed_program = true;
    const auto outcome = execute_plan(
        plan_execution(session, "managed-program", item.local_root(), item.remote_root()), item.remote_space);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{0});
    STSYNC_CHECK_EQ(outcome.skipped, std::size_t{1});
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "server.js"));
    record_execution(baseline, outcome, "2026-10-16T00:00:00Z");
    STSYNC_CHECK(baseline.entries.empty());
}

STSYNC_TEST(p3_excluded_history_does_not_become_a_delete_or_confirmation) {
    Case item = make_case("excluded-history");
    write_text(item.local_file_dir() / "separate" / "a.txt", "local");
    write_text(item.remote_file_dir() / "separate" / "a.txt", "remote");
    auto baseline = baseline_with(item.mapping_id(), item.device_pair(), "separate/a.txt", "old");
    SyncSessionOptions options;
    options.excluded_paths = {"separate"};
    const auto session = build_sync_session(item.mapping_id(), item.device_pair(), baseline,
        collect_manifest(item.local_root(), item.mapping_id()),
        collect_manifest(item.remote_root(), item.mapping_id()), item.remote_root(), options);
    STSYNC_CHECK(session.items.empty());
    const auto outcome = execute_plan(plan_execution(session, "excluded", item.local_root(), item.remote_root()),
                                      item.remote_space);
    record_execution(baseline, outcome, "2026-10-16T00:00:00Z");
    STSYNC_CHECK_EQ(read_text(item.local_file_dir() / "separate/a.txt"), std::string("local"));
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "separate/a.txt"), std::string("remote"));
    STSYNC_CHECK(baseline.find("separate/a.txt") != nullptr);
    if (baseline.find("separate/a.txt"))
        STSYNC_CHECK_EQ(baseline.find("separate/a.txt")->content.digest.hex,
                         core::ContentDigest::from_bytes("old").hex);
}

STSYNC_TEST(p3_incomplete_manifest_and_late_target_block_execution) {
    Case item = make_case("late-target");
    write_text(item.local_file_dir() / "a.txt", "incoming");
    auto session = build(item, empty_baseline(item.mapping_id(), item.device_pair()));
    write_text(item.remote_file_dir() / "a.txt", "created-after-preview");
    const auto outcome = execute_plan(
        plan_execution(session, "late-target", item.local_root(), item.remote_root()), item.remote_space);
    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "a.txt"), std::string("created-after-preview"));
    Manifest partial = collect_manifest(item.local_root(), item.mapping_id());
    partial.truncated = true;
    auto blocked = build_sync_session(item.mapping_id(), item.device_pair(),
        empty_baseline(item.mapping_id(), item.device_pair()), partial,
        collect_manifest(item.remote_root(), item.mapping_id()), item.remote_root());
    STSYNC_CHECK(!blocked.ok());
    STSYNC_CHECK(!plan_execution(blocked, "partial", item.local_root(), item.remote_root()).executable());
}

STSYNC_TEST(p3_renamed_copy_does_not_confirm_the_original_conflict) {
    Case item = make_case("rename-consensus");
    write_text(item.local_file_dir() / "a.txt", "local");
    write_text(item.remote_file_dir() / "a.txt", "remote");
    auto baseline = empty_baseline(item.mapping_id(), item.device_pair());
    auto session = build(item, baseline);
    STSYNC_CHECK(decide(session, "a.txt", core::DecisionChoice::kKeepBothRenamed, "a-copy.txt"));
    const auto outcome = execute_plan(plan_execution(session, "rename", item.local_root(), item.remote_root()),
                                      item.remote_space);
    STSYNC_CHECK(outcome.ok);
    record_execution(baseline, outcome, "2026-10-16T00:00:00Z");
    STSYNC_CHECK(baseline.entries.empty());
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "a.txt"), std::string("remote"));
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "a-copy.txt"), std::string("local"));
}

STSYNC_TEST(p3_independent_additions_copy_in_both_directions) {
    // Independent additions on both ends: this end has alice, the peer has bob.
    // The session holds one entry per direction and each of them is executed
    // against the end that has to receive the content.
    Case push_case = make_case("independent-push");
    write_text(push_case.local_file_dir() / "cards" / "alice.png", "alice-local");

    Case pull_case = make_case("independent-pull");
    write_text(pull_case.remote_file_dir() / "cards" / "bob.png", "bob-remote");

    const core::Baseline push_baseline =
        empty_baseline(push_case.mapping_id(), push_case.device_pair());
    SyncSession push_session = build(push_case, push_baseline);
    STSYNC_CHECK_EQ(push_session.items.size(), std::size_t{1});
    STSYNC_CHECK_EQ(push_session.excluded.size(), std::size_t{0});
    const SyncItem* alice = item_for(push_session, "cards/alice.png");
    STSYNC_CHECK(alice != nullptr);
    if (alice != nullptr) {
        STSYNC_CHECK_EQ(alice->judgement.action, core::SyncAction::kCopyLocalToRemote);
        STSYNC_CHECK_EQ(alice->judgement.reason_code, std::string("local_only_unknown_history"));
    }
    STSYNC_CHECK_EQ(push_session.plan.summary.executable, std::size_t{1});
    STSYNC_CHECK_EQ(push_session.plan.summary.pending_decisions, std::size_t{0});

    ExecutePlan push = plan_execution(push_session, push_case.task_stamp + "-push",
                                      push_case.local_root(), push_case.remote_root());
    STSYNC_CHECK_EQ(push.ops.size(), std::size_t{1});
    if (!push.ops.empty()) {
        STSYNC_CHECK_EQ(push.ops.front().kind, ExecuteOpKind::kCopy);
        STSYNC_CHECK(!push.ops.front().write_to_source_root);
    }
    const ExecuteOutcome push_outcome = execute_plan(push, push_case.remote_space);
    STSYNC_CHECK(push_outcome.ok);
    STSYNC_CHECK_EQ(push_outcome.copied, std::size_t{1});
    STSYNC_CHECK(read_text(push_case.remote_file_dir() / "cards" / "alice.png") == "alice-local");

    const core::Baseline pull_baseline =
        empty_baseline(pull_case.mapping_id(), pull_case.device_pair());
    SyncSession pull_session = build(pull_case, pull_baseline);
    STSYNC_CHECK_EQ(pull_session.items.size(), std::size_t{1});
    const SyncItem* bob = item_for(pull_session, "cards/bob.png");
    STSYNC_CHECK(bob != nullptr);
    if (bob != nullptr) {
        STSYNC_CHECK_EQ(bob->judgement.action, core::SyncAction::kCopyRemoteToLocal);
        STSYNC_CHECK_EQ(bob->judgement.reason_code, std::string("remote_only_unknown_history"));
    }
    STSYNC_CHECK_EQ(pull_session.plan.summary.executable, std::size_t{1});

    ExecutePlan pull = plan_execution(pull_session, pull_case.task_stamp + "-pull",
                                      pull_case.local_root(), pull_case.remote_root());
    STSYNC_CHECK_EQ(pull.ops.size(), std::size_t{1});
    if (!pull.ops.empty()) {
        STSYNC_CHECK_EQ(pull.ops.front().kind, ExecuteOpKind::kCopy);
        STSYNC_CHECK(pull.ops.front().write_to_source_root);
    }
    const ExecuteOutcome pull_outcome = execute_plan(pull, pull_case.local_space);
    STSYNC_CHECK(pull_outcome.ok);
    STSYNC_CHECK_EQ(pull_outcome.copied, std::size_t{1});
    STSYNC_CHECK(read_text(pull_case.local_file_dir() / "cards" / "bob.png") == "bob-remote");
    STSYNC_CHECK(read_text(pull_case.remote_file_dir() / "cards" / "bob.png") == "bob-remote");
}

STSYNC_TEST(p3_tavern_material_files_keep_full_versions_and_repeat_idempotently) {
    Case item = make_case("tavern-material-complete-files");
    constexpr char phone_card_data[] =
        "PNG-phone-card-bytes\0chara:{\"name\":\"Phone\",\"future_field\":{\"x\":1}}";
    constexpr char desktop_card_data[] =
        "PNG-desktop-card-bytes\0ccv3:{\"name\":\"Desktop\",\"unknown\":[1,2,3]}";
    const std::string phone_card(phone_card_data, sizeof(phone_card_data) - 1);
    const std::string desktop_card(desktop_card_data, sizeof(desktop_card_data) - 1);
    const std::string phone_branch = "{\"mes\":\"phone branch\",\"swipe_id\":7}\n";
    const std::string desktop_branch = "{\"mes\":\"desktop branch\",\"swipe_id\":11}\n";
    const std::string phone_plugin =
        "{\"vendor_setting\":{\"future_option\":[\"a\",2,true]}}\n";
    const std::string desktop_plugin =
        "{\"extension_unknown\":{\"nested\":{\"keep\":\"desktop\"}}}\n";

    write_text(item.local_file_dir() / "characters" / "phone-card.png", phone_card);
    write_text(item.remote_file_dir() / "characters" / "desktop-card.png", desktop_card);
    write_text(item.local_file_dir() / "chats" / "conversation" / "branch-phone.jsonl",
               phone_branch);
    write_text(item.remote_file_dir() / "chats" / "conversation" / "branch-desktop.jsonl",
               desktop_branch);
    write_text(item.local_file_dir() / "plugins" / "extensions" / "phone-plugin" / "settings.json",
               phone_plugin);
    write_text(item.remote_file_dir() / "plugins" / "extensions" / "desktop-plugin" / "settings.json",
               desktop_plugin);

    auto baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    STSYNC_CHECK_EQ(session.plan.summary.pending_decisions, std::size_t{0});
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-material-files",
                                      item.local_root(), item.remote_root());
    STSYNC_CHECK_EQ(plan.count(ExecuteOpKind::kCopy), std::size_t{6});
    const ExecuteOutcome outcome = execute_plan(plan, item.local_space);
    STSYNC_CHECK(outcome.ok);
    record_execution(baseline, outcome, "2026-10-20T00:00:00Z");

    for (const auto& [relative, expected] : std::vector<std::pair<std::string, std::string>>{
             {"characters/phone-card.png", phone_card},
             {"characters/desktop-card.png", desktop_card},
             {"chats/conversation/branch-phone.jsonl", phone_branch},
             {"chats/conversation/branch-desktop.jsonl", desktop_branch},
             {"plugins/extensions/phone-plugin/settings.json", phone_plugin},
             {"plugins/extensions/desktop-plugin/settings.json", desktop_plugin}}) {
        STSYNC_CHECK_EQ(read_text(item.local_file_dir() / relative), expected);
        STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / relative), expected);
    }

    SyncSession repeated = build(item, baseline);
    ExecutePlan repeated_plan = plan_execution(repeated, item.task_stamp + "-material-repeat",
                                               item.local_root(), item.remote_root());
    STSYNC_CHECK_EQ(repeated_plan.count(ExecuteOpKind::kCopy), std::size_t{0});
    STSYNC_CHECK_EQ(repeated_plan.count(ExecuteOpKind::kDelete), std::size_t{0});
    const ExecuteOutcome repeated_outcome = execute_plan(repeated_plan, item.local_space);
    STSYNC_CHECK(repeated_outcome.ok);

    Case settings = make_case("tavern-settings-unknown-fields-conflict");
    const std::string original_settings = "{\"theme\":\"base\",\"future\":{\"seed\":1}}\n";
    const std::string desktop_settings =
        "{\"theme\":\"dark\",\"plugin_unknown\":{\"vendor\":[\"d\",4]}}\n";
    const std::string phone_settings =
        "{\"theme\":\"light\",\"future_extension\":{\"nested\":{\"keep\":true}}}\n";
    write_text(settings.local_file_dir() / "settings.json", desktop_settings);
    write_text(settings.remote_file_dir() / "settings.json", phone_settings);
    const core::Baseline settings_baseline = baseline_with(
        settings.mapping_id(), settings.device_pair(), "settings.json", original_settings);
    SyncSession settings_session = build(settings, settings_baseline);
    const SyncItem* changed_settings = item_for(settings_session, "settings.json");
    STSYNC_CHECK(changed_settings != nullptr);
    if (changed_settings != nullptr) {
        STSYNC_CHECK_EQ(changed_settings->judgement.action, core::SyncAction::kConflictContent);
        STSYNC_CHECK_EQ(changed_settings->judgement.reason_code, std::string("content_conflict"));
        STSYNC_CHECK(changed_settings->judgement.requires_decision);
    }
    STSYNC_CHECK_EQ(settings_session.plan.summary.pending_decisions, std::size_t{1});
    STSYNC_CHECK(decide(settings_session, "settings.json", core::DecisionChoice::kKeepBothRenamed,
                        "settings.desktop.json"));
    const ExecuteOutcome settings_outcome = execute_plan(
        plan_execution(settings_session, settings.task_stamp + "-settings-keep-both",
                       settings.local_root(), settings.remote_root()),
        settings.remote_space);
    STSYNC_CHECK(settings_outcome.ok);
    STSYNC_CHECK_EQ(read_text(settings.remote_file_dir() / "settings.json"), phone_settings);
    STSYNC_CHECK_EQ(read_text(settings.remote_file_dir() / "settings.desktop.json"), desktop_settings);
    STSYNC_CHECK_EQ(read_text(settings.local_file_dir() / "settings.json"), desktop_settings);
}

STSYNC_TEST(p3_pull_writes_into_this_end_and_never_back_into_the_peer) {
    Case item = make_case("pull-direction");
    const std::string peer_content = "peer-only-content";
    write_text(item.remote_file_dir() / "worlds" / "book.json", peer_content);

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    const SyncItem* book = item_for(session, "worlds/book.json");
    STSYNC_CHECK(book != nullptr);
    if (book != nullptr) {
        STSYNC_CHECK_EQ(book->judgement.action, core::SyncAction::kCopyRemoteToLocal);
    }

    ExecutePlan plan = plan_execution(session, item.task_stamp + "-pull-direction",
                                      item.local_root(), item.remote_root());
    STSYNC_CHECK_EQ(plan.ops.size(), std::size_t{1});
    const ExecuteOutcome outcome = execute_plan(plan, item.local_space);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{1});
    // The peer keeps its own file; the content arrives at this end.
    STSYNC_CHECK(read_text(item.remote_file_dir() / "worlds" / "book.json") == peer_content);
    STSYNC_CHECK(read_text(item.local_file_dir() / "worlds" / "book.json") == peer_content);
    // No backup was needed on this end, and none was made on the peer.
    STSYNC_CHECK_EQ(count_files(item.remote_space / ".stsync" / "backup"), std::size_t{0});
}

STSYNC_TEST(p3_same_name_conflict_needs_a_decision_and_can_keep_both) {
    Case item = make_case("same-name");
    write_text(item.local_file_dir() / "cards" / "hero.png", "local-version");
    write_text(item.remote_file_dir() / "cards" / "hero.png", "remote-version");
    STSYNC_CHECK(path_exists(item.local_file_dir() / "cards" / "hero.png"));
    STSYNC_CHECK(path_exists(item.remote_file_dir() / "cards" / "hero.png"));
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "cards" / "hero (2).png"));

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);

    const SyncItem* hero = item_for(session, "cards/hero.png");
    STSYNC_CHECK(hero != nullptr);
    if (hero != nullptr) {
        STSYNC_CHECK_EQ(hero->judgement.action, core::SyncAction::kConflictSameName);
        STSYNC_CHECK(hero->judgement.requires_decision);
        STSYNC_CHECK_EQ(hero->judgement.reason_code, std::string("same_name_added_twice"));
    }
    STSYNC_CHECK_EQ(session.plan.summary.executable, std::size_t{0});
    STSYNC_CHECK_EQ(session.plan.summary.pending_decisions, std::size_t{1});

    const std::string renamed = suggest_renamed_target(session, "cards/hero.png");
    STSYNC_CHECK_EQ(renamed, std::string("cards/hero (2).png"));

    STSYNC_CHECK(decide(session, "cards/hero.png", core::DecisionChoice::kKeepBothRenamed, renamed));
    const SyncItem* decided = item_for(session, "cards/hero.png");
    STSYNC_CHECK(decided != nullptr);
    if (decided != nullptr) {
        STSYNC_CHECK_EQ(decided->entry.decision, core::DecisionChoice::kKeepBothRenamed);
        STSYNC_CHECK_EQ(decided->entry.peer_path, renamed);
        STSYNC_CHECK_EQ(core::effective_action(decided->entry),
                        core::SyncAction::kCopyLocalToRemote);
        STSYNC_CHECK(core::has_flag(decided->entry.protection,
                                    core::ProtectionFlag::kBackupBeforeOverwrite));
    }

    ExecutePlan plan = plan_execution(session, item.task_stamp + "-both", item.local_root(),
                                      item.remote_root());
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{1});
    // The peer keeps its own version under the original name and receives the
    // local version under the name the decision chose.
    STSYNC_CHECK(read_text(item.remote_file_dir() / "cards" / "hero.png") == "remote-version");
    STSYNC_CHECK(read_text(item.remote_file_dir() / "cards" / "hero (2).png") == "local-version");
}

STSYNC_TEST(p3_diverged_chat_is_preserved_as_two_complete_files) {
    Case item = make_case("chat-fork");
    const std::string local_chat = "{\"user_name\":\"QA\"}\n{\"mes\":\"local branch\",\"extra\":{\"keep\":true}}\n";
    const std::string remote_chat = "{\"user_name\":\"QA\"}\n{\"mes\":\"remote branch\",\"extra\":{\"keep\":true}}\n";
    write_text(item.local_file_dir() / "chats" / "alice" / "20261026.jsonl", local_chat);
    write_text(item.remote_file_dir() / "chats" / "alice" / "20261026.jsonl", remote_chat);

    SyncSession session = build(item, empty_baseline(item.mapping_id(), item.device_pair()));
    const std::string fork_path = "chats/alice/20261026 (2).jsonl";
    STSYNC_CHECK(decide(session, "chats/alice/20261026.jsonl",
                        core::DecisionChoice::kKeepBothRenamed, fork_path));
    const ExecuteOutcome outcome = execute_plan(
        plan_execution(session, item.task_stamp + "-fork", item.local_root(), item.remote_root()),
        item.remote_space);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "chats" / "alice" / "20261026.jsonl"),
                    remote_chat);
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / "chats" / "alice" / "20261026 (2).jsonl"),
                    local_chat);
}

STSYNC_TEST(p3_delete_versus_modify_conflict_resolves_by_decision) {
    Case item = make_case("delete-modify");
    const std::string original = "original-content";
    const std::string modified = "modified-content";

    // This end deleted the file, the peer modified it.
    write_text(item.remote_file_dir() / "chats" / "hero.jsonl", modified);
    const core::Baseline baseline =
        baseline_with(item.mapping_id(), item.device_pair(), "chats/hero.jsonl", original);

    SyncSession session = build(item, baseline);
    const SyncItem* hero = item_for(session, "chats/hero.jsonl");
    STSYNC_CHECK(hero != nullptr);
    if (hero != nullptr) {
        STSYNC_CHECK_EQ(hero->judgement.action, core::SyncAction::kConflictDeleteModify);
        STSYNC_CHECK_EQ(hero->judgement.reason_code, std::string("delete_vs_modify"));
        STSYNC_CHECK(hero->judgement.requires_decision);
    }

    // Keep the peer's content: the decision turns into a pull that recreates the
    // file at this end.
    STSYNC_CHECK(decide(session, "chats/hero.jsonl", core::DecisionChoice::kKeepRemote));
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-keep-remote", item.local_root(),
                                      item.remote_root());
    STSYNC_CHECK_EQ(plan.ops.size(), std::size_t{1});
    if (!plan.ops.empty()) {
        STSYNC_CHECK_EQ(plan.ops.front().kind, ExecuteOpKind::kCopy);
        STSYNC_CHECK(plan.ops.front().write_to_source_root);
    }
    const ExecuteOutcome outcome = execute_plan(plan, item.local_space);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{1});
    STSYNC_CHECK(read_text(item.local_file_dir() / "chats" / "hero.jsonl") == modified);
    STSYNC_CHECK(read_text(item.remote_file_dir() / "chats" / "hero.jsonl") == modified);

    // The other direction: keeping the local (deleted) state propagates a delete
    // into the peer's recycle area.
    Case second = make_case("delete-modify-keep-local");
    write_text(second.remote_file_dir() / "chats" / "hero.jsonl", modified);
    const core::Baseline baseline2 =
        baseline_with(second.mapping_id(), second.device_pair(), "chats/hero.jsonl", original);
    SyncSession session2 = build(second, baseline2);
    STSYNC_CHECK(decide(session2, "chats/hero.jsonl", core::DecisionChoice::kKeepLocal));
    ExecutePlan plan2 = plan_execution(session2, second.task_stamp + "-keep-local",
                                       second.local_root(), second.remote_root());
    STSYNC_CHECK_EQ(plan2.ops.size(), std::size_t{1});
    if (!plan2.ops.empty()) {
        STSYNC_CHECK_EQ(plan2.ops.front().kind, ExecuteOpKind::kDelete);
        STSYNC_CHECK(plan2.ops.front().recycle_before_delete);
    }
    const ExecuteOutcome outcome2 = execute_plan(plan2, second.remote_space);
    std::cerr << "[probe] keep-local op write_src="
              << (plan2.ops.empty() ? -1 : static_cast<int>(plan2.ops.front().write_to_source_root))
              << " kind=" << (plan2.ops.empty() ? -1 : static_cast<int>(plan2.ops.front().kind))
              << '\n';
    for (const ExecuteItemResult& result : outcome2.items) {
        std::cerr << "[probe]   keep-local result recycle=" << result.recycle_path
                  << " detail=" << result.detail << '\n';
    }
    STSYNC_CHECK(outcome2.ok);
    STSYNC_CHECK_EQ(outcome2.deleted, std::size_t{1});
    STSYNC_CHECK(!path_exists(second.remote_file_dir() / "chats" / "hero.jsonl"));
    const fs::path recycle = second.remote_space / ".stsync" / "recycle";
    STSYNC_CHECK(path_exists(recycle));
    STSYNC_CHECK_EQ(count_files(recycle), std::size_t{1});
    std::error_code code;
    for (const fs::directory_entry& entry : fs::directory_iterator(recycle, code)) {
        if (entry.is_regular_file()) {
            STSYNC_CHECK(read_text(entry.path()) == modified);
        }
    }}

STSYNC_TEST(p3_single_end_delete_propagates_into_the_recycle_area) {
    Case item = make_case("delete-propagate");
    const std::string original = "confirmed-content";
    write_text(item.remote_file_dir() / "worlds" / "book.json", original);
    const core::Baseline baseline =
        baseline_with(item.mapping_id(), item.device_pair(), "worlds/book.json", original);

    SyncSession session = build(item, baseline);
    STSYNC_CHECK(decide(session, "worlds/book.json", core::DecisionChoice::kKeepLocal));
    const SyncItem* book = item_for(session, "worlds/book.json");
    STSYNC_CHECK(book != nullptr);
    if (book != nullptr) {
        STSYNC_CHECK_EQ(book->judgement.action, core::SyncAction::kPropagateDeleteToRemote);
        STSYNC_CHECK_EQ(book->judgement.reason_code,
                        std::string("local_deleted_remote_unchanged"));
        STSYNC_CHECK(!book->judgement.requires_decision);
        STSYNC_CHECK(core::has_flag(book->entry.protection,
                                   core::ProtectionFlag::kRecycleBeforeDelete));
    }

    ExecutePlan plan = plan_execution(session, item.task_stamp + "-delete", item.local_root(),
                                      item.remote_root());
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK_EQ(outcome.deleted, std::size_t{1});
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "worlds" / "book.json"));

    const fs::path recycle = item.remote_space / ".stsync" / "recycle";
    STSYNC_CHECK_EQ(count_files(recycle), std::size_t{1});
    std::error_code code;
    for (const fs::directory_entry& entry : fs::directory_iterator(recycle, code)) {
        if (entry.is_regular_file()) {
            STSYNC_CHECK(read_text(entry.path()) == original);
        }
    }
}

STSYNC_TEST(p3_overwrite_backs_up_the_previous_content) {
    Case item = make_case("backup");
    const std::string original = "v1";
    const std::string changed = "v2-longer";
    write_text(item.local_file_dir() / "presets" / "main.json", changed);
    write_text(item.remote_file_dir() / "presets" / "main.json", original);
    const core::Baseline baseline =
        baseline_with(item.mapping_id(), item.device_pair(), "presets/main.json", original);

    SyncSession session = build(item, baseline);
    const SyncItem* preset = item_for(session, "presets/main.json");
    STSYNC_CHECK(preset != nullptr);
    if (preset != nullptr) {
        STSYNC_CHECK_EQ(preset->judgement.action, core::SyncAction::kCopyLocalToRemote);
        STSYNC_CHECK(core::has_flag(preset->entry.protection,
                                    core::ProtectionFlag::kBackupBeforeOverwrite));
    }

    ExecutePlan plan = plan_execution(session, item.task_stamp + "-backup", item.local_root(),
                                      item.remote_root());
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{1});
    STSYNC_CHECK(read_text(item.remote_file_dir() / "presets" / "main.json") == changed);
    STSYNC_CHECK_EQ(outcome.items.size(), std::size_t{1});
    if (!outcome.items.empty()) {
        STSYNC_CHECK(!outcome.items.front().backup_path.empty());
        STSYNC_CHECK(read_text(path_from_utf8(outcome.items.front().backup_path)) == original);
        // The backup lives in the sync metadata of the end that was written to,
        // never inside the mapping.
        const std::string backup = outcome.items.front().backup_path;
        STSYNC_CHECK(backup.find(".stsync") != std::string::npos);
    }
}

STSYNC_TEST(p3_preview_change_is_detected_and_blocks_the_old_plan) {
    Case item = make_case("changed");
    write_text(item.local_file_dir() / "cards" / "alice.png", "first-version");

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    STSYNC_CHECK_EQ(session.plan.summary.executable, std::size_t{1});

    // The file changes after the preview was taken.
    write_text(item.local_file_dir() / "cards" / "alice.png", "second-version-longer");
    const std::size_t changed = verify_preview(session, item.local_root(), item.remote_root());
    STSYNC_CHECK_EQ(changed, std::size_t{1});
    const SyncItem* alice = item_for(session, "cards/alice.png");
    STSYNC_CHECK(alice != nullptr);
    if (alice != nullptr) {
        STSYNC_CHECK(alice->changed_since_preview);
        STSYNC_CHECK(!alice->change_detail.empty());
    }

    ExecutePlan plan = plan_execution(session, item.task_stamp + "-changed", item.local_root(),
                                      item.remote_root());
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    std::cerr << "[probe] changed: ops=" << plan.ops.size() << " failed=" << outcome.failed
              << " blocked0=" << (plan.ops.empty() ? -1 : static_cast<int>(plan.ops.front().blocked))
              << " kind0=" << (plan.ops.empty() ? -1 : static_cast<int>(plan.ops.front().kind))
              << " items=" << outcome.items.size() << '\n';
    for (const ExecuteOp& op : plan.ops) {
        std::cerr << "[probe]   op path=" << op.path << " kind=" << to_string(op.kind)
                  << " blocked=" << to_string(op.blocked) << '\n';
    }
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{0});
    STSYNC_CHECK_EQ(outcome.failed, std::size_t{1});
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "cards" / "alice.png"));
}

STSYNC_TEST(p3_source_change_between_preview_and_execution_stops_the_item) {
    Case item = make_case("source-change");
    write_text(item.local_file_dir() / "cards" / "alice.png", "first-version");

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-source", item.local_root(),
                                      item.remote_root());

    // Change the source without re-verifying: the executor must notice through the
    // recorded digest instead of copying unknown bytes.
    write_text(item.local_file_dir() / "cards" / "alice.png", "second-version-longer");
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{0});
    STSYNC_CHECK_EQ(outcome.failed, std::size_t{1});
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "cards" / "alice.png"));
    STSYNC_CHECK(!outcome.items.empty());
    if (!outcome.items.empty()) {
        STSYNC_CHECK_EQ(outcome.items.front().failure, ExecuteFailure::kSourceChanged);
    }
}

STSYNC_TEST(p3_target_change_between_preview_and_execution_is_refused) {
    Case item = make_case("target-change");
    const std::string original = "peer-original";
    write_text(item.local_file_dir() / "presets" / "main.json", "local-new");
    write_text(item.remote_file_dir() / "presets" / "main.json", original);
    const core::Baseline baseline =
        baseline_with(item.mapping_id(), item.device_pair(), "presets/main.json", original);

    SyncSession session = build(item, baseline);
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-target", item.local_root(),
                                      item.remote_root());
    STSYNC_CHECK_EQ(plan.ops.size(), std::size_t{1});

    // The peer writes the same file after the preview: overwriting it would
    // discard that work, so the run must refuse the item.
    write_text(item.remote_file_dir() / "presets" / "main.json", "peer-changed-after-preview");
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{0});
    STSYNC_CHECK_EQ(outcome.failed, std::size_t{1});
    STSYNC_CHECK(!outcome.items.empty());
    if (!outcome.items.empty()) {
        STSYNC_CHECK_EQ(outcome.items.front().failure, ExecuteFailure::kTargetChanged);
    }
    STSYNC_CHECK(read_text(item.remote_file_dir() / "presets" / "main.json") ==
                 "peer-changed-after-preview");
}

STSYNC_TEST(p3_execution_can_be_cancelled_between_files) {
    Case item = make_case("cancel");
    for (int index = 1; index <= 4; ++index) {
        write_text(item.local_file_dir() / "cards" / ("card-" + std::to_string(index) + ".png"),
                   "content-" + std::to_string(index));
    }

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-cancel", item.local_root(),
                                      item.remote_root());

    int visited = 0;
    const ExecuteOutcome outcome = execute_plan(
        plan, item.remote_space, ExecuteOptions{}, {},
        [&visited]() { return ++visited > 2; });

    STSYNC_CHECK(outcome.cancelled);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{2});
    STSYNC_CHECK_EQ(outcome.skipped, std::size_t{2});
    STSYNC_CHECK(path_exists(item.remote_file_dir() / "cards" / "card-1.png"));
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "cards" / "card-4.png"));

    const auto journal = read_tx_journal(tx_journal_path(item.remote_space,
                                                        plan.task_id));
    STSYNC_CHECK(journal.has_value());
    if (journal) {
        STSYNC_CHECK(journal->finished);
        STSYNC_CHECK(journal->cancelled);
        const auto last = last_entry_for(*journal, "cards/card-1.png");
        STSYNC_CHECK(last.has_value());
        if (last) {
            STSYNC_CHECK_EQ(last->phase, TxPhase::kCommitted);
        }
    }
}

STSYNC_TEST(p3_interrupted_transaction_is_recovered_from_its_journal) {
    Case item = make_case("recovery");
    const fs::path state = item.remote_space;
    const std::string task_id = item.task_stamp + "-crash";

    // The recorded shape of a run that stopped after the backup and the staging:
    // the target holds new content, the staged file is new content and nothing
    // was committed. Recovery must put the backup back.
    const fs::path target = item.remote_file_dir() / "presets" / "main.json";
    write_text(target, "new-content");
    const fs::path backup = backup_path_for(tx_backup_root(state, task_id), "presets/main.json");
    write_text(backup, "old-content");
    const fs::path staged = staging_file_path(tx_staging_root(state, task_id), "presets/main.json");
    write_text(staged, "new-content");

    TxHeader header;
    header.task_id = task_id;
    header.mapping_id = item.mapping_id();
    header.device_pair = item.device_pair();
    header.source_root = item.local_root();
    header.target_root = item.remote_root();
    header.created_utc = "2026-10-15T00:00:00Z";

    const fs::path journal = tx_journal_path(state, task_id);
    STSYNC_CHECK(append_tx_header(journal, header));
    TxEntry backed_up;
    backed_up.path = "presets/main.json";
    backed_up.action = "copy";
    backed_up.phase = TxPhase::kBackedUp;
    backed_up.backup_path = path_to_utf8(backup);
    STSYNC_CHECK(append_tx_entry(journal, header, backed_up));
    TxEntry staged_entry;
    staged_entry.path = "presets/main.json";
    staged_entry.action = "copy";
    staged_entry.phase = TxPhase::kStaged;
    staged_entry.staged_path = path_to_utf8(staged);
    STSYNC_CHECK(append_tx_entry(journal, header, staged_entry));

    const RecoveryOutcome recovery = recover_transaction(state, journal);
    STSYNC_CHECK(recovery.consistent);
    STSYNC_CHECK(recovery.finished);
    STSYNC_CHECK_EQ(recovery.items.size(), std::size_t{1});
    STSYNC_CHECK(read_text(target) == "new-content");
    STSYNC_CHECK(!path_exists(staged));

    const auto closed = read_tx_journal(journal);
    STSYNC_CHECK(closed.has_value());
    if (closed) {
        STSYNC_CHECK(closed->finished);
    }
    STSYNC_CHECK(find_unfinished_journals(state).empty());

    // A run that stopped after the backup and before the atomic replacement
    // leaves the target absent; recovery restores the verified backup.
    Case second = make_case("recovery-backup");
    const fs::path state2 = second.remote_space;
    const std::string task_id2 = second.task_stamp + "-crash2";
    const fs::path target2 = second.remote_file_dir() / "presets" / "main.json";
    std::error_code remove_code;
    fs::remove(target2, remove_code);
    STSYNC_CHECK(!remove_code);
    const fs::path backup2 = backup_path_for(tx_backup_root(state2, task_id2), "presets/main.json");
    write_text(backup2, "old-content");

    TxHeader header2;
    header2.task_id = task_id2;
    header2.source_root = second.local_root();
    header2.target_root = second.remote_root();
    const fs::path journal2 = tx_journal_path(state2, task_id2);
    STSYNC_CHECK(append_tx_header(journal2, header2));
    TxEntry only_backup;
    only_backup.path = "presets/main.json";
    only_backup.action = "copy";
    only_backup.phase = TxPhase::kBackedUp;
    only_backup.backup_path = path_to_utf8(backup2);
    STSYNC_CHECK(append_tx_entry(journal2, header2, only_backup));

    const RecoveryOutcome recovery2 = recover_transaction(state2, journal2);
    STSYNC_CHECK(recovery2.consistent);
    STSYNC_CHECK_EQ(recovery2.items.size(), std::size_t{1});
    if (!recovery2.items.empty()) {
        STSYNC_CHECK_EQ(recovery2.items.front().action, RecoveryAction::kRestoredBackup);
    }
    STSYNC_CHECK(read_text(target2) == "old-content");
}

STSYNC_TEST(p3_committed_transaction_is_not_rolled_back_by_recovery) {
    Case item = make_case("recovery-committed");
    const fs::path state = item.remote_space;
    const std::string task_id = item.task_stamp + "-committed";

    const fs::path target = item.remote_file_dir() / "presets" / "main.json";
    write_text(target, "new-content");
    const fs::path backup = backup_path_for(tx_backup_root(state, task_id), "presets/main.json");
    write_text(backup, "old-content");

    TxHeader header;
    header.task_id = task_id;
    header.mapping_id = item.mapping_id();
    header.device_pair = item.device_pair();
    header.source_root = item.local_root();
    header.target_root = item.remote_root();

    const fs::path journal = tx_journal_path(state, task_id);
    STSYNC_CHECK(append_tx_header(journal, header));
    TxEntry entry;
    entry.path = "presets/main.json";
    entry.action = "copy";
    entry.phase = TxPhase::kCommitted;
    entry.backup_path = path_to_utf8(backup);
    STSYNC_CHECK(append_tx_entry(journal, header, entry));

    const RecoveryOutcome recovery = recover_transaction(state, journal);
    STSYNC_CHECK(recovery.consistent);
    STSYNC_CHECK_EQ(recovery.items.size(), std::size_t{1});
    if (!recovery.items.empty()) {
        STSYNC_CHECK_EQ(recovery.items.front().action, RecoveryAction::kCompleted);
    }
    STSYNC_CHECK(read_text(target) == "new-content");
}

STSYNC_TEST(p3_consensus_persists_and_reloads_to_the_same_baseline) {
    Case item = make_case("consensus");
    write_text(item.local_file_dir() / "cards" / "alice.png", "alice-content");

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-consensus", item.local_root(),
                                      item.remote_root());
    const fs::path state = item.remote_space;
    const ExecuteOutcome outcome = execute_plan(plan, state);
    STSYNC_CHECK(outcome.ok);

    core::Baseline advanced = empty_baseline(item.mapping_id(), item.device_pair());
    const AppliedTask applied = record_execution(advanced, outcome, "2026-10-15T00:00:00Z");
    STSYNC_CHECK_EQ(applied.added, std::size_t{1});
    STSYNC_CHECK(advanced.find("cards/alice.png") != nullptr);

    BaselineStore store(item.remote_space);
    std::string error;
    STSYNC_CHECK(store.save(advanced, &error));
    STSYNC_CHECK(store.record(applied, &error));

    const core::Baseline reloaded = store.load(item.mapping_id(), item.device_pair(), &error);
    STSYNC_CHECK_EQ(baseline_stream_fingerprint(reloaded), baseline_stream_fingerprint(advanced));
    STSYNC_CHECK_EQ(reloaded.entries.size(), std::size_t{1});

    // The next preview with the same content is a confirmation, not a copy.
    Manifest local = collect_manifest(item.local_root(), item.mapping_id());
    Manifest remote = collect_manifest(item.remote_root(), item.mapping_id());
    SyncSession next = build_sync_session(item.mapping_id(), item.device_pair(), reloaded, local,
                                          remote, item.remote_root());
    STSYNC_CHECK_EQ(next.plan.summary.confirmations, std::size_t{1});
    STSYNC_CHECK_EQ(next.plan.summary.executable, std::size_t{0});

    const BaselineHistory history = store.history(&error);
    STSYNC_CHECK_EQ(history.applied.size(), std::size_t{1});
    if (!history.applied.empty()) {
        STSYNC_CHECK_EQ(history.applied.front().task_id, plan.task_id);
    }

    // A confirmation whose peer content changed is refused instead of advancing
    // the baseline for content that no longer matches.
    write_text(item.remote_file_dir() / "cards" / "alice.png", "alice-content");
    SyncSession confirm_session = build_sync_session(item.mapping_id(), item.device_pair(),
                                                     reloaded, local, remote, item.remote_root());
    write_text(item.remote_file_dir() / "cards" / "alice.png", "peer-changed");
    ExecutePlan confirm_plan = plan_execution(confirm_session, item.task_stamp + "-confirm",
                                              item.local_root(), item.remote_root());
    const ExecuteOutcome confirm_outcome = execute_plan(confirm_plan, state);
    STSYNC_CHECK_EQ(confirm_outcome.confirmed, std::size_t{0});
    STSYNC_CHECK_EQ(confirm_outcome.failed, std::size_t{1});
}

STSYNC_TEST(p3_staged_digest_mismatch_never_replaces_the_target) {
    Case item = make_case("digest-mismatch");
    const std::string original = "old-content";
    write_text(item.local_file_dir() / "cards" / "alice.png", "real-content");
    write_text(item.remote_file_dir() / "cards" / "alice.png", original);
    const core::Baseline baseline =
        baseline_with(item.mapping_id(), item.device_pair(), "cards/alice.png", original);

    SyncSession session = build(item, baseline);
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-mismatch", item.local_root(),
                                      item.remote_root());
    STSYNC_CHECK_EQ(plan.ops.size(), std::size_t{1});
    if (!plan.ops.empty()) {
        STSYNC_CHECK_EQ(plan.ops.front().kind, ExecuteOpKind::kCopy);
        // The plan claims different bytes than the source has, which is what a
        // corrupted record or a wrong peer report looks like. The executor must
        // notice by reading the source, not by trusting the record.
        plan.ops.front().expected_digest = core::ContentDigest::from_bytes("other").hex;
        plan.ops.front().expected_size = 5;
    }

    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space);
    STSYNC_CHECK_EQ(outcome.copied, std::size_t{0});
    STSYNC_CHECK_EQ(outcome.failed, std::size_t{1});
    STSYNC_CHECK(!outcome.items.empty());
    if (!outcome.items.empty()) {
        STSYNC_CHECK_EQ(outcome.items.front().failure, ExecuteFailure::kSourceChanged);
    }
    STSYNC_CHECK(read_text(item.remote_file_dir() / "cards" / "alice.png") == original);
}

STSYNC_TEST(p3_dry_run_writes_nothing) {
    Case item = make_case("dry-run");
    write_text(item.local_file_dir() / "cards" / "alice.png", "alice-content");

    const core::Baseline baseline = empty_baseline(item.mapping_id(), item.device_pair());
    SyncSession session = build(item, baseline);
    ExecutePlan plan = plan_execution(session, item.task_stamp + "-dry", item.local_root(),
                                      item.remote_root());
    ExecuteOptions options;
    options.dry_run = true;
    const ExecuteOutcome outcome = execute_plan(plan, item.remote_space, options);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK(!path_exists(item.remote_file_dir() / "cards" / "alice.png"));
    STSYNC_CHECK(!path_exists(item.remote_space / ".stsync" / "transactions"));
}

STSYNC_TEST(p3_retention_removes_only_old_finished_artifacts) {
    Case item = make_case("retention");
    const fs::path state = item.remote_space;
    const std::string task_id = item.task_stamp + "-retention";

    TxHeader header;
    header.task_id = task_id;
    header.target_root = item.remote_root();
    const fs::path journal = tx_journal_path(item.remote_space, task_id);
    STSYNC_CHECK(append_tx_header(journal, header));
    STSYNC_CHECK(append_tx_finish(journal, header, false, {}));

    const fs::path backup =
        backup_path_for(tx_backup_root(item.remote_space, task_id), "presets/main.json");
    write_text(backup, "old-content");
    const fs::path recycled = tx_recycle_root(item.remote_space) / "1-1-main.json";
    write_text(recycled, "recycled-content");
    STSYNC_CHECK(path_exists(state));

    // Only the artifacts of a finished task may be removed, and only when they
    // are genuinely older than the policy.
    age_file(backup, 40);
    age_file(recycled, 40);

    RetentionPolicy policy;
    policy.backup_days = 30;
    policy.recycle_days = 30;
    // `apply_retention` takes the material space, like the other transaction
    // entry points, and finds the `.stsync` work root itself.
    const RetentionOutcome outcome = apply_retention(item.remote_space, policy, 0);
    STSYNC_CHECK_EQ(outcome.failure, std::string{});
    STSYNC_CHECK(!path_exists(backup));
    STSYNC_CHECK(!path_exists(recycled));
    STSYNC_CHECK(outcome.backups_removed + outcome.recycle_removed >= std::size_t{1});
    // The journal of the finished task is not a backup and stays in place.
    STSYNC_CHECK(path_exists(journal));

    // A recent artifact is kept even when the limit would allow one more task.
    Case fresh = make_case("retention-fresh");
    const std::string fresh_task = fresh.task_stamp + "-fresh";
    const fs::path fresh_backup =
        backup_path_for(tx_backup_root(fresh.remote_space, fresh_task), "presets/main.json");
    write_text(fresh_backup, "recent");
    RetentionOutcome keep = apply_retention(fresh.remote_space, policy, 0);
    STSYNC_CHECK_EQ(keep.failure, std::string{});
    STSYNC_CHECK(path_exists(fresh_backup));
}

STSYNC_TEST(manifest_exact_entry_limit_ignores_empty_and_excluded_directories) {
    const fs::path root = case_root("exact-entry-limit");
    for (int i = 0; i < 4096; ++i)
        write_text(root / ("included-" + std::to_string(i) + ".txt"), "keep");
    // The breadth-first walk reaches this directory only after all root files,
    // making the regression independent of directory enumeration order.
    fs::create_directories(root / "later" / "empty");
    write_text(root / "later" / "node_modules" / "ignored.txt", "dependency");
    write_text(root / "later" / ".git" / "ignored.txt", "metadata");
    ManifestScanLimits limits;
    limits.max_entries = 4096;
    const Manifest exact = collect_manifest(path_to_utf8(root), "limit", limits);
    STSYNC_CHECK(exact.ok());
    STSYNC_CHECK(!exact.truncated);
    STSYNC_CHECK_EQ(exact.entries.size(), static_cast<std::size_t>(4096));
    write_text(root / "later" / "empty" / "one-more.txt", "overflow");
    const Manifest overflow = collect_manifest(path_to_utf8(root), "limit", limits);
    STSYNC_CHECK(overflow.truncated);
    STSYNC_CHECK(!overflow.ok());
    STSYNC_CHECK_EQ(overflow.entries.size(), static_cast<std::size_t>(4096));
}

STSYNC_TEST(sync_deletion_deferred_preserves_file_and_common_history) {
    Case item = make_case("safe-delete-default");
    const std::string path = "cards/keep.json";
    const std::string content = "preserve-me";
    write_text(item.remote_file_dir() / path, content);
    core::Baseline baseline = baseline_with(item.mapping_id(), item.device_pair(), path, content);
    const auto before = baseline.entries.at(path);
    auto session = build(item, baseline);
    auto plan = plan_execution(session, "defer-delete", item.local_root(), item.remote_root());
    STSYNC_CHECK_EQ(plan.count(ExecuteOpKind::kDelete), std::size_t{0});
    STSYNC_CHECK_EQ(plan.count(ExecuteOpKind::kSkip), std::size_t{1});
    STSYNC_CHECK(decide(session, path, core::DecisionChoice::kKeepLocal));
    plan = plan_execution(session, "approve-delete", item.local_root(), item.remote_root());
    STSYNC_CHECK_EQ(plan.count(ExecuteOpKind::kDelete), std::size_t{1});
    STSYNC_CHECK(decide(session, path, core::DecisionChoice::kSkip));
    plan = plan_execution(session, "defer-again", item.local_root(), item.remote_root());
    const auto outcome = execute_plan(plan, item.local_space);
    STSYNC_CHECK_EQ(outcome.deleted, std::size_t{0});
    STSYNC_CHECK_EQ(outcome.skipped, std::size_t{1});
    STSYNC_CHECK_EQ(read_text(item.remote_file_dir() / path), content);
    record_execution(baseline, outcome, "2026-11-04T00:00:00Z");
    STSYNC_CHECK(baseline.entries.at(path).state == before.state);
    STSYNC_CHECK_EQ(baseline.entries.at(path).revision, before.revision);
    STSYNC_CHECK_EQ(baseline.entries.at(path).content.digest.hex, before.content.digest.hex);
    const auto repeated = build(item, baseline);
    STSYNC_CHECK(repeated.find(path)->judgement.action == core::SyncAction::kPropagateDeleteToRemote);
    STSYNC_CHECK(!core::is_executable(repeated.find(path)->entry));
}

STSYNC_TEST(sync_deletion_recheck_detects_reappearance_and_changed_survivor) {
    Case item = make_case("safe-delete-recheck");
    const std::string path = "cards/recheck.json";
    write_text(item.remote_file_dir() / path, "original");
    const auto baseline = baseline_with(item.mapping_id(), item.device_pair(), path, "original");
    auto session = build(item, baseline);
    STSYNC_CHECK(decide(session, path, core::DecisionChoice::kKeepLocal));
    STSYNC_CHECK_EQ(verify_preview(session, item.local_root(), item.remote_root()), std::size_t{0});
    write_text(item.remote_file_dir() / path, "changed-after-preview");
    STSYNC_CHECK_EQ(verify_preview(session, item.local_root(), item.remote_root()), std::size_t{1});
    auto conflict = build(item, baseline);
    STSYNC_CHECK(decide(conflict, path, core::DecisionChoice::kKeepLocal));
    write_text(item.local_file_dir() / path, "recreated-after-preview");
    STSYNC_CHECK_EQ(verify_preview(conflict, item.local_root(), item.remote_root()), std::size_t{1});
}

STSYNC_TEST(sync_copy_deferred_preserves_additions_edits_and_common_history) {
    for (const bool local_source : {false, true}) {
        for (const bool has_history : {false, true}) {
            Case item = make_case(std::string("copy-defer-") + (local_source ? "local" : "remote") + (has_history ? "-edit" : "-add"));
            const std::string path = "cards/keep.json";
            const auto source = local_source ? item.local_file_dir() : item.remote_file_dir();
            const auto target = local_source ? item.remote_file_dir() : item.local_file_dir();
            write_text(source / path, "new-content");
            if (has_history) write_text(target / path, "original");
            auto baseline = has_history ? baseline_with(item.mapping_id(), item.device_pair(), path, "original")
                                        : empty_baseline(item.mapping_id(), item.device_pair());
            const auto before = baseline_stream_fingerprint(baseline);
            auto session = build(item, baseline);
            STSYNC_CHECK(decide(session, path, core::DecisionChoice::kSkip));
            const auto plan = plan_execution(session, "defer-copy", item.local_root(), item.remote_root());
            STSYNC_CHECK_EQ(plan.count(ExecuteOpKind::kCopy), std::size_t{0});
            STSYNC_CHECK_EQ(plan.count(ExecuteOpKind::kSkip), std::size_t{1});
            const auto outcome = execute_plan(plan, item.local_space);
            record_execution(baseline, outcome, "2026-11-04T00:00:00Z");
            STSYNC_CHECK_EQ(baseline_stream_fingerprint(baseline), before);
            STSYNC_CHECK_EQ(read_text(source / path), std::string("new-content"));
            STSYNC_CHECK_EQ(read_text(target / path), has_history ? std::string("original") : std::string());
            STSYNC_CHECK(decide(session, path, local_source ? core::DecisionChoice::kKeepLocal : core::DecisionChoice::kKeepRemote));
            const auto resumed = plan_execution(session, "resume-copy", item.local_root(), item.remote_root());
            STSYNC_CHECK_EQ(resumed.count(ExecuteOpKind::kCopy), std::size_t{1});
        }
    }
}

}  // namespace stsync::desktop



namespace stsync::desktop {

STSYNC_TEST(manifest_cancel_interrupts_hashing_inside_one_large_file) {
    const auto root = case_root("cancel_mid_hash");
    write_text(root / "large.bin", std::string(8 * 1024 * 1024, 'x'));
    int polls = 0;
    const auto manifest = collect_manifest(path_to_utf8(root), "cancel-hash", {}, {},
        [&] { return ++polls >= 4; });
    STSYNC_CHECK(!manifest.ok());
    STSYNC_CHECK(manifest.entries.empty());
    STSYNC_CHECK(polls >= 4);
}

STSYNC_TEST(manifest_cancel_does_not_finish_a_whole_flat_directory) {
    const auto root = case_root("cancel_flat_directory");
    for (int i = 0; i < 30; ++i) write_text(root / (std::to_string(i) + ".txt"), "fixture");
    bool cancel = false;
    const auto manifest = collect_manifest(path_to_utf8(root), "cancel-flat", {},
        [&](const ManifestScanProgress&) { cancel = true; }, [&] { return cancel; });
    STSYNC_CHECK(!manifest.ok());
    STSYNC_CHECK(manifest.truncated);
    STSYNC_CHECK_EQ(manifest.entries.size(), std::size_t(1));
}

}  // namespace stsync::desktop
