#include "test_support.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "stsync/material/group_bundle.hpp"
#include "stsync/material/paired_account_path.hpp"
#include "stsync/material/paired_inventory.hpp"
#include "stsync/material/settings_merge.hpp"

namespace {

std::string read(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    std::ostringstream contents;
    contents << stream.rdbuf();
    return contents.str();
}

std::filesystem::path make_fixture_root() {
    const std::string utf8 = std::string(STSYNC_FIXTURE_DIR) + "/materials";
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

const std::filesystem::path fixture_root = make_fixture_root();

}  // namespace

STSYNC_TEST(settings_merge_keeps_unknown_fields_and_merges_independent_paths) {
    const auto base = read(fixture_root / "settings" / "baseline.json");
    const auto target = read(fixture_root / "settings" / "target.json");
    const auto incoming = read(fixture_root / "settings" / "incoming.json");
    const auto result = stsync::material::merge_tavern_settings(base, target, incoming);
    STSYNC_CHECK(result.valid);
    STSYNC_CHECK(result.ready);
    STSYNC_CHECK(result.conflicts.empty());
    STSYNC_CHECK(result.merged_json.find("targetOnly") != std::string::npos);
    STSYNC_CHECK(result.merged_json.find("incomingOnly") != std::string::npos);
    STSYNC_CHECK(result.merged_json.find("\"unknown\":{\"future\":[1,2]}") != std::string::npos);
    STSYNC_CHECK(result.merged_json.find("\"theme\":\"light\"") != std::string::npos);
    STSYNC_CHECK(result.merged_json.find("target-secret") != std::string::npos);
    STSYNC_CHECK(result.merged_json.find("incoming-secret") == std::string::npos);
    STSYNC_CHECK(result.merged_json.find("desktop-qa") != std::string::npos);
    STSYNC_CHECK(result.merged_json.find("phone-qa") == std::string::npos);
}

STSYNC_TEST(settings_merge_requires_a_choice_for_same_field_changes) {
    const std::string baseline = R"({"shared":{"voice":"base"}})";
    const std::string target = R"({"shared":{"voice":"desktop"},"keep":true})";
    const std::string incoming = R"({"shared":{"voice":"phone"},"keep":true})";
    const auto pending = stsync::material::merge_tavern_settings(baseline, target, incoming);
    STSYNC_CHECK(pending.valid);
    STSYNC_CHECK(!pending.ready);
    STSYNC_CHECK_EQ(pending.conflicts.size(), 1u);
    STSYNC_CHECK_EQ(pending.conflicts.front().path, "/shared/voice");

    const auto resolved = stsync::material::merge_tavern_settings(baseline, target, incoming,
        {{"/shared/voice", stsync::material::SettingsSide::kIncoming}});
    STSYNC_CHECK(resolved.ready);
    STSYNC_CHECK(resolved.merged_json.find("\"voice\":\"phone\"") != std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("\"keep\":true") != std::string::npos);
}

STSYNC_TEST(settings_merge_preserves_target_credentials_inside_extension_namespaces) {
    const std::string baseline = R"({"extensions":{"sample":{"api_key":"old","enabled":false}}})";
    const std::string target = R"({"extensions":{"sample":{"api_key":"desktop-secret","enabled":false,"local":1}}})";
    const std::string incoming = R"({"extensions":{"sample":{"api_key":"phone-secret","enabled":true,"remote":2}}})";
    const auto pending = stsync::material::merge_tavern_settings(baseline, target, incoming);
    STSYNC_CHECK(!pending.ready);
    STSYNC_CHECK_EQ(pending.conflicts.front().path, "/extensions/sample");

    const auto resolved = stsync::material::merge_tavern_settings(baseline, target, incoming,
        {{"/extensions/sample", stsync::material::SettingsSide::kIncoming}});
    STSYNC_CHECK(resolved.ready);
    STSYNC_CHECK(resolved.merged_json.find("desktop-secret") != std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("phone-secret") == std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("\"enabled\":true") != std::string::npos);

    const auto incoming_only = stsync::material::merge_tavern_settings(
        R"({"extensions":{"sample":{"api_key":"base-secret","enabled":false}}})",
        R"({"extensions":{"sample":{"api_key":"base-secret","enabled":false}}})",
        R"({"extensions":{"sample":{"api_key":"incoming-secret","enabled":true}}})");
    STSYNC_CHECK(incoming_only.ready);
    STSYNC_CHECK(incoming_only.merged_json.find("base-secret") != std::string::npos);
    STSYNC_CHECK(incoming_only.merged_json.find("incoming-secret") == std::string::npos);
}

STSYNC_TEST(settings_merge_keeps_fixed_plugin_fields_and_device_secret) {
    const auto base = read(fixture_root / "plugins" / "settings-baseline.json");
    const auto target = read(fixture_root / "plugins" / "settings-target.json");
    const auto incoming = read(fixture_root / "plugins" / "settings-incoming.json");
    const auto pending = stsync::material::merge_tavern_settings(base, target, incoming);
    STSYNC_CHECK(pending.valid);
    STSYNC_CHECK(!pending.ready);
    STSYNC_CHECK_EQ(pending.conflicts.size(), 1u);
    STSYNC_CHECK_EQ(pending.conflicts.front().path, "/extensions/sample-extension");
    const auto resolved = stsync::material::merge_tavern_settings(base, target, incoming,
        {{"/extensions/sample-extension", stsync::material::SettingsSide::kIncoming}});
    STSYNC_CHECK(resolved.ready);
    STSYNC_CHECK(resolved.merged_json.find("device-secret") != std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("source-secret") == std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("incoming_only") != std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("\"theme\":\"dark\"") != std::string::npos);
    STSYNC_CHECK(resolved.merged_json.find("\"future\":[1,{\"keep\":true}]") != std::string::npos);
}

STSYNC_TEST(fixed_plugin_chat_sample_retains_attached_and_unknown_fields) {
    const auto chat = read(fixture_root / "plugins" / "chat.jsonl");
    STSYNC_CHECK(chat.find("chat_metadata") != std::string::npos);
    STSYNC_CHECK(chat.find("sample-extension") != std::string::npos);
    STSYNC_CHECK(chat.find("unknown_message_field") != std::string::npos);
    STSYNC_CHECK(chat.ends_with('\n'));
}

STSYNC_TEST(settings_merge_rejects_invalid_or_ambiguous_json) {
    const auto malformed = stsync::material::merge_tavern_settings("{}", "{\"x\":1,\"x\":2}", "{}");
    STSYNC_CHECK(!malformed.valid);
    STSYNC_CHECK(!malformed.error.empty());
}

STSYNC_TEST(group_bundle_resolves_members_and_all_group_chats_by_path) {
    const std::string group = read(fixture_root / "group" / "group.json");
    const auto result = stsync::material::plan_group_bundle(
        "groups/g1.json", group,
        {"characters/alice.png", "group chats/c1.jsonl"},
        {"groups/g1.json", "characters/bob.png", "group chats/c2.jsonl"});
    STSYNC_CHECK(result.valid);
    STSYNC_CHECK(result.ready);
    STSYNC_CHECK_EQ(result.staged_paths.size(), 3u);
    STSYNC_CHECK_EQ(result.already_present_paths.size(), 2u);
}

STSYNC_TEST(group_bundle_keeps_missing_member_or_chat_pending) {
    const std::string group = read(fixture_root / "group" / "group.json");
    const auto result = stsync::material::plan_group_bundle(
        "groups/g1.json", group, {"characters/alice.png"}, {"groups/g1.json"});
    STSYNC_CHECK(result.valid);
    STSYNC_CHECK(!result.ready);
    STSYNC_CHECK_EQ(result.unresolved_references.size(), 3u);
}

STSYNC_TEST(group_bundle_uses_staged_updates_for_existing_references) {
    const std::string group =
        R"({"id":"g1","members":["alice.png"],"chat_id":"c1","chats":["c1"]})";
    const auto result = stsync::material::plan_group_bundle(
        "groups/g1.json", group,
        {"characters/alice.png", "group chats/c1.jsonl"},
        {"groups/g1.json", "characters/alice.png", "group chats/c1.jsonl"});
    STSYNC_CHECK(result.ready);
    STSYNC_CHECK_EQ(result.staged_paths.size(), 3u);
    STSYNC_CHECK(result.already_present_paths.empty());
}

STSYNC_TEST(group_bundle_rejects_ambiguous_duplicate_fields) {
    const auto result = stsync::material::plan_group_bundle(
        "groups/g1.json", R"({"id":"g1","members":[],"members":["alice.png"]})",
        {}, {});
    STSYNC_CHECK(!result.valid);
    STSYNC_CHECK(!result.error.empty());
}

STSYNC_TEST(paired_account_path_syncs_secrets_settings_extensions_and_skips_cache) {
    using Route = stsync::material::PairedMaterialRoute;
    const auto secrets = stsync::material::paired_account_path("data/default-user/secrets.json");
    STSYNC_CHECK(secrets.has_value() && secrets->route == Route::kCopy);
    const auto settings = stsync::material::paired_account_path("data/default-user/settings.json");
    STSYNC_CHECK(settings.has_value() && settings->route == Route::kCopy);
    const auto preset = stsync::material::paired_account_path("data/default-user/openai settings/my.json");
    STSYNC_CHECK(preset.has_value() && preset->route == Route::kCopy);
    const auto ext = stsync::material::paired_account_path("data/default-user/extensions/third-party/foo/index.js");
    STSYNC_CHECK(ext.has_value() && ext->route == Route::kCopy);
    const auto theme = stsync::material::paired_account_path("data/default-user/themes/custom.json");
    STSYNC_CHECK(theme.has_value() && theme->route == Route::kCopy);

    for (const char* excluded : {
             "data/default-user/backups/b1.json",
             "data/default-user/vectors/v1.bin",
             "data/default-user/thumbnails/t1.png",
             "data/default-user/_storage/cache.db",
             "data/default-user/extensions/node_modules/pkg/a.js",
             "data/default-user/.hidden/secret.txt",
         }) {
        const auto route = stsync::material::paired_account_path(excluded);
        STSYNC_CHECK(route.has_value() && route->route == Route::kPrivate);
    }
}

STSYNC_TEST(paired_inventory_includes_secrets_and_appearance_skips_cache) {
    using Obs = stsync::material::PairedInventoryObservation;
    const std::vector<Obs> observations = {
        {"default-user/secrets.json", Obs::Kind::kRegular},
        {"default-user/settings.json", Obs::Kind::kRegular},
        {"default-user/themes/dark.json", Obs::Kind::kRegular},
        {"default-user/extensions/my-ext/manifest.json", Obs::Kind::kRegular},
        {"default-user/backups/old.json", Obs::Kind::kRegular},
        {"default-user/thumbnails/a.png", Obs::Kind::kRegular},
        {"default-user/vectors/v.idx", Obs::Kind::kRegular},
        {"default-user/_storage/s.db", Obs::Kind::kRegular},
        {"default-user/.DS_Store", Obs::Kind::kRegular},
    };
    stsync::material::PairedInventoryReaders readers;
    readers.stillCurrent = [] { return true; };
    readers.readContentId = [](const stsync::material::PairedAccountPath& p) {
        return stsync::core::ContentId{
            p.logical.size(), stsync::core::ContentDigest::from_bytes(p.logical), 0};
    };
    readers.readPrivateDocument = [](const stsync::material::PairedAccountPath&) {
        return std::string("{}");
    };
    const auto res = stsync::material::assemble_paired_inventory(true, {"default-user"}, observations, readers);
    STSYNC_CHECK(res.inventory.has_value());
    STSYNC_CHECK_EQ(res.inventory->held, 0u);
    STSYNC_CHECK_EQ(res.inventory->entries.size(), 4u);

    const auto fullRes = stsync::material::assemble_paired_inventory(true, {"default-user"}, observations, readers, true);
    STSYNC_CHECK(fullRes.inventory.has_value());
    STSYNC_CHECK_EQ(fullRes.inventory->held, 0u);
    STSYNC_CHECK_EQ(fullRes.inventory->entries.size(), 9u);
}
