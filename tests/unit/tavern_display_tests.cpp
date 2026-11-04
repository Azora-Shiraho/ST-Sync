#include "engine/tavern_content.hpp"
#include "test_support.hpp"

using namespace stsync::desktop;

STSYNC_TEST(display_preserves_names_and_does_not_claim_character_identity) {
    const auto card = describe_tavern_file("Tavern/data/default-user/characters/爱丽丝🌙.png");
    STSYNC_CHECK_EQ(card.group, TavernDisplayGroup::kCharacters);
    STSYNC_CHECK_EQ(card.name, std::string("爱丽丝🌙.png"));
    STSYNC_CHECK(card.explanation.find("未确认") != std::string::npos);
    const auto chat = describe_tavern_file("chats/ALICE/晚间.jsonl");
    STSYNC_CHECK_EQ(chat.group, TavernDisplayGroup::kChats);
    STSYNC_CHECK_EQ(chat.name, std::string("晚间.jsonl"));
    STSYNC_CHECK(chat.context.find("ALICE") != std::string::npos);
    STSYNC_CHECK(chat.context.find("关联未核验") != std::string::npos);
}

STSYNC_TEST(display_distinguishes_presets_scripts_and_embedded_unknowns) {
    STSYNC_CHECK_EQ(describe_tavern_file("OpenAI Settings/我的预设.json").group, TavernDisplayGroup::kPresets);
    STSYNC_CHECK_EQ(describe_tavern_file("quickreplies/问候.json").group, TavernDisplayGroup::kScripts);
    STSYNC_CHECK_EQ(describe_tavern_file("extensions/example/main.JS").group, TavernDisplayGroup::kScripts);
    STSYNC_CHECK_EQ(describe_tavern_file("extensions/example/state.json").group, TavernDisplayGroup::kFiles);
    STSYNC_CHECK_EQ(describe_tavern_file("settings.json").group, TavernDisplayGroup::kSettings);
    STSYNC_CHECK_EQ(describe_tavern_file("user/files/script.json").group, TavernDisplayGroup::kFiles);
    STSYNC_CHECK_EQ(describe_tavern_file("unmapped/characters/A.png").group, TavernDisplayGroup::kUnknown);
    STSYNC_CHECK_EQ(describe_tavern_file("unknown/scripts/test.js").group, TavernDisplayGroup::kUnknown);
}

STSYNC_TEST(display_preserves_group_file_ids_and_handles_windows_paths) {
    const auto group = describe_tavern_file("groups/1723445.json");
    STSYNC_CHECK_EQ(group.name, std::string("1723445.json"));
    STSYNC_CHECK_EQ(group.context, std::string("群组定义文件"));
    const auto chat = describe_tavern_file("group chats/777.jsonl");
    STSYNC_CHECK(chat.context.find("关联未核验") != std::string::npos);
    const auto win = describe_tavern_file("data\\default-user\\worlds\\世界书.json");
    STSYNC_CHECK_EQ(win.group, TavernDisplayGroup::kWorldbooks);
    STSYNC_CHECK_EQ(win.name, std::string("世界书.json"));
    STSYNC_CHECK_EQ(describe_tavern_file("").group, TavernDisplayGroup::kUnknown);
}
