#include "engine/tavern_summary.hpp"
#include "test_support.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "stsync/core/utf8.hpp"

using namespace stsync::desktop;
namespace {
std::filesystem::path utf8_path(std::string_view utf8) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}
std::string fixture(std::string_view name) {
    std::ifstream input(utf8_path(STSYNC_FIXTURE_DIR) / "materials/plugins" / utf8_path(name), std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
stsync::core::EntrySnapshot observed(std::string_view bytes) {
    stsync::core::ContentId content;
    content.size_bytes = bytes.size();
    content.digest = stsync::core::ContentDigest::from_bytes(bytes);
    return stsync::core::EntrySnapshot::present(content);
}
std::uint32_t fixture_u32(std::string_view bytes, std::size_t at) {
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < 4; ++i) result = result * 256 + static_cast<unsigned char>(bytes[at + i]);
    return result;
}
std::vector<std::string> card_chunks() {
    const auto bytes = fixture("card.png");
    std::vector<std::string> result;
    for (std::size_t at = 8; at + 12 <= bytes.size();) {
        const auto length = fixture_u32(bytes, at);
        if (length > bytes.size() - at - 12) break;
        result.push_back(bytes.substr(at, static_cast<std::size_t>(length) + 12));
        at += static_cast<std::size_t>(length) + 12;
    }
    return result;
}
std::string png_from_chunks(const std::vector<std::string>& chunks) {
    std::string png("\x89PNG\r\n\x1a\n", 8);
    for (const auto& chunk : chunks) png += chunk;
    return png;
}
void repair_fixture_crc(std::string& chunk) {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 4; i < chunk.size() - 4; ++i) {
        crc ^= static_cast<unsigned char>(chunk[i]);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    crc = ~crc;
    for (std::size_t i = 0; i < 4; ++i)
        chunk[chunk.size() - 4 + i] = static_cast<char>(crc >> (24 - 8 * i));
}

}

STSYNC_TEST(summary_reads_known_card_without_exposing_prompt_or_extensions) {
    const auto bytes = fixture("card.png");
    STSYNC_CHECK(!bytes.empty());
    const auto summary = summarize_tavern_bytes("characters/renamed.png", bytes);
    STSYNC_CHECK(summary.recognized);
    STSYNC_CHECK_EQ(summary.title, std::string("角色名：Plugin QA Card"));
    STSYNC_CHECK(summary.detail.find("未核验") != std::string::npos);
    STSYNC_CHECK(summary.detail.find("Isolated runtime acceptance") == std::string::npos);
    STSYNC_CHECK(summary.detail.find("fixed-plugin-card-sample") == std::string::npos);
    auto corrupt = bytes;
    corrupt[corrupt.size() - 1] ^= 1;
    STSYNC_CHECK(!summarize_tavern_bytes("characters/card.png", corrupt).recognized);
    STSYNC_CHECK(!summarize_tavern_bytes("characters/card.png", bytes.substr(0, bytes.size() - 3)).recognized);
    STSYNC_CHECK(!summarize_tavern_bytes("characters/card.png", "not a PNG").recognized);
}

STSYNC_TEST(summary_counts_valid_chat_without_using_name_as_identity) {
    const auto summary = summarize_tavern_bytes("chats/other-file-name/a.jsonl", fixture("chat.jsonl"));
    STSYNC_CHECK(summary.recognized);
    STSYNC_CHECK_EQ(summary.title, std::string("聊天头角色名：QA"));
    STSYNC_CHECK(summary.detail.find("1 条消息") != std::string::npos);
    STSYNC_CHECK(summary.detail.find("关联未核验") != std::string::npos);
    STSYNC_CHECK(summary.detail.find("fixed plugin attachment sample") == std::string::npos);
    STSYNC_CHECK(!summarize_tavern_bytes("chats/a/a.jsonl", fixture("chat.jsonl") + "{broken").recognized);
    STSYNC_CHECK(!summarize_tavern_bytes("chats/a/a.jsonl", "{\"character_name\":\"A\"}\n").recognized);
}

STSYNC_TEST(summary_presets_expose_only_allowlisted_numeric_fields) {
    const auto summary = summarize_tavern_bytes("OpenAI Settings/custom.json",
        R"({"temperature":0.7,"top_p":0.9,"api_key":"secret-value","prompt":"private prompt","unknown":{"x":"private"}})");
    STSYNC_CHECK(summary.recognized);
    STSYNC_CHECK(summary.detail.find("temperature=0.7") != std::string::npos);
    STSYNC_CHECK(summary.detail.find("5 个顶层字段") != std::string::npos);
    STSYNC_CHECK(summary.detail.find("secret-value") == std::string::npos);
    STSYNC_CHECK(summary.detail.find("private") == std::string::npos);
    STSYNC_CHECK(summary.detail.find("api_key") == std::string::npos);
    STSYNC_CHECK(!summarize_tavern_bytes("presets/a.json", R"({"temperature":1,"temperature":2})").recognized);
    STSYNC_CHECK(!summarize_tavern_bytes("presets/a.json", R"({"x":{"same":1,"same":2}})").recognized);
    STSYNC_CHECK(!summarize_tavern_bytes("presets/a.json", "[]").recognized);
}

STSYNC_TEST(summary_bounds_and_unknown_formats_remain_files) {
    STSYNC_CHECK(!supports_tavern_summary("settings.json"));
    STSYNC_CHECK(!supports_tavern_summary("quickreplies/a.json"));
    STSYNC_CHECK(!supports_tavern_summary("extensions/a.js"));
    STSYNC_CHECK(!supports_tavern_summary("unknown/characters/a.png"));
    STSYNC_CHECK(!summarize_tavern_bytes("presets/a.json", std::string(kTavernSummaryMaxFileBytes + 1, ' ')).recognized);
    const auto name = summarize_tavern_bytes("chats/a/a.jsonl",
        "{\"character_name\":\"<img src=x>\\nA\",\"chat_metadata\":{}}\n");
    STSYNC_CHECK(name.recognized);
    STSYNC_CHECK(name.title.find('\n') == std::string::npos);
}

STSYNC_TEST(summary_read_is_hash_bound_and_budgeted) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("stsync-summary-isolated-tests-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root / "presets");
    const auto path = root / "presets/qa.json";
    const std::string bytes = R"({"temperature":0.7})";
    { std::ofstream out(path, std::ios::binary); out << bytes; }
    TavernSummaryBudget budget;
    const auto summary = read_tavern_summary(root, "presets/qa.json", observed(bytes), budget);
    STSYNC_CHECK(summary.recognized);
    STSYNC_CHECK_EQ(budget.remaining_files, std::size_t(127));
    STSYNC_CHECK_EQ(budget.remaining_bytes, std::size_t(16 * 1024 * 1024 - bytes.size()));
    STSYNC_CHECK(!read_tavern_summary(root, "presets/qa.json", observed(R"({"temperature":0.8})"), budget).recognized);
    budget.remaining_files = 0;
    STSYNC_CHECK(!read_tavern_summary(root, "presets/qa.json", observed(bytes), budget).recognized);
    budget = TavernSummaryBudget{};
    STSYNC_CHECK(!read_tavern_summary(root, "../presets/qa.json", observed(bytes), budget).recognized);
#ifndef _WIN32
    const auto link = root / "presets/link.json";
    std::error_code ec;
    fs::remove(link, ec);
    fs::create_symlink(path, link);
    STSYNC_CHECK(!read_tavern_summary(root, "presets/link.json", observed(bytes), budget).recognized);
    fs::remove(link);
#endif
    fs::remove(path);
    fs::remove(root / "presets");
    fs::remove(root);
}

STSYNC_TEST(summary_v2_uses_nested_name_and_rejects_unsupported_version) {
    // PNGs generated from the documented V2 fields; CRCs are fixed test bytes.
    const std::string valid = std::string(
        "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x01\x00\x00\x00\x01\x08\x06\x00\x00\x00\x1f\x15\xc4"
        "\x89\x00\x00\x00\x0d\x49\x44\x41\x54\x78\x9c\x63\xb0\xa9\xb8\xf4\x1f\x00\x05\x00\x02\x86\xa2\x83\xb6\x0a\x00\x00\x01\x86\x74\x45"
        "\x58\x74\x63\x68\x61\x72\x61\x00\x65\x79\x4a\x7a\x63\x47\x56\x6a\x49\x6a\x6f\x67\x49\x6d\x4e\x6f\x59\x58\x4a\x68\x58\x32\x4e\x68"
        "\x63\x6d\x52\x66\x64\x6a\x49\x69\x4c\x43\x41\x69\x63\x33\x42\x6c\x59\x31\x39\x32\x5a\x58\x4a\x7a\x61\x57\x39\x75\x49\x6a\x6f\x67"
        "\x49\x6a\x49\x75\x4d\x43\x49\x73\x49\x43\x4a\x75\x59\x57\x31\x6c\x49\x6a\x6f\x67\x49\x6b\x6c\x6e\x62\x6d\x39\x79\x5a\x57\x51\x67"
        "\x62\x47\x56\x6e\x59\x57\x4e\x35\x49\x47\x35\x68\x62\x57\x55\x69\x4c\x43\x41\x69\x5a\x47\x46\x30\x59\x53\x49\x36\x49\x48\x73\x69"
        "\x62\x6d\x46\x74\x5a\x53\x49\x36\x49\x43\x4a\x57\x5a\x58\x4a\x70\x5a\x6d\x6c\x6c\x5a\x43\x42\x75\x5a\x58\x4e\x30\x5a\x57\x51\x67"
        "\x62\x6d\x46\x74\x5a\x53\x49\x73\x49\x43\x4a\x6b\x5a\x58\x4e\x6a\x63\x6d\x6c\x77\x64\x47\x6c\x76\x62\x69\x49\x36\x49\x43\x4a\x77"
        "\x63\x6d\x6c\x32\x59\x58\x52\x6c\x49\x47\x52\x6c\x63\x32\x4e\x79\x61\x58\x42\x30\x61\x57\x39\x75\x49\x69\x77\x67\x49\x6e\x42\x6c"
        "\x63\x6e\x4e\x76\x62\x6d\x46\x73\x61\x58\x52\x35\x49\x6a\x6f\x67\x49\x69\x49\x73\x49\x43\x4a\x7a\x59\x32\x56\x75\x59\x58\x4a\x70"
        "\x62\x79\x49\x36\x49\x43\x49\x69\x4c\x43\x41\x69\x5a\x6d\x6c\x79\x63\x33\x52\x66\x62\x57\x56\x7a\x49\x6a\x6f\x67\x49\x6e\x42\x79"
        "\x61\x58\x5a\x68\x64\x47\x55\x67\x5a\x33\x4a\x6c\x5a\x58\x52\x70\x62\x6d\x63\x69\x4c\x43\x41\x69\x62\x57\x56\x7a\x58\x32\x56\x34"
        "\x59\x57\x31\x77\x62\x47\x55\x69\x4f\x69\x41\x69\x49\x69\x77\x67\x49\x6d\x56\x34\x64\x47\x56\x75\x63\x32\x6c\x76\x62\x6e\x4d\x69"
        "\x4f\x69\x42\x37\x66\x53\x77\x67\x49\x6d\x4e\x6f\x59\x58\x4a\x68\x59\x33\x52\x6c\x63\x6c\x39\x69\x62\x32\x39\x72\x49\x6a\x6f\x67"
        "\x65\x33\x31\x39\x66\x51\x3d\x3d\xc3\xfd\x20\xaf\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 472);
    const auto summary = summarize_tavern_bytes("characters/a.png", valid);
    STSYNC_CHECK(summary.recognized);
    STSYNC_CHECK_EQ(summary.title, std::string("角色名：Verified nested name"));
    STSYNC_CHECK(summary.detail.find("内嵌世界书") != std::string::npos);
    STSYNC_CHECK(summary.detail.find("private") == std::string::npos);
    const std::string future = std::string(
        "\x89\x50\x4e\x47\x0d\x0a\x1a\x0a\x00\x00\x00\x0d\x49\x48\x44\x52\x00\x00\x00\x01\x00\x00\x00\x01\x08\x06\x00\x00\x00\x1f\x15\xc4"
        "\x89\x00\x00\x00\x0d\x49\x44\x41\x54\x78\x9c\x63\xb0\xa9\xb8\xf4\x1f\x00\x05\x00\x02\x86\xa2\x83\xb6\x0a\x00\x00\x01\x86\x74\x45"
        "\x58\x74\x63\x68\x61\x72\x61\x00\x65\x79\x4a\x7a\x63\x47\x56\x6a\x49\x6a\x6f\x67\x49\x6d\x4e\x6f\x59\x58\x4a\x68\x58\x32\x4e\x68"
        "\x63\x6d\x52\x66\x64\x6a\x49\x69\x4c\x43\x41\x69\x63\x33\x42\x6c\x59\x31\x39\x32\x5a\x58\x4a\x7a\x61\x57\x39\x75\x49\x6a\x6f\x67"
        "\x49\x6a\x6b\x75\x4d\x43\x49\x73\x49\x43\x4a\x75\x59\x57\x31\x6c\x49\x6a\x6f\x67\x49\x6b\x6c\x6e\x62\x6d\x39\x79\x5a\x57\x51\x67"
        "\x62\x47\x56\x6e\x59\x57\x4e\x35\x49\x47\x35\x68\x62\x57\x55\x69\x4c\x43\x41\x69\x5a\x47\x46\x30\x59\x53\x49\x36\x49\x48\x73\x69"
        "\x62\x6d\x46\x74\x5a\x53\x49\x36\x49\x43\x4a\x57\x5a\x58\x4a\x70\x5a\x6d\x6c\x6c\x5a\x43\x42\x75\x5a\x58\x4e\x30\x5a\x57\x51\x67"
        "\x62\x6d\x46\x74\x5a\x53\x49\x73\x49\x43\x4a\x6b\x5a\x58\x4e\x6a\x63\x6d\x6c\x77\x64\x47\x6c\x76\x62\x69\x49\x36\x49\x43\x4a\x77"
        "\x63\x6d\x6c\x32\x59\x58\x52\x6c\x49\x47\x52\x6c\x63\x32\x4e\x79\x61\x58\x42\x30\x61\x57\x39\x75\x49\x69\x77\x67\x49\x6e\x42\x6c"
        "\x63\x6e\x4e\x76\x62\x6d\x46\x73\x61\x58\x52\x35\x49\x6a\x6f\x67\x49\x69\x49\x73\x49\x43\x4a\x7a\x59\x32\x56\x75\x59\x58\x4a\x70"
        "\x62\x79\x49\x36\x49\x43\x49\x69\x4c\x43\x41\x69\x5a\x6d\x6c\x79\x63\x33\x52\x66\x62\x57\x56\x7a\x49\x6a\x6f\x67\x49\x6e\x42\x79"
        "\x61\x58\x5a\x68\x64\x47\x55\x67\x5a\x33\x4a\x6c\x5a\x58\x52\x70\x62\x6d\x63\x69\x4c\x43\x41\x69\x62\x57\x56\x7a\x58\x32\x56\x34"
        "\x59\x57\x31\x77\x62\x47\x55\x69\x4f\x69\x41\x69\x49\x69\x77\x67\x49\x6d\x56\x34\x64\x47\x56\x75\x63\x32\x6c\x76\x62\x6e\x4d\x69"
        "\x4f\x69\x42\x37\x66\x53\x77\x67\x49\x6d\x4e\x6f\x59\x58\x4a\x68\x59\x33\x52\x6c\x63\x6c\x39\x69\x62\x32\x39\x72\x49\x6a\x6f\x67"
        "\x65\x33\x31\x39\x66\x51\x3d\x3d\xdd\x0c\x6e\x50\x00\x00\x00\x00\x49\x45\x4e\x44\xae\x42\x60\x82", 472);
    STSYNC_CHECK(!summarize_tavern_bytes("characters/a.png", future).recognized);
}


STSYNC_TEST(summary_rejects_invalid_png_container_even_with_valid_chunk_crcs) {
    const auto original = card_chunks();
    STSYNC_CHECK_EQ(original.size(), std::size_t(4));
    if (original.size() != 4) return;
    auto missing = original;
    missing.erase(missing.begin() + 2); // Remove the complete IDAT, not its CRC alone.
    STSYNC_CHECK(!summarize_tavern_bytes("characters/a.png", png_from_chunks(missing)).recognized);
    auto duplicate = original;
    duplicate.insert(duplicate.begin() + 1, original[0]);
    STSYNC_CHECK(!summarize_tavern_bytes("characters/a.png", png_from_chunks(duplicate)).recognized);
    // The final byte of width, bit depth, color type, compression, filter, interlace.
    for (const auto& mutation : std::vector<std::pair<std::size_t, char>>{
            {11, char{0}}, {16, char{3}}, {17, char{1}},
            {18, char{1}}, {19, char{1}}, {20, char{2}}}) {
        auto bad = original;
        bad[0][mutation.first] = mutation.second;
        repair_fixture_crc(bad[0]);
        STSYNC_CHECK(!summarize_tavern_bytes("characters/a.png", png_from_chunks(bad)).recognized);
    }
    auto indexed = original;
    indexed[0][17] = 3; // Indexed color without a PLTE.
    repair_fixture_crc(indexed[0]);
    STSYNC_CHECK(!summarize_tavern_bytes("characters/a.png", png_from_chunks(indexed)).recognized);
    const auto separated = std::vector<std::string>{original[0], original[2], original[1], original[2], original[3]};
    STSYNC_CHECK(!summarize_tavern_bytes("characters/a.png", png_from_chunks(separated)).recognized);
    const auto valid = summarize_tavern_bytes("characters/a.png", png_from_chunks(original));
    STSYNC_CHECK(valid.recognized);
    STSYNC_CHECK(valid.detail.find("未解码图像") != std::string::npos);
}

STSYNC_TEST(summary_filters_real_utf8_bidi_and_c1_controls_but_keeps_chinese_and_emoji) {
    std::string name = "中文👩‍💻";
    name += "\xD8\x9C"; // U+061C ARABIC LETTER MARK.
    name += "\xE2\x80\x8E\xE2\x80\x8F"; // U+200E/U+200F.
    for (unsigned byte = 0x80; byte <= 0x9F; ++byte) {
        name += static_cast<char>(0xC2);
        name += static_cast<char>(byte);
    }
    name += "\xE2\x80\xAE\xE2\x81\xA6"; // U+202E/U+2066.
    const auto summary = summarize_tavern_bytes("chats/a/a.jsonl",
        "{\"character_name\":\"" + name + "\",\"chat_metadata\":{}}\n");
    STSYNC_CHECK(summary.recognized);
    STSYNC_CHECK(summary.title.find("中文👩‍💻") != std::string::npos);
    for (const auto point : stsync::core::utf8::to_code_points(summary.title)) {
        STSYNC_CHECK(!(point >= 0x80 && point <= 0x9F));
        STSYNC_CHECK(point != 0x061C && point != 0x200E && point != 0x200F);
        STSYNC_CHECK(point != 0x202E && point != 0x2066);
    }
}
