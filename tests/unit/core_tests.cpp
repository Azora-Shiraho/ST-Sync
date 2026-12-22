// Core model tests. The judgement cases are read from the shared fixture file
// so the C++ and the Kotlin side can be checked against the same samples.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "stsync/core/consensus.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/plan.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/sync_mapping.hpp"
#include "stsync/core/sync_scope.hpp"
#include "stsync/core/tavern_layout.hpp"
#include "stsync/core/update_manifest.hpp"
#include "stsync/core/utf8.hpp"
#include "stsync/protocol/json.hpp"
#include "test_support.hpp"

namespace {

using namespace stsync;

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

std::string digest_repeat(char character) {
    return std::string(64, character);
}

core::ContentId content_id(std::uint64_t size, char repeat, std::uint64_t mtime_ns = 0) {
    core::ContentId id;
    id.size_bytes = size;
    id.digest = core::ContentDigest::from_hex(digest_repeat(repeat));
    id.mtime_ns = mtime_ns;
    return id;
}

core::EntrySnapshot present(std::uint64_t size, char repeat) {
    return core::EntrySnapshot::present(content_id(size, repeat));
}

core::EntrySnapshot snapshot_from_json(const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return core::EntrySnapshot::unknown();
    }
    const protocol::JsonValue* state = value.find("state");
    const std::string state_text = state != nullptr && state->is_string()
                                       ? std::string(state->as_string())
                                       : std::string("unknown");
    if (state_text == "present") {
        core::ContentId id;
        const protocol::JsonValue* size = value.find("size");
        id.size_bytes = size == nullptr ? 0 : static_cast<std::uint64_t>(size->as_int());
        const protocol::JsonValue* repeat = value.find("digest_repeat");
        if (repeat != nullptr && repeat->is_string() && repeat->as_string().size() == 1) {
            id.digest = core::ContentDigest::from_hex(digest_repeat(repeat->as_string().front()));
        } else {
            const protocol::JsonValue* digest = value.find("digest");
            if (digest != nullptr && digest->is_string()) {
                std::string text(digest->as_string());
                const std::string prefix = "sha256:";
                if (text.rfind(prefix, 0) == 0) {
                    text = text.substr(prefix.size());
                }
                id.digest = core::ContentDigest::from_hex(std::move(text));
            }
        }
        const protocol::JsonValue* mtime = value.find("mtime_ns");
        id.mtime_ns = mtime == nullptr ? 0 : static_cast<std::uint64_t>(mtime->as_int());
        return core::EntrySnapshot::present(std::move(id));
    }
    if (state_text == "absent" || state_text == "deleted") {
        return core::EntrySnapshot::absent();
    }
    return core::EntrySnapshot::unknown();
}

std::string expect_string(const protocol::JsonValue& value, const char* key) {
    const protocol::JsonValue* found = value.find(key);
    return found != nullptr && found->is_string() ? std::string(found->as_string()) : std::string{};
}

bool expect_bool(const protocol::JsonValue& value, const char* key) {
    const protocol::JsonValue* found = value.find(key);
    return found != nullptr && found->as_bool();
}

std::string fixture_path(const char* relative) {
    // The repository path contains non-ASCII characters, so the UTF-8
    // compile-time value must be converted explicitly on Windows.
    return std::string(STSYNC_FIXTURE_DIR) + "/" + relative;
}

std::filesystem::path fixture_file(const char* relative) {
    const std::string full = fixture_path(relative);
    const std::u8string utf8(full.begin(), full.end());
    return std::filesystem::path(utf8);
}

}  // namespace

STSYNC_TEST(utf8_decodes_and_validates) {
    const std::string chinese = "角色卡";
    STSYNC_CHECK(core::utf8::is_well_formed(chinese));
    STSYNC_CHECK_EQ(core::utf8::count_code_points(chinese), static_cast<std::size_t>(3));

    const std::string emoji = "\xF0\x9F\x98\x80";  // U+1F600
    STSYNC_CHECK(core::utf8::is_well_formed(emoji));
    const auto emoji_points = core::utf8::to_code_points(emoji);
    STSYNC_CHECK_EQ(emoji_points.front(), static_cast<char32_t>(0x1F600));

    STSYNC_CHECK(!core::utf8::is_well_formed("\xC0\xAF"));            // overlong
    STSYNC_CHECK(!core::utf8::is_well_formed("\xED\xA0\x80"));        // surrogate
    STSYNC_CHECK(!core::utf8::is_well_formed("\xE4\xB8"));            // truncated
    STSYNC_CHECK(!core::utf8::is_well_formed("\xFF"));                // invalid start byte
    STSYNC_CHECK(core::utf8::is_control(0x1F));
    STSYNC_CHECK(core::utf8::is_combining_mark(0x0301));
    STSYNC_CHECK(core::utf8::has_non_ascii(chinese));
}

STSYNC_TEST(sha256_matches_reference_vectors) {
    // FIPS 180-4 and NIST sample vectors.
    STSYNC_CHECK_EQ(core::sha256_hex(std::string_view{}),
                    std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    STSYNC_CHECK_EQ(core::sha256_hex(std::string_view("abc")),
                    std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    STSYNC_CHECK_EQ(
        core::sha256_hex(std::string_view("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
        std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));

    const std::string million_a(1000000, 'a');
    STSYNC_CHECK_EQ(core::sha256_hex(million_a),
                    std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));

    // Incremental updates must equal the one-shot digest across block and
    // padding boundaries.
    const std::size_t chunks[] = {1, 7, 64, 65, 1000};
    for (const std::size_t chunk : chunks) {
        core::Sha256 streaming;
        for (std::size_t offset = 0; offset < million_a.size(); offset += chunk) {
            const std::size_t size = std::min(chunk, million_a.size() - offset);
            streaming.update(million_a.data() + offset, size);
        }
        STSYNC_CHECK_EQ(streaming.total_bytes(), static_cast<std::uint64_t>(million_a.size()));
        STSYNC_CHECK_EQ(core::to_lower_hex(streaming.finish()), core::sha256_hex(million_a));
    }

    // Content identities computed from bytes are valid and depend only on bytes.
    const core::ContentDigest abc = core::ContentDigest::from_bytes("abc");
    STSYNC_CHECK(abc.valid());
    STSYNC_CHECK_EQ(abc.hex, core::sha256_hex("abc"));
    STSYNC_CHECK_EQ(abc.qualified(), "sha256:" + core::sha256_hex("abc"));
    STSYNC_CHECK_EQ(core::ContentDigest::from_bytes("abc").hex, abc.hex);
    STSYNC_CHECK(core::ContentDigest::from_bytes("abd").hex != abc.hex);
    STSYNC_CHECK_EQ(core::ContentDigest::from_hex(core::sha256_hex("abc")).hex, abc.hex);
    STSYNC_CHECK(!core::ContentDigest::from_hex("ABC").valid());
}

STSYNC_TEST(content_identity_ignores_mtime) {
    const core::ContentId left = content_id(120, 'a', 1700000000000000001ull);
    const core::ContentId right = content_id(120, 'a', 0);
    STSYNC_CHECK(left.same_content(right));
    STSYNC_CHECK(!content_id(121, 'a').same_content(right));
    STSYNC_CHECK(!content_id(120, 'b').same_content(right));

    STSYNC_CHECK(core::ContentDigest::from_hex(digest_repeat('f')).valid());
    STSYNC_CHECK(!core::ContentDigest::from_hex("ABCDEF").valid());
    STSYNC_CHECK_EQ(core::ContentDigest::from_hex(digest_repeat('f')).qualified().size(),
                    static_cast<std::size_t>(7 + 64));
}

STSYNC_TEST(relative_path_rules_posix_and_windows) {
    const core::PathRules posix = core::PathRules::posix();
    const core::PathRules windows = core::PathRules::windows();

    const core::PathValidation chinese = core::normalize_relative_path("角色卡/爱丽丝.png", posix);
    STSYNC_CHECK(chinese.ok());
    STSYNC_CHECK_EQ(chinese.path.components.size(), static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(chinese.path.leaf(), std::string("爱丽丝.png"));
    STSYNC_CHECK_EQ(chinese.path.parent(), std::string("角色卡"));

    const core::PathValidation backslash = core::normalize_relative_path("卡片\\新.png", windows);
    STSYNC_CHECK(backslash.ok());
    STSYNC_CHECK_EQ(backslash.path.value, std::string("卡片/新.png"));
    STSYNC_CHECK(backslash.path.value.find('\\') == std::string::npos);

    const core::PathValidation literal_backslash =
        core::normalize_relative_path("weird\\name.png", posix);
    STSYNC_CHECK(literal_backslash.ok());
    STSYNC_CHECK(literal_backslash.has_advisory(core::PathIssue::kBackslashLiteral));
}

STSYNC_TEST(relative_path_rejects_unsafe_input) {
    const core::PathRules posix = core::PathRules::posix();
    const core::PathRules windows = core::PathRules::windows();

    STSYNC_CHECK(core::normalize_relative_path("", posix).has_blocking(core::PathIssue::kEmpty));
    STSYNC_CHECK(core::normalize_relative_path("/etc/passwd", posix)
                     .has_blocking(core::PathIssue::kAbsolute));
    STSYNC_CHECK(core::normalize_relative_path("C:/tavern", windows)
                     .has_blocking(core::PathIssue::kDriveLetter));
    STSYNC_CHECK(core::normalize_relative_path("\\\\?\\C:\\tavern", windows)
                     .has_blocking(core::PathIssue::kDevicePathPrefix));
    STSYNC_CHECK(core::normalize_relative_path("a/../b", posix)
                     .has_blocking(core::PathIssue::kTraversal));
    STSYNC_CHECK(core::normalize_relative_path("a//b", posix)
                     .has_blocking(core::PathIssue::kEmptyComponent));
    STSYNC_CHECK(core::normalize_relative_path("a/./b", posix)
                     .has_blocking(core::PathIssue::kCurrentDirectory));
    STSYNC_CHECK(core::normalize_relative_path(std::string("bad\x01name.png"), posix)
                     .has_blocking(core::PathIssue::kControlCharacter));
    STSYNC_CHECK(core::normalize_relative_path(std::string("bad\xFFname.png"), posix)
                     .has_blocking(core::PathIssue::kInvalidUtf8));

    STSYNC_CHECK(core::normalize_relative_path("CON.txt", windows)
                     .has_blocking(core::PathIssue::kReservedName));
    STSYNC_CHECK(core::normalize_relative_path("com1", windows)
                     .has_blocking(core::PathIssue::kReservedName));
    STSYNC_CHECK(core::normalize_relative_path("CON.txt", posix).ok());
    STSYNC_CHECK(core::normalize_relative_path("a<b.png", windows)
                     .has_blocking(core::PathIssue::kInvalidCharacter));
    STSYNC_CHECK(core::normalize_relative_path("trailing.", windows)
                     .has_blocking(core::PathIssue::kTrailingSpaceOrDot));
}

STSYNC_TEST(relative_path_length_and_advisories) {
    const core::PathRules posix = core::PathRules::posix();
    const core::PathRules windows = core::PathRules::windows();

    const std::string long_component(300, 'x');
    STSYNC_CHECK(core::normalize_relative_path(long_component, posix)
                     .has_blocking(core::PathIssue::kComponentTooLong));

    std::string long_path;
    for (int index = 0; index < 400; ++index) {
        long_path += "abcdefghij/";
    }
    STSYNC_CHECK(core::normalize_relative_path(long_path, posix)
                     .has_blocking(core::PathIssue::kPathTooLong));

    const core::PathValidation combining =
        core::normalize_relative_path("cafe\xCC\x81.png", windows);  // e + U+0301
    STSYNC_CHECK(combining.ok());
    STSYNC_CHECK(combining.has_advisory(core::PathIssue::kCombiningSequence));

    const core::PathValidation non_ascii = core::normalize_relative_path("角色卡.png", windows);
    STSYNC_CHECK(non_ascii.ok());
    STSYNC_CHECK(non_ascii.has_advisory(core::PathIssue::kNonAsciiCaseAmbiguity));
}

STSYNC_TEST(case_collision_detection) {
    const core::PathRules posix = core::PathRules::posix();
    const core::PathRules windows = core::PathRules::windows();
    const std::vector<std::string> paths{"Readme.md", "README.md", "角色卡/甲.png"};

    STSYNC_CHECK_EQ(core::detect_case_collisions(paths, posix).size(), static_cast<std::size_t>(0));
    const std::vector<core::CaseCollision> collisions = core::detect_case_collisions(paths, windows);
    STSYNC_CHECK_EQ(collisions.size(), static_cast<std::size_t>(1));
    if (!collisions.empty()) {
        STSYNC_CHECK_EQ(collisions.front().fold_key, std::string("readme.md"));
    }
}

STSYNC_TEST(judgement_matches_shared_fixture_cases) {
    const std::string text = read_text_file(fixture_file("judgement/cases.json"));
    STSYNC_CHECK(!text.empty());
    protocol::JsonError error;
    const std::optional<protocol::JsonValue> parsed = protocol::parse_json(text, &error);
    if (!parsed.has_value()) {
        STSYNC_FAIL("judgement fixture did not parse: " + error.message);
        return;
    }

    const protocol::JsonValue* cases = parsed->find("cases");
    STSYNC_CHECK(cases != nullptr && cases->is_array());
    if (cases == nullptr || !cases->is_array()) {
        return;
    }
    STSYNC_CHECK(cases->as_array().size() >= 10);

    for (const protocol::JsonValue& item : cases->as_array()) {
        const std::string name = expect_string(item, "name");
        core::ItemStates states;
        states.path = expect_string(item, "path");
        const protocol::JsonValue* baseline = item.find("baseline");
        const protocol::JsonValue* local = item.find("local");
        const protocol::JsonValue* remote = item.find("remote");
        STSYNC_CHECK(baseline != nullptr && local != nullptr && remote != nullptr);
        if (baseline == nullptr || local == nullptr || remote == nullptr) {
            return;
        }
        states.baseline = snapshot_from_json(*baseline);
        states.local = snapshot_from_json(*local);
        states.remote = snapshot_from_json(*remote);

        core::JudgeOptions options;
        const protocol::JsonValue* expect = item.find("expect");
        STSYNC_CHECK(expect != nullptr);
        if (expect == nullptr) {
            return;
        }
        const protocol::JsonValue* merge = expect->find("merge_capability");
        options.has_merge_capability = merge != nullptr && merge->as_bool();

        const core::Judgement judgement = core::judge_item(states, options);
        const std::string context = "case '" + name + "'";
        if (core::to_string(judgement.action) != expect_string(*expect, "action")) {
            STSYNC_FAIL(context + ": action " + core::to_string(judgement.action) + " != " +
                        expect_string(*expect, "action"));
        }
        if (core::to_string(judgement.direction) != expect_string(*expect, "direction")) {
            STSYNC_FAIL(context + ": direction " + core::to_string(judgement.direction) + " != " +
                        expect_string(*expect, "direction"));
        }
        if (core::to_string(judgement.local_change) != expect_string(*expect, "local_change")) {
            STSYNC_FAIL(context + ": local_change " + core::to_string(judgement.local_change) +
                        " != " + expect_string(*expect, "local_change"));
        }
        if (core::to_string(judgement.remote_change) != expect_string(*expect, "remote_change")) {
            STSYNC_FAIL(context + ": remote_change " + core::to_string(judgement.remote_change) +
                        " != " + expect_string(*expect, "remote_change"));
        }
        if (judgement.reason_code != expect_string(*expect, "reason")) {
            STSYNC_FAIL(context + ": reason " + judgement.reason_code + " != " +
                        expect_string(*expect, "reason"));
        }
        if (judgement.requires_decision != expect_bool(*expect, "requires_decision")) {
            STSYNC_FAIL(context + ": requires_decision mismatch");
        }
    }
}

STSYNC_TEST(judgement_single_end_delete_needs_trusted_history) {
    core::ItemStates states;
    states.path = "角色卡/甲.png";

    // No history: a missing side is not a proven delete.
    states.local = present(10, 'a');
    const core::Judgement unique = core::judge_item(states);
    STSYNC_CHECK_EQ(std::string(core::to_string(unique.action)),
                    std::string("copy_local_to_remote"));
    STSYNC_CHECK_EQ(std::string(core::to_string(unique.remote_change)), std::string("unknown"));

    // Trusted history with the remote side missing propagates the delete.
    states.baseline = present(10, 'a');
    const core::Judgement deleted = core::judge_item(states);
    STSYNC_CHECK_EQ(std::string(core::to_string(deleted.action)),
                    std::string("propagate_delete_to_local"));
    STSYNC_CHECK_EQ(std::string(core::to_string(deleted.local_change)), std::string("unchanged"));
    STSYNC_CHECK_EQ(std::string(core::to_string(deleted.remote_change)), std::string("deleted"));
    STSYNC_CHECK(!deleted.requires_decision);
}

STSYNC_TEST(plan_builds_protection_and_decisions) {
    std::vector<core::PlanEntry> entries;

    core::PlanEntry copy;
    copy.path = "角色卡/甲.png";
    core::ItemStates copy_states;
    copy_states.path = copy.path;
    copy_states.local = present(10, 'a');
    copy.judgement = core::judge_item(copy_states);
    entries.push_back(copy);

    core::PlanEntry deletion;
    deletion.path = "世界书/乙.json";
    core::ItemStates removal_states;
    removal_states.path = deletion.path;
    removal_states.baseline = present(20, 'b');
    removal_states.local = present(20, 'b');
    deletion.judgement = core::judge_item(removal_states);
    entries.push_back(deletion);

    core::PlanEntry conflict;
    conflict.path = "聊天/丙.jsonl";
    core::ItemStates conflict_states;
    conflict_states.path = conflict.path;
    conflict_states.baseline = present(30, 'c');
    conflict_states.local = present(31, 'd');
    conflict_states.remote = present(32, 'e');
    conflict.judgement = core::judge_item(conflict_states);
    entries.push_back(conflict);

    core::PlanOptions delete_options;
    delete_options.include_deletes = true;
    const core::SyncPlan plan = core::build_plan("mapping-1", entries, delete_options);
    STSYNC_CHECK_EQ(plan.summary.total, static_cast<std::size_t>(3));
    STSYNC_CHECK_EQ(plan.summary.push, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.deletes, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.conflicts, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.pending_decisions, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.summary.executable, static_cast<std::size_t>(2));

    STSYNC_CHECK(core::has_flag(plan.entries[0].protection,
                                core::ProtectionFlag::kBackupBeforeOverwrite));
    STSYNC_CHECK(core::has_flag(plan.entries[0].protection, core::ProtectionFlag::kStageAndVerify));
    STSYNC_CHECK(core::has_flag(plan.entries[1].protection,
                                core::ProtectionFlag::kRecycleBeforeDelete));
    STSYNC_CHECK(!core::is_executable(plan.entries[2]));
    // An unresolved conflict has no chosen action, so it claims no protection.
    STSYNC_CHECK(plan.entries[2].protection == core::ProtectionFlag::kNone);

    core::SyncPlan mutable_plan = plan;
    STSYNC_CHECK(!core::apply_decision(mutable_plan, mutable_plan.entries[0].decision_key,
                                       core::DecisionChoice::kKeepRemote));
    STSYNC_CHECK(core::apply_decision(mutable_plan, mutable_plan.entries[2].decision_key,
                                      core::DecisionChoice::kKeepLocal));
    STSYNC_CHECK_EQ(std::string(core::to_string(core::effective_action(mutable_plan.entries[2]))),
                    std::string("copy_local_to_remote"));
    STSYNC_CHECK(core::is_executable(mutable_plan.entries[2]));
    // The protection follows the resolved action instead of the raw conflict.
    STSYNC_CHECK(core::has_flag(mutable_plan.entries[2].protection,
                                core::ProtectionFlag::kBackupBeforeOverwrite));
    STSYNC_CHECK(core::has_flag(mutable_plan.entries[2].protection,
                                core::ProtectionFlag::kStageAndVerify));
    STSYNC_CHECK_EQ(mutable_plan.summary.pending_decisions, static_cast<std::size_t>(0));

    // A resolved conflict inherits exactly the plan's copy protection.
    core::PlanOptions staging_options;
    staging_options.protection = core::ProtectionFlag::kStageAndVerify;
    staging_options.include_deletes = true;
    core::SyncPlan staged = core::build_plan("mapping-staged", plan.entries, staging_options);
    STSYNC_CHECK(core::apply_decision(staged, staged.entries[2].decision_key,
                                      core::DecisionChoice::kKeepRemote));
    STSYNC_CHECK_EQ(std::string(core::to_string(core::effective_action(staged.entries[2]))),
                    std::string("copy_remote_to_local"));
    STSYNC_CHECK(staged.entries[2].protection == core::ProtectionFlag::kStageAndVerify);
    // A deletion keeps its own protection regardless of the copy options.
    STSYNC_CHECK(staged.entries[1].protection == core::ProtectionFlag::kRecycleBeforeDelete);

    // A skip drops protection entirely.
    core::SyncPlan skipped = plan;
    STSYNC_CHECK(core::apply_decision(skipped, skipped.entries[2].decision_key,
                                      core::DecisionChoice::kSkip));
    STSYNC_CHECK(skipped.entries[2].protection == core::ProtectionFlag::kNone);
    STSYNC_CHECK(!core::is_executable(skipped.entries[2]));
    STSYNC_CHECK_EQ(skipped.summary.skipped, static_cast<std::size_t>(1));
}

STSYNC_TEST(plan_batch_decision_only_touches_selected_conflicts) {
    std::vector<core::PlanEntry> entries;
    for (int index = 0; index < 3; ++index) {
        core::PlanEntry conflict;
        conflict.path = "聊天/分支" + std::to_string(index) + ".jsonl";
        core::ItemStates states;
        states.path = conflict.path;
        states.baseline = present(30, 'c');
        states.local = present(31, 'd');
        states.remote = present(32, 'e');
        conflict.judgement = core::judge_item(states);
        entries.push_back(conflict);
    }
    core::PlanEntry independent;
    independent.path = "角色卡/独有.png";
    core::ItemStates independent_states;
    independent_states.path = independent.path;
    independent_states.local = present(11, 'f');
    independent.judgement = core::judge_item(independent_states);
    entries.push_back(independent);

    core::SyncPlan plan = core::build_plan("mapping-2", entries);
    const std::size_t applied = core::apply_batch_decision(
        plan, {plan.entries[0].decision_key, plan.entries[2].decision_key},
        core::DecisionChoice::kKeepRemote);

    STSYNC_CHECK_EQ(applied, static_cast<std::size_t>(2));
    STSYNC_CHECK(plan.entries[0].decision == core::DecisionChoice::kKeepRemote);
    STSYNC_CHECK(plan.entries[1].decision == core::DecisionChoice::kUnresolved);
    STSYNC_CHECK(plan.entries[2].decision == core::DecisionChoice::kKeepRemote);
    STSYNC_CHECK(plan.entries[3].decision == core::DecisionChoice::kUnresolved);
    STSYNC_CHECK_EQ(std::string(core::to_string(core::effective_action(plan.entries[3]))),
                    std::string("copy_local_to_remote"));
}

STSYNC_TEST(plan_can_skip_deletes) {
    core::PlanEntry deletion;
    deletion.path = "世界书/乙.json";
    core::ItemStates states;
    states.path = deletion.path;
    states.baseline = present(20, 'b');
    states.local = present(20, 'b');
    deletion.judgement = core::judge_item(states);

    core::PlanOptions options;
    options.include_deletes = false;
    const core::SyncPlan plan = core::build_plan("mapping-3", {deletion}, options);
    STSYNC_CHECK_EQ(plan.summary.skipped, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(std::string(core::to_string(core::effective_action(plan.entries[0]))),
                    std::string("none"));
}

STSYNC_TEST(consensus_advances_only_confirmed_items) {
    core::Baseline baseline;
    baseline.mapping_id = "mapping-1";
    baseline.device_pair = "desktop:aaa|android:bbb";

    core::TaskResultSet result;
    result.task_id = "task-1";
    result.mapping_id = "mapping-1";
    result.device_pair = baseline.device_pair;

    core::ItemResult deployed;
    deployed.path = "角色卡/甲.png";
    deployed.outcome = core::VerificationOutcome::kDeployed;
    deployed.result_state = present(10, 'a');
    result.items.push_back(deployed);

    core::ItemResult pending;
    pending.path = "角色卡/乙.png";
    pending.outcome = core::VerificationOutcome::kReceived;
    pending.result_state = present(11, 'b');
    result.items.push_back(pending);

    core::ItemResult unverified;
    unverified.path = "角色卡/丙.png";
    unverified.outcome = core::VerificationOutcome::kDeployed;
    unverified.result_state = core::EntrySnapshot::present(core::ContentId{});
    result.items.push_back(unverified);

    const std::vector<core::ConsensusChange> changes = core::apply_task_result(baseline, result);
    STSYNC_CHECK_EQ(changes.size(), static_cast<std::size_t>(3));
    STSYNC_CHECK(baseline.find("角色卡/甲.png") != nullptr);
    STSYNC_CHECK(baseline.find("角色卡/乙.png") == nullptr);
    STSYNC_CHECK(baseline.find("角色卡/丙.png") == nullptr);
    STSYNC_CHECK_EQ(baseline.revision, static_cast<std::uint64_t>(1));

    // Re-applying the same confirmed content keeps the baseline unchanged.
    const std::vector<core::ConsensusChange> repeat = core::apply_task_result(baseline, result);
    STSYNC_CHECK_EQ(std::string(core::to_string(repeat.front().outcome)),
                    std::string("unchanged"));
    STSYNC_CHECK_EQ(baseline.revision, static_cast<std::uint64_t>(1));

    STSYNC_CHECK(core::snapshot_from_baseline(baseline, "角色卡/甲.png").is_present());
    STSYNC_CHECK(core::snapshot_from_baseline(baseline, "角色卡/乙.png").state ==
                 core::EntryState::kUnknown);
}

STSYNC_TEST(consensus_confirms_deletion_and_rejects_mismatch) {
    core::Baseline baseline;
    baseline.mapping_id = "mapping-1";
    baseline.device_pair = "pair-1";
    baseline.entries["世界书/乙.json"] = core::BaselineEntry{
        core::EntryState::kPresent, content_id(20, 'b'), "task-0", 1};
    baseline.revision = 1;

    core::TaskResultSet deletion;
    deletion.task_id = "task-2";
    deletion.mapping_id = "mapping-1";
    deletion.device_pair = "pair-1";
    core::ItemResult removed;
    removed.path = "世界书/乙.json";
    removed.outcome = core::VerificationOutcome::kDeployed;
    removed.result_state = core::EntrySnapshot::absent();
    deletion.items.push_back(removed);

    const std::vector<core::ConsensusChange> applied = core::apply_task_result(baseline, deletion);
    STSYNC_CHECK_EQ(std::string(core::to_string(applied.front().outcome)), std::string("cleared"));
    STSYNC_CHECK(core::snapshot_from_baseline(baseline, "世界书/乙.json").state ==
                 core::EntryState::kDeleted);

    core::TaskResultSet foreign = deletion;
    foreign.device_pair = "pair-2";
    const std::vector<core::ConsensusChange> rejected = core::apply_task_result(baseline, foreign);
    STSYNC_CHECK_EQ(std::string(core::to_string(rejected.front().outcome)),
                    std::string("rejected"));
    STSYNC_CHECK_EQ(rejected.front().reason, std::string("device_pair_mismatch"));
}

STSYNC_TEST(consensus_verified_requires_opt_in) {
    core::Baseline baseline;
    baseline.mapping_id = "mapping-1";

    core::TaskResultSet result;
    result.task_id = "task-3";
    result.mapping_id = "mapping-1";
    core::ItemResult staged;
    staged.path = "接收暂存/新资料.bin";
    staged.outcome = core::VerificationOutcome::kVerified;
    staged.result_state = present(64, 'd');
    result.items.push_back(staged);

    core::ConsensusOptions strict;
    const std::vector<core::ConsensusChange> strict_changes =
        core::apply_task_result(baseline, result, strict);
    STSYNC_CHECK(baseline.entries.empty());
    STSYNC_CHECK(strict_changes.front().reason.find("not_confirmed") == 0);

    core::ConsensusOptions relaxed;
    relaxed.advance_on_verified = true;
    core::apply_task_result(baseline, result, relaxed);
    STSYNC_CHECK_EQ(baseline.entries.size(), static_cast<std::size_t>(1));
}

namespace {

core::DirectoryObservation observed(const std::string& path,
                                    const std::vector<core::LayoutMarker>& markers,
                                    const std::string& package_name = {},
                                    const std::string& version = {}) {
    core::DirectoryObservation observation;
    observation.relative_path = path;
    observation.markers = markers;
    observation.package_name = package_name;
    observation.version = version;
    return observation;
}

const std::vector<core::LayoutMarker>& tavern_markers() {
    static const std::vector<core::LayoutMarker> markers{core::LayoutMarker::kServerEntry,
                                                         core::LayoutMarker::kOfficialPackage,
                                                         core::LayoutMarker::kPackageManifest,
                                                         core::LayoutMarker::kPublicAssets,
                                                         core::LayoutMarker::kDataRoot,
                                                         core::LayoutMarker::kConfigFile};
    return markers;
}

}  // namespace

STSYNC_TEST(layout_detects_independent_and_renamed_taverns) {
    // The selected directory itself is the tavern, and nothing about the
    // directory name is used: a renamed installation is still detected.
    std::vector<core::DirectoryObservation> observations;
    observations.push_back(observed("", tavern_markers(), "sillytavern", "1.19.0"));
    observations.push_back(observed("data", {core::LayoutMarker::kDataRoot,
                                             core::LayoutMarker::kDefaultUser}));
    observations.push_back(observed("data/default-user", {}));
    observations.push_back(observed("data/第二个用户", {}));
    observations.push_back(observed("node_modules", {core::LayoutMarker::kDependencyTree}));
    observations.push_back(observed(".git", {core::LayoutMarker::kGitWorktree}));

    const core::DetectionResult result = core::detect_tavern_layout(observations);
    STSYNC_CHECK(result.ok());
    STSYNC_CHECK_EQ(result.candidates.size(), static_cast<std::size_t>(1));
    const core::TavernCandidate* candidate = result.primary();
    STSYNC_CHECK(candidate != nullptr);
    if (candidate == nullptr) {
        return;
    }
    STSYNC_CHECK_EQ(candidate->relative_path, std::string());
    STSYNC_CHECK(candidate->kind == core::LayoutKind::kTavernDirect);
    STSYNC_CHECK_EQ(candidate->entry_relative_path, std::string("server.js"));
    STSYNC_CHECK_EQ(candidate->version, std::string("1.19.0"));
    STSYNC_CHECK(candidate->has_data_root);
    STSYNC_CHECK_EQ(candidate->user_directory_count, static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(result.material_space_root, std::string());
    STSYNC_CHECK_EQ(result.skipped_directories, static_cast<std::size_t>(2));
    STSYNC_CHECK(result.launcher_root.empty());

    // A renamed, deeply nested tavern inside a launcher: detection uses markers,
    // not names, so the candidate keeps the real relative path.
    std::vector<core::DirectoryObservation> renamed;
    renamed.push_back(observed("我的资料空间/SillyTavern-Launcher",
                               {core::LayoutMarker::kLauncherScript,
                                core::LayoutMarker::kLauncherWindows}));
    renamed.push_back(observed("我的资料空间/SillyTavern-Launcher/改名后的酒馆/",
                               tavern_markers(), "sillytavern", "1.19.0"));
    const core::DetectionResult renamed_result = core::detect_tavern_layout(renamed);
    STSYNC_CHECK(renamed_result.ok());
    const core::TavernCandidate* nested = renamed_result.primary();
    STSYNC_CHECK(nested != nullptr);
    if (nested == nullptr) {
        return;
    }
    STSYNC_CHECK_EQ(nested->relative_path,
                    std::string("我的资料空间/SillyTavern-Launcher/改名后的酒馆"));
    STSYNC_CHECK(nested->kind == core::LayoutKind::kTavernInLauncher);
    STSYNC_CHECK_EQ(nested->display_name, std::string("改名后的酒馆"));
    STSYNC_CHECK_EQ(nested->entry_relative_path,
                    std::string("我的资料空间/SillyTavern-Launcher/改名后的酒馆/server.js"));
    STSYNC_CHECK_EQ(renamed_result.launcher_root, std::string("我的资料空间/SillyTavern-Launcher"));
    STSYNC_CHECK_EQ(renamed_result.material_space_root, std::string("我的资料空间"));
}

STSYNC_TEST(layout_reports_multiple_instances_and_read_failures) {
    std::vector<core::DirectoryObservation> observations;
    observations.push_back(
        observed("A/ST完整", tavern_markers(), "sillytavern", "1.19.0"));
    observations.push_back(
        observed("A/B/第二个实例", tavern_markers(), "sillytavern", "1.18.0"));
    observations.push_back(observed("A/没有权限", {core::LayoutMarker::kServerEntry}));
    observations.back().readable = false;
    observations.push_back(observed("A/只有清单", {core::LayoutMarker::kPackageManifest,
                                                   core::LayoutMarker::kPublicAssets}));

    const core::DetectionResult result = core::detect_tavern_layout(observations);
    STSYNC_CHECK_EQ(result.candidates.size(), static_cast<std::size_t>(2));
    STSYNC_CHECK(result.has_note(core::DetectionNote::kMultipleCandidates));
    STSYNC_CHECK(result.has_note(core::DetectionNote::kUnreadableDirectory));
    STSYNC_CHECK_EQ(result.material_space_root, std::string("A"));
    STSYNC_CHECK(result.find("A/B/第二个实例") != nullptr);
    STSYNC_CHECK(result.find("A/只有清单") == nullptr);
    // Same confidence keeps a deterministic path order.
    STSYNC_CHECK_EQ(result.candidates.front().relative_path, std::string("A/B/第二个实例"));
    STSYNC_CHECK(result.candidates.front().confidence == result.candidates.back().confidence);

    // Depth and candidate limits are applied in the interface layer.
    core::DetectOptions options;
    options.max_depth = 2;
    const core::DetectionResult limited = core::detect_tavern_layout(observations, options);
    STSYNC_CHECK_EQ(limited.candidates.size(), static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(limited.candidates.front().relative_path, std::string("A/ST完整"));

    core::DetectOptions single;
    single.max_candidates = 1;
    const core::DetectionResult trimmed = core::detect_tavern_layout(observations, single);
    STSYNC_CHECK_EQ(trimmed.candidates.size(), static_cast<std::size_t>(1));
}

STSYNC_TEST(layout_default_exclusions_match_documented_scope) {
    const std::vector<core::ExclusionRule> rules = core::default_exclusion_rules();
    STSYNC_CHECK_EQ(rules.size(), static_cast<std::size_t>(10));

    STSYNC_CHECK(core::is_excluded(".stsync/tasks.db", rules));
    STSYNC_CHECK(core::is_excluded(".stsync", rules));
    STSYNC_CHECK(core::is_excluded("_sync-report/last.json", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/data/default-user/backups/a.json", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/data/default-user/vectors/idx.bin", rules));
    STSYNC_CHECK(core::is_excluded("default-user/vectors/idx.bin", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/data/default-user/thumbnails/bg.jpg", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/data/_storage/tmp", rules));
    STSYNC_CHECK(!core::is_excluded("src/vectors/nomicai-vectors.js", rules));
    STSYNC_CHECK(!core::is_excluded("SillyTavern/src/vectors/nomicai-vectors.js", rules));
    STSYNC_CHECK(!core::is_excluded("public/scripts/extensions/vectors/index.js", rules));
    STSYNC_CHECK(!core::is_excluded("SillyTavern/public/scripts/extensions/vectors/index.js", rules));
    STSYNC_CHECK(!core::is_excluded("SillyTavern/data/default-user/secrets.json", rules));
    STSYNC_CHECK(!core::is_excluded("SillyTavern/data/default-user/extensions/ext/index.js", rules));
    STSYNC_CHECK(!core::is_excluded("SillyTavern/data/default-user/themes/custom.json", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/.git/config", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/node_modules/left-pad/index.js", rules));
    STSYNC_CHECK(core::is_excluded("SillyTavern/__pycache__/x.pyc", rules));
    STSYNC_CHECK(core::is_excluded("资料空间/.cache/tmp", rules));

    STSYNC_CHECK(!core::is_excluded("SillyTavern/data/default-user/settings.json", rules));
    STSYNC_CHECK(!core::is_excluded("SillyTavern/public/index.html", rules));
    STSYNC_CHECK(!core::is_excluded("附加资料/角色卡/爱丽丝.png", rules));
    // A name that only starts like a management directory is not excluded.
    STSYNC_CHECK(!core::is_excluded("资料空间/.github/workflows/ci.yml", rules));
    STSYNC_CHECK(!core::is_excluded("资料空间/gitrepo/readme.md", rules));

    const std::vector<std::string> filtered = core::filter_excluded(
        {"SillyTavern/data/default-user/settings.json", ".stsync/state.json",
         "SillyTavern/node_modules/x.js", "附加资料/世界书/共同.json"},
        rules);
    STSYNC_CHECK_EQ(filtered.size(), static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(filtered.front(), std::string("SillyTavern/data/default-user/settings.json"));
    STSYNC_CHECK_EQ(filtered.back(), std::string("附加资料/世界书/共同.json"));

    // Rules are explainable: every exclusion carries the reason shown in preview.
    STSYNC_CHECK_EQ(std::string(core::to_string(core::ExclusionReason::kGitWorktree)),
                    std::string("git_worktree"));
    STSYNC_CHECK_EQ(std::string(core::to_string(core::ExclusionReason::kDependencyTree)),
                    std::string("dependency_tree"));
}

STSYNC_TEST(scope_tavern_only_classifies_program_and_user_content) {
    core::SyncScope scope;
    scope.kind = core::ScopeKind::kTavernOnly;
    scope.tavern_relative_path = "SillyTavern";

    const std::vector<std::string> paths{"SillyTavern/server.js",
                                         "SillyTavern/public/index.html",
                                         "SillyTavern/data/default-user/settings.json",
                                         "SillyTavern/node_modules/left-pad/index.js",
                                         ".stsync/tasks.db",
                                         "附加资料/角色卡/爱丽丝.png"};
    const core::ScopePlan plan = core::plan_scope(scope, paths);
    STSYNC_CHECK_EQ(plan.entries.size(), paths.size());
    STSYNC_CHECK_EQ(plan.managed_program, static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(plan.user_content, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.excluded, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.outside, static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(plan.included(), static_cast<std::size_t>(3));

    STSYNC_CHECK(plan.entries[0].content == core::ContentClass::kManagedProgram);
    STSYNC_CHECK(plan.entries[0].reason == core::ScopeReason::kTavernSource);
    STSYNC_CHECK(plan.entries[2].content == core::ContentClass::kUserContent);
    STSYNC_CHECK(plan.entries[2].reason == core::ScopeReason::kTavernData);
    STSYNC_CHECK(plan.entries[3].content == core::ContentClass::kExcluded);
    STSYNC_CHECK(plan.entries[3].exclusion == core::ExclusionReason::kDependencyTree);
    STSYNC_CHECK(plan.entries[4].content == core::ContentClass::kOutsideScope);
    STSYNC_CHECK(plan.entries[4].reason == core::ScopeReason::kOutsideSelectedScope);
    STSYNC_CHECK(plan.entries[5].content == core::ContentClass::kOutsideScope);
    STSYNC_CHECK(plan.entries[5].reason == core::ScopeReason::kOutsideSelectedScope);

    // Sync management content lies outside a tavern-only scope. It is selected
    // and excluded by rule only when the whole material space is synchronized.
    core::SyncScope whole;
    whole.kind = core::ScopeKind::kWholeMaterialSpace;
    const core::ScopePlan whole_plan = core::plan_scope(whole, paths);
    STSYNC_CHECK(whole_plan.entries[4].content == core::ContentClass::kExcluded);
    STSYNC_CHECK(whole_plan.entries[4].exclusion == core::ExclusionReason::kSyncMetadata);
    STSYNC_CHECK_EQ(std::string(core::to_string(plan.entries[0].content)),
                    std::string("managed_program"));
    STSYNC_CHECK_EQ(std::string(core::to_string(core::ScopeKind::kTavernOnly)),
                    std::string("tavern_only"));
}

STSYNC_TEST(scope_extras_whole_space_and_extra_exclusions) {
    core::SyncScope scope;
    scope.kind = core::ScopeKind::kTavernWithExtras;
    scope.tavern_relative_path = "SillyTavern-Launcher/SillyTavern";
    scope.extras = {"附加资料/角色卡", "附加资料/世界书"};
    scope.exclusions = {"附加资料/角色卡/私有"};

    const std::vector<std::string> paths{"SillyTavern-Launcher/SillyTavern/server.js",
                                         "SillyTavern-Launcher/SillyTavern/data/次要用户/设置.json",
                                         "附加资料/角色卡/爱丽丝.png",
                                         "附加资料/角色卡/私有/草稿.png",
                                         "附加资料/预设/默认.json",
                                         "SillyTavern-Launcher/launcher.sh"};
    const core::ScopePlan plan = core::plan_scope(scope, paths);
    STSYNC_CHECK_EQ(plan.managed_program, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.user_content, static_cast<std::size_t>(2));
    STSYNC_CHECK_EQ(plan.excluded, static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(plan.outside, static_cast<std::size_t>(2));
    STSYNC_CHECK(plan.entries[3].content == core::ContentClass::kExcluded);
    STSYNC_CHECK(plan.entries[3].reason == core::ScopeReason::kExtraExclusion);
    STSYNC_CHECK(plan.entries[2].reason == core::ScopeReason::kExtraMaterial);
    STSYNC_CHECK(plan.entries[4].content == core::ContentClass::kOutsideScope);

    // Native separators and a trailing separator describe the same location.
    core::SyncScope native = scope;
    native.tavern_relative_path = "SillyTavern-Launcher\\SillyTavern\\";
    native.extras = {"附加资料\\角色卡"};
    native.exclusions.clear();
    const core::ScopePlan native_plan = core::plan_scope(native, paths);
    STSYNC_CHECK_EQ(native_plan.managed_program, plan.managed_program);
    STSYNC_CHECK_EQ(native_plan.user_content, static_cast<std::size_t>(3));
    STSYNC_CHECK_EQ(native_plan.excluded, static_cast<std::size_t>(0));
    STSYNC_CHECK_EQ(native_plan.outside, static_cast<std::size_t>(2));

    core::SyncScope whole;
    whole.kind = core::ScopeKind::kWholeMaterialSpace;
    const core::ScopePlan whole_plan = core::plan_scope(whole, paths);
    STSYNC_CHECK_EQ(whole_plan.outside, static_cast<std::size_t>(0));
    STSYNC_CHECK_EQ(whole_plan.excluded, static_cast<std::size_t>(0));
    STSYNC_CHECK_EQ(whole_plan.included(), paths.size());
    // Without a tavern path the data root is the conventional one, so the user
    // directory and the extras are classified as user content.
    STSYNC_CHECK(whole_plan.entries[1].content == core::ContentClass::kUserContent);
    STSYNC_CHECK(whole_plan.entries[2].content == core::ContentClass::kUserContent);
    STSYNC_CHECK_EQ(std::string(core::to_string(core::ContentClass::kOutsideScope)),
                    std::string("outside_scope"));
}

STSYNC_TEST(mapping_accepts_separate_ranges_and_reports_overlap) {
    // The documented high-level layout: the tavern directory and an extra
    // material directory map to different target locations and never overlap.
    std::vector<core::MappingRange> mappings;
    core::MappingRange tavern;
    tavern.mapping_id = "mapping-tavern";
    tavern.source_relative = "SillyTavern-Launcher/SillyTavern";
    tavern.target_relative = "本机酒馆";
    mappings.push_back(tavern);

    core::MappingRange cards;
    cards.mapping_id = "mapping-cards";
    cards.source_relative = "附加资料/角色卡";
    cards.target_relative = "资料/角色卡";
    mappings.push_back(cards);

    const core::MappingValidation separate = core::validate_mappings(mappings);
    STSYNC_CHECK(separate.ok());
    STSYNC_CHECK(separate.blocking.empty());
    STSYNC_CHECK(separate.advisories.empty());
    STSYNC_CHECK(!core::ranges_overlap("附加资料/角色卡", "附加资料/世界书"));
    STSYNC_CHECK(core::ranges_overlap("附加资料", "附加资料/角色卡"));
    STSYNC_CHECK(core::ranges_overlap("资料空间", "资料空间"));

    // A nested range has to be excluded from the parent range on both sides,
    // because the same actual files must be managed by exactly one mapping.
    std::vector<core::MappingRange> nested;
    core::MappingRange whole;
    whole.mapping_id = "mapping-space";
    nested.push_back(whole);
    core::MappingRange inside;
    inside.mapping_id = "mapping-cards";
    inside.source_relative = "附加资料/角色卡";
    inside.target_relative = "资料/角色卡";
    nested.push_back(inside);

    const core::MappingValidation unresolved = core::validate_mappings(nested);
    STSYNC_CHECK(!unresolved.ok());
    STSYNC_CHECK_EQ(unresolved.blocking.size(), static_cast<std::size_t>(2));
    STSYNC_CHECK(unresolved.blocking[0].kind == core::MappingIssueKind::kSourceNestedNotExcluded);
    STSYNC_CHECK_EQ(unresolved.blocking[0].mapping_id, std::string("mapping-space"));
    STSYNC_CHECK_EQ(unresolved.blocking[0].related_mapping_id, std::string("mapping-cards"));
    STSYNC_CHECK_EQ(unresolved.blocking[0].path, std::string("附加资料/角色卡"));
    STSYNC_CHECK(unresolved.blocking[1].kind == core::MappingIssueKind::kTargetNestedNotExcluded);
    STSYNC_CHECK_EQ(std::string(core::to_string(unresolved.blocking[0].kind)),
                    std::string("source_nested_not_excluded"));

    std::vector<core::MappingRange> excluded = nested;
    excluded[0].excluded_source = {"附加资料/角色卡"};
    excluded[0].excluded_target = {"资料/角色卡"};
    const core::MappingValidation resolved = core::validate_mappings(excluded);
    STSYNC_CHECK(resolved.ok());

    // An exclusion written inside the parent range is accepted as well.
    std::vector<core::MappingRange> launcher;
    core::MappingRange launcher_parent;
    launcher_parent.mapping_id = "mapping-launcher";
    launcher_parent.source_relative = "SillyTavern-Launcher";
    launcher_parent.target_relative = "主机";
    launcher_parent.excluded_source = {"SillyTavern"};
    launcher_parent.excluded_target = {"酒馆"};
    launcher.push_back(launcher_parent);
    core::MappingRange launcher_tavern;
    launcher_tavern.mapping_id = "mapping-tavern";
    launcher_tavern.source_relative = "SillyTavern-Launcher/SillyTavern";
    launcher_tavern.target_relative = "主机/酒馆";
    launcher.push_back(launcher_tavern);
    STSYNC_CHECK(core::validate_mappings(launcher).ok());
}

STSYNC_TEST(mapping_reports_identity_target_and_case_problems) {
    const auto count_kind = [](const std::vector<core::MappingIssue>& issues,
                               core::MappingIssueKind kind) {
        return static_cast<std::size_t>(
            std::count_if(issues.begin(), issues.end(),
                          [kind](const core::MappingIssue& issue) { return issue.kind == kind; }));
    };
    const auto find_kind = [](const std::vector<core::MappingIssue>& issues,
                              core::MappingIssueKind kind) -> const core::MappingIssue* {
        for (const core::MappingIssue& issue : issues) {
            if (issue.kind == kind) {
                return &issue;
            }
        }
        return nullptr;
    };

    std::vector<core::MappingRange> mappings;
    core::MappingRange first;
    first.mapping_id = "mapping-a";
    first.source_relative = "资料/角色卡";
    first.target_relative = "本机/角色卡";
    mappings.push_back(first);

    core::MappingRange duplicate_identity;
    duplicate_identity.mapping_id = "mapping-a";
    duplicate_identity.source_relative = "资料/世界书";
    duplicate_identity.target_relative = "本机/世界书";
    mappings.push_back(duplicate_identity);

    core::MappingRange empty_identity;
    empty_identity.source_relative = "资料/预设";
    empty_identity.target_relative = "本机/预设";
    mappings.push_back(empty_identity);

    core::MappingRange colliding;
    colliding.mapping_id = "mapping-b";
    colliding.source_relative = "资料/预设";
    colliding.target_relative = "本机/角色卡";
    mappings.push_back(colliding);

    const core::MappingValidation validation = core::validate_mappings(mappings);
    STSYNC_CHECK(!validation.ok());
    STSYNC_CHECK_EQ(validation.blocking.size(), static_cast<std::size_t>(4));
    STSYNC_CHECK_EQ(count_kind(validation.blocking, core::MappingIssueKind::kDuplicateMappingId),
                    static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(count_kind(validation.blocking, core::MappingIssueKind::kEmptyMappingId),
                    static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(count_kind(validation.blocking, core::MappingIssueKind::kTargetCollision),
                    static_cast<std::size_t>(1));
    STSYNC_CHECK_EQ(count_kind(validation.blocking, core::MappingIssueKind::kDuplicateSourceRange),
                    static_cast<std::size_t>(1));

    const core::MappingIssue* identity =
        find_kind(validation.blocking, core::MappingIssueKind::kDuplicateMappingId);
    STSYNC_CHECK(identity != nullptr);
    const core::MappingIssue* collision =
        find_kind(validation.blocking, core::MappingIssueKind::kTargetCollision);
    STSYNC_CHECK(collision != nullptr);
    if (identity != nullptr && collision != nullptr) {
        STSYNC_CHECK_EQ(identity->mapping_id, std::string("mapping-a"));
        STSYNC_CHECK_EQ(identity->related_mapping_id, std::string("mapping-a"));
        STSYNC_CHECK_EQ(collision->path, std::string("本机/角色卡"));
        STSYNC_CHECK_EQ(collision->mapping_id, std::string("mapping-b"));
        STSYNC_CHECK_EQ(collision->related_mapping_id, std::string("mapping-a"));
    }
    STSYNC_CHECK_EQ(std::string(core::to_string(core::MappingIssueKind::kTargetCollision)),
                    std::string("target_collision"));

    // Duplicate source ranges and invalid roots are reported separately, and the
    // reason of the first blocking path issue is carried into the detail.
    std::vector<core::MappingRange> bad;
    core::MappingRange left;
    left.mapping_id = "left";
    left.source_relative = "资料/角色卡";
    left.target_relative = "本机/角色卡";
    bad.push_back(left);
    core::MappingRange right;
    right.mapping_id = "right";
    right.source_relative = "资料/角色卡";
    right.target_relative = "另一处/角色卡";
    bad.push_back(right);
    core::MappingRange absolute;
    absolute.mapping_id = "absolute";
    absolute.source_relative = "/绝对/路径";
    absolute.target_relative = "本机/绝对";
    bad.push_back(absolute);
    core::MappingRange traversal;
    traversal.mapping_id = "traversal";
    traversal.source_relative = "资料/其他";
    traversal.target_relative = "../越界";
    bad.push_back(traversal);

    const core::MappingValidation bad_validation = core::validate_mappings(bad);
    STSYNC_CHECK(!bad_validation.ok());
    STSYNC_CHECK_EQ(bad_validation.blocking.size(), static_cast<std::size_t>(3));
    const core::MappingIssue* duplicate_range =
        find_kind(bad_validation.blocking, core::MappingIssueKind::kDuplicateSourceRange);
    const core::MappingIssue* invalid_source =
        find_kind(bad_validation.blocking, core::MappingIssueKind::kInvalidSource);
    const core::MappingIssue* invalid_target =
        find_kind(bad_validation.blocking, core::MappingIssueKind::kInvalidTarget);
    STSYNC_CHECK(duplicate_range != nullptr);
    STSYNC_CHECK(invalid_source != nullptr);
    STSYNC_CHECK(invalid_target != nullptr);
    if (invalid_source != nullptr && invalid_target != nullptr && duplicate_range != nullptr) {
        STSYNC_CHECK_EQ(invalid_source->detail, std::string("absolute"));
        STSYNC_CHECK_EQ(invalid_source->mapping_id, std::string("absolute"));
        STSYNC_CHECK_EQ(invalid_target->detail, std::string("traversal"));
        STSYNC_CHECK_EQ(invalid_target->path, std::string("../越界"));
        STSYNC_CHECK_EQ(duplicate_range->related_mapping_id, std::string("left"));
    }

    // A disabled relation takes part in identity checks only: a prepared relation
    // does not collide before it is enabled, while an invalid root is a
    // configuration error either way.
    std::vector<core::MappingRange> disabled = bad;
    disabled[1].enabled = false;
    const core::MappingValidation disabled_validation = core::validate_mappings(disabled);
    STSYNC_CHECK(!disabled_validation.ok());
    STSYNC_CHECK_EQ(count_kind(disabled_validation.blocking,
                               core::MappingIssueKind::kDuplicateSourceRange),
                    static_cast<std::size_t>(0));
    STSYNC_CHECK_EQ(disabled_validation.blocking.size(), static_cast<std::size_t>(2));

    std::vector<core::MappingRange> clean;
    clean.push_back(left);
    core::MappingRange second_source;
    second_source.mapping_id = "second";
    second_source.source_relative = "资料/角色卡";
    second_source.target_relative = "另一处/角色卡";
    clean.push_back(second_source);
    STSYNC_CHECK(!core::validate_mappings(clean).ok());
    clean[1].enabled = false;
    STSYNC_CHECK(core::validate_mappings(clean).ok());

    // On a target that folds case, two roots differing only by case stay an
    // advisory for the compatibility preview.
    core::PathRules folding;
    folding.case_sensitive = false;
    std::vector<core::MappingRange> case_pair;
    core::MappingRange upper;
    upper.mapping_id = "upper";
    upper.source_relative = "资料/角色卡";
    upper.target_relative = "本机/Characters";
    case_pair.push_back(upper);
    core::MappingRange lower;
    lower.mapping_id = "lower";
    lower.source_relative = "资料/世界书";
    lower.target_relative = "本机/characters";
    case_pair.push_back(lower);

    const core::MappingValidation case_validation = core::validate_mappings(case_pair, folding);
    STSYNC_CHECK(case_validation.ok());
    STSYNC_CHECK_EQ(case_validation.advisories.size(), static_cast<std::size_t>(1));
    STSYNC_CHECK(case_validation.advisories[0].kind ==
                 core::MappingIssueKind::kTargetCaseCollision);
    STSYNC_CHECK_EQ(case_validation.advisories[0].detail, std::string("本机/Characters"));
    STSYNC_CHECK_EQ(std::string(core::to_string(core::MappingIssueKind::kTargetCaseCollision)),
                    std::string("target_case_collision"));
}
STSYNC_TEST(plan_deletion_defaults_to_skip_and_can_be_approved_then_deferred) {
    core::PlanEntry deletion;
    deletion.path = "saved.json";
    core::ItemStates states;
    states.path = deletion.path;
    states.baseline = present(20, 'b');
    states.remote = present(20, 'b');
    deletion.judgement = core::judge_item(states);
    auto plan = core::build_plan("safe-delete", {deletion});
    const auto key = plan.entries.front().decision_key;
    STSYNC_CHECK_EQ(plan.summary.skipped, std::size_t{1});
    STSYNC_CHECK_EQ(plan.summary.deletes, std::size_t{0});
    STSYNC_CHECK(!core::is_executable(plan.entries.front()));
    STSYNC_CHECK(!core::apply_decision(plan, key, core::DecisionChoice::kKeepRemote));
    STSYNC_CHECK(!core::apply_decision(plan, key, core::DecisionChoice::kUnresolved));
    STSYNC_CHECK(core::apply_decision(plan, key, core::DecisionChoice::kKeepLocal));
    STSYNC_CHECK_EQ(plan.summary.deletes, std::size_t{1});
    STSYNC_CHECK(core::has_flag(plan.entries.front().protection, core::ProtectionFlag::kRecycleBeforeDelete));
    STSYNC_CHECK(core::apply_decision(plan, key, core::DecisionChoice::kSkip));
    STSYNC_CHECK_EQ(plan.summary.deletes, std::size_t{0});
    STSYNC_CHECK(!core::is_executable(plan.entries.front()));
}

STSYNC_TEST(plan_copy_can_be_deferred_and_resumed_without_reversing_direction) {
    for (const auto action : {core::SyncAction::kCopyLocalToRemote, core::SyncAction::kCopyRemoteToLocal}) {
        core::PlanEntry copy;
        copy.path = "copy.json";
        copy.judgement.action = action;
        auto plan = core::build_plan("copy-defer", {copy});
        const auto key = plan.entries.front().decision_key;
        const auto resume = action == core::SyncAction::kCopyLocalToRemote
            ? core::DecisionChoice::kKeepLocal : core::DecisionChoice::kKeepRemote;
        const auto reverse = action == core::SyncAction::kCopyLocalToRemote
            ? core::DecisionChoice::kKeepRemote : core::DecisionChoice::kKeepLocal;
        STSYNC_CHECK(!core::apply_decision(plan, key, reverse));
        STSYNC_CHECK(core::apply_decision(plan, key, core::DecisionChoice::kSkip));
        STSYNC_CHECK(!core::is_executable(plan.entries.front()));
        STSYNC_CHECK(core::apply_decision(plan, key, resume));
        STSYNC_CHECK(core::effective_action(plan.entries.front()) == action);
        STSYNC_CHECK(core::is_executable(plan.entries.front()));
    }
}

STSYNC_TEST(plan_delete_modify_cannot_keep_two_nonexistent_copies) {
    for (const bool local_deleted : {false, true}) {
        core::PlanEntry conflict;
        conflict.path = "conflict.json";
        core::ItemStates states;
        states.path = conflict.path;
        states.baseline = present(10, 'a');
        if (local_deleted) states.remote = present(11, 'b');
        else states.local = present(11, 'b');
        conflict.judgement = core::judge_item(states);
        auto plan = core::build_plan("no-two-copies", {conflict});
        STSYNC_CHECK(!core::apply_decision(plan, plan.entries.front().decision_key,
            core::DecisionChoice::kKeepBothRenamed, "copy.json"));
        // Fail closed for an obsolete or malformed saved decision too.
        plan.entries.front().decision = core::DecisionChoice::kKeepBothRenamed;
        STSYNC_CHECK(!core::is_executable(plan.entries.front()));
        STSYNC_CHECK(core::effective_action(plan.entries.front()) == core::SyncAction::kNone);
    }
}

STSYNC_TEST(update_manifest_verifies_rfc8032_ed25519_vector) {
    // RFC 8032 Section 7.1 TEST 1 (empty message)
    const std::array<std::uint8_t, 32> pubkey = {
        0xD7, 0x5A, 0x98, 0x01, 0x82, 0xB1, 0x0A, 0xB7,
        0xD5, 0x4B, 0xFE, 0xD3, 0xC9, 0x64, 0x07, 0x3A,
        0x0E, 0xE1, 0x72, 0xF3, 0xDA, 0xA6, 0x23, 0x25,
        0xAF, 0x02, 0x1A, 0x68, 0xF7, 0x07, 0x51, 0x1A,
    };
    // Base64 of RFC 8032 Test 1 64-byte signature:
    // e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155
    // 5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b
    const std::string valid_sig_b64 =
        "5VZDA" "MNg" "rHKQhuLMgG6CioSHfx645dl02HPgZSJJAVVfuIIVkKM7rMYeOXAc+bRr0lv18FlbviRlUUF"
        "DjnoQCw==";
    STSYNC_CHECK(core::verify_ed25519_base64("", valid_sig_b64, pubkey));
    STSYNC_CHECK(core::verify_ed25519_base64("", "  " + valid_sig_b64 + "\r\n", pubkey));
    // Tampered message must fail
    STSYNC_CHECK(!core::verify_ed25519_base64("x", valid_sig_b64, pubkey));
    // Tampered signature must fail
    std::string bad_sig = valid_sig_b64;
    bad_sig[0] = (bad_sig[0] == '5') ? '6' : '5';
    STSYNC_CHECK(!core::verify_ed25519_base64("", bad_sig, pubkey));
    // Malformed / wrong-length Base64 must fail closed
    STSYNC_CHECK(!core::verify_ed25519_base64("", "not-base64!!!", pubkey));
    STSYNC_CHECK(!core::verify_ed25519_base64("", "AAAA", pubkey));
}

STSYNC_TEST(update_manifest_parses_and_orders_versions) {
    const auto v_alpha = core::parse_version("0.4.0-alpha.20261207");
    const auto v_beta1 = core::parse_version("v0.4.0-beta.20261210");
    const auto v_beta2 = core::parse_version("0.4.0-beta.20261210.2");
    const auto v_rc = core::parse_version("0.4.0-rc.20261210");
    const auto v_rel = core::parse_version("0.4.0");
    const auto v_next_beta = core::parse_version("0.4.1-beta.20261211");
    const auto v_next_rel = core::parse_version("0.4.1");

    STSYNC_CHECK(v_alpha.has_value());
    STSYNC_CHECK(v_beta1.has_value());
    STSYNC_CHECK(v_beta2.has_value());
    STSYNC_CHECK(v_rc.has_value());
    STSYNC_CHECK(v_rel.has_value());
    STSYNC_CHECK(v_next_beta.has_value());
    STSYNC_CHECK(v_next_rel.has_value());

    STSYNC_CHECK(core::is_update_available("0.4.0-alpha.20261207", "0.4.0-beta.20261210"));
    STSYNC_CHECK(core::is_update_available("0.4.0-beta.20261210", "0.4.0-beta.20261210.2"));
    STSYNC_CHECK(core::is_update_available("0.4.0-beta.20261210.2", "0.4.0-rc.20261210"));
    STSYNC_CHECK(core::is_update_available("0.4.0-rc.20261210", "0.4.0"));
    STSYNC_CHECK(core::is_update_available("0.4.0", "0.4.1-beta.20261211"));
    STSYNC_CHECK(core::is_update_available("0.4.1-beta.20261211", "0.4.1"));

    STSYNC_CHECK(!core::is_update_available("0.4.0", "0.4.0"));
    STSYNC_CHECK(!core::is_update_available("0.4.0", "0.4.0-beta.20261210"));
    STSYNC_CHECK(!core::is_update_available("0.4.0", "bad-version"));
    STSYNC_CHECK(!core::parse_version("").has_value());
    STSYNC_CHECK(!core::parse_version("0.4").has_value());
    STSYNC_CHECK(!core::parse_version("0.4.0-unknown.20261210").has_value());
}
