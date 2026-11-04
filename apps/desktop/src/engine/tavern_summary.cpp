#include "engine/tavern_summary.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <set>
#include <vector>

#include "engine/tavern_content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/utf8.hpp"
#include "stsync/protocol/json.hpp"

namespace stsync::desktop {
namespace {
using protocol::JsonValue;
TavernObjectSummary unavailable(std::string reason) {
    return {false, {}, std::move(reason)};
}

bool unique_keys(const JsonValue& value) {
    if (value.is_object()) {
        std::set<std::string_view> keys;
        for (const auto& [key, child] : value.as_object())
            if (!keys.insert(key).second || !unique_keys(child)) return false;
    } else if (value.is_array()) {
        for (const auto& child : value.as_array()) if (!unique_keys(child)) return false;
    }
    return true;
}
std::optional<JsonValue> object(std::string_view text) {
    protocol::JsonLimits limits;
    limits.max_bytes = kTavernSummaryMaxFileBytes;
    limits.max_string_bytes = 256 * 1024;
    limits.max_depth = 24;
    auto value = protocol::parse_json(text, nullptr, limits);
    if (!value || !value->is_object() || !unique_keys(*value)) return {};
    return value;
}
// Only a short, plain name is exposed. Never include prompts, messages, plugin
// values, arbitrary field names, or credentials in a preview summary.
std::string short_name(const JsonValue* field) {
    if (!field || !field->is_string()) return {};
    const auto text = field->as_string();
    if (!core::utf8::is_well_formed(text)) return {};
    std::string result;
    std::size_t offset = 0, count = 0;
    while (offset < text.size() && count < 80) {
        const auto point = core::utf8::decode_one(text, offset).point;
        // Bidi controls can make metadata look like a different target.
        if (core::utf8::is_control(point.value) || (point.value >= 0x80 && point.value <= 0x9F) ||
            point.value == 0x061C || point.value == 0x200E || point.value == 0x200F ||
            point.value == 0x2028 || point.value == 0x2029 ||
            (point.value >= 0x202A && point.value <= 0x202E) ||
            (point.value >= 0x2066 && point.value <= 0x206F)) result += ' ';
        else result.append(text.substr(offset, point.length));
        offset += point.length;
        ++count;
    }
    if (offset < text.size()) result += "…";
    return result;
}
std::uint32_t big32(std::string_view bytes, std::size_t offset) {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value = (value << 8) | static_cast<unsigned char>(bytes[offset + i]);
    return value;
}
std::uint32_t crc32(std::string_view bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (unsigned char byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0u);
    }
    return ~crc;
}
std::optional<std::string> base64(std::string_view text) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (text.empty() || text.size() % 4 != 0 || text.size() > 1024 * 1024) return {};
    std::string out;
    for (std::size_t i = 0; i < text.size(); i += 4) {
        unsigned values[4] = {};
        int padding = 0;
        for (std::size_t j = 0; j < 4; ++j) {
            if (text[i + j] == '=') {
                if (j < 2 || i + 4 != text.size()) return {};
                ++padding;
            } else {
                if (padding != 0) return {};
                const auto value = alphabet.find(text[i + j]);
                if (value == std::string_view::npos) return {};
                values[j] = static_cast<unsigned>(value);
            }
        }
        if (padding > 2 || (padding == 2 && (values[1] & 15)) || (padding == 1 && (values[2] & 3))) return {};
        out += static_cast<char>((values[0] << 2) | (values[1] >> 4));
        if (padding < 2) out += static_cast<char>((values[1] << 4) | (values[2] >> 2));
        if (padding == 0) out += static_cast<char>((values[2] << 6) | values[3]);
    }
    return out;
}
TavernObjectSummary card_summary(std::string_view bytes) {
    constexpr std::string_view signature("\x89PNG\r\n\x1a\n", 8);
    if (!bytes.starts_with(signature)) return unavailable("未识别为 PNG 角色卡；按文件处理。");
    std::optional<std::string> metadata;
    bool ended = false, seen_idat = false, ended_idat = false, seen_palette = false;
    unsigned bit_depth = 0, color_type = 0;
    std::size_t idat_bytes = 0;
    std::size_t offset = 8;
    while (offset + 12 <= bytes.size()) {
        const auto length = big32(bytes, offset);
        if (length > bytes.size() - offset - 12) return unavailable("PNG 分块不完整；未生成内容摘要。");
        const auto type = bytes.substr(offset + 4, 4);
        const auto payload = bytes.substr(offset + 8, length);
        if (offset == 8 && (type != "IHDR" || length != 13)) return unavailable("PNG 头无效；按文件处理。");
        if (crc32(bytes.substr(offset + 4, length + 4)) != big32(bytes, offset + 8 + length))
            return unavailable("PNG 校验失败；未生成内容摘要。");
        for (const char letter : type) {
            if (!((letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z')))
                return unavailable("PNG 分块类型无效；未生成摘要。");
        }
        if (type[2] < 'A' || type[2] > 'Z') return unavailable("PNG 保留标志无效；未生成摘要。");
        if (type == "IHDR") {
            if (offset != 8 || length != 13) return unavailable("PNG 头重复或位置无效；未生成摘要。");
            const auto width = big32(payload, 0), height = big32(payload, 4);
            bit_depth = static_cast<unsigned char>(payload[8]);
            color_type = static_cast<unsigned char>(payload[9]);
            const bool valid_depth = color_type == 0 ? (bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8 || bit_depth == 16)
                : color_type == 3 ? (bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8)
                : (color_type == 2 || color_type == 4 || color_type == 6) && (bit_depth == 8 || bit_depth == 16);
            if (width == 0 || height == 0 || width > 0x7fffffffu || height > 0x7fffffffu || !valid_depth ||
                payload[10] != 0 || payload[11] != 0 || static_cast<unsigned char>(payload[12]) > 1)
                return unavailable("PNG 头参数无效；未生成摘要。");
        } else if (type == "PLTE") {
            if (seen_palette || seen_idat || length == 0 || length % 3 != 0 || length > 768 ||
                color_type == 0 || color_type == 4 || (color_type == 3 && length / 3 > (1u << bit_depth)))
                return unavailable("PNG 调色板无效；未生成摘要。");
            seen_palette = true;
        } else if (type == "IDAT") {
            if (ended_idat || (color_type == 3 && !seen_palette))
                return unavailable("PNG 图像分块顺序或调色板无效；未生成摘要。");
            seen_idat = true;
            idat_bytes += length;
        } else {
            if (seen_idat) ended_idat = true;
            if (type != "IEND" && type[0] >= 'A' && type[0] <= 'Z')
                return unavailable("PNG 包含未知关键分块；未生成摘要。");
        }
        const auto keyword_end = payload.find('\0');
        const auto keyword = payload.substr(0, keyword_end);
        if ((type == "tEXt" || type == "zTXt" || type == "iTXt") &&
            (keyword == "ccv3" || (keyword == "chara" && type != "tEXt")))
            return unavailable("存在尚未适配的角色元数据版本；不选择可能过期的名称。");
        if (type == "tEXt" && payload.starts_with(std::string_view("chara\0", 6))) {
            if (metadata) return unavailable("角色元数据重复；未选择任一版本。");
            metadata = base64(payload.substr(6));
            if (!metadata) return unavailable("角色元数据编码无法识别；按文件处理。");
        }
        offset += static_cast<std::size_t>(length) + 12;
        if (type == "IEND") { ended = length == 0 && offset == bytes.size(); break; }
    }
    if (!ended || !seen_idat || idat_bytes == 0 || !metadata) return unavailable("未找到受支持的完整角色元数据；按文件处理。");
    const auto value = object(*metadata);
    if (!value) return unavailable("角色元数据格式尚未识别；按文件处理。");
    const JsonValue* data = &*value;
    bool v2 = false;
    if (const auto* spec = value->find("spec")) {
        const auto* version = value->find("spec_version");
        data = value->find("data");
        if (spec->as_string() != "chara_card_v2" || !version || version->as_string() != "2.0" ||
            !data || !data->is_object())
            return unavailable("角色元数据版本尚未适配；不使用旧版回退名称。");
        v2 = true;
    }
    // V1 fields, or the same fields nested under V2 data. See the primary
    // Character Card V2 specification linked in the presentation documentation.
    for (const auto field : {"name", "description", "personality", "scenario", "first_mes", "mes_example"}) {
        const auto* entry = data->find(field);
        if (!entry || !entry->is_string()) return unavailable("角色字段不足以确认格式；按文件处理。");
    }
    const auto name = short_name(data->find("name"));
    if (name.empty()) return unavailable("角色名称不可安全显示；按文件处理。");
    std::string detail = v2 ? "已读取 V2 角色元数据；未展示角色描述或提示词。"
                            : "已读取 V1 角色元数据；未展示角色描述或提示词。";
    if (data->find("extensions")) detail += "含扩展字段，保留原文件，不解释插件关联。";
    if (v2 && data->find("character_book")) detail += "包含内嵌世界书字段，未建立外部文件关联。";
    detail += "仅检查容器结构与元数据，未解码图像或验证头像可用。角色名不作为合并身份；聊天与其他引用未核验。";
    return {true, "角色名：" + name, std::move(detail)};
}
TavernObjectSummary chat_summary(std::string_view bytes) {
    const auto first_end = bytes.find('\n');
    const auto header = object(bytes.substr(0, first_end));
    if (!header || !header->find("chat_metadata") || !header->find("chat_metadata")->is_object())
        return unavailable("聊天头格式尚未识别；未读取消息摘要。");
    const auto name = short_name(header->find("character_name"));
    std::size_t messages = 0, user_messages = 0;
    std::size_t offset = first_end == std::string_view::npos ? bytes.size() : first_end + 1;
    while (offset < bytes.size()) {
        const auto end = bytes.find('\n', offset);
        const auto line = bytes.substr(offset, end == std::string_view::npos ? bytes.size() - offset : end - offset);
        if (!line.empty() && line != "\r") {
            if (++messages > 10000 || line.size() > 256 * 1024) return unavailable("聊天超出摘要解析预算；按文件处理。");
            const auto message = object(line);
            if (!message || !message->find("mes") || !message->find("mes")->is_string() ||
                !message->find("is_user") || !message->find("is_user")->is_bool())
                return unavailable("聊天消息格式不完整；不显示可能误导的消息计数。");
            if (message->find("is_user")->as_bool()) ++user_messages;
        }
        offset = end == std::string_view::npos ? bytes.size() : end + 1;
    }
    return {true, name.empty() ? "聊天记录" : "聊天头角色名：" + name,
        "共 " + std::to_string(messages) + " 条消息，其中用户消息 " + std::to_string(user_messages) +
        " 条；不展示正文。头部名称不是角色身份，角色卡关联未核验。"};
}
}  // namespace

bool supports_tavern_summary(std::string_view path) {
    const auto group = describe_tavern_file(path).group;
    return group == TavernDisplayGroup::kCharacters || group == TavernDisplayGroup::kChats ||
           group == TavernDisplayGroup::kPresets;
}
TavernObjectSummary summarize_tavern_bytes(std::string_view path, std::string_view bytes) {
    if (bytes.size() > kTavernSummaryMaxFileBytes) return unavailable("文件超过 2 MiB 摘要预算；按文件处理。");
    const auto group = describe_tavern_file(path).group;
    if (group == TavernDisplayGroup::kCharacters) return card_summary(bytes);
    if (group == TavernDisplayGroup::kChats) return chat_summary(bytes);
    if (group == TavernDisplayGroup::kPresets) {
        const auto value = object(bytes);
        if (!value) return unavailable("预设不是受支持的 JSON 对象；按文件处理。");
        std::string detail = "JSON 对象，" + std::to_string(value->size()) + " 个顶层字段";
        for (const auto key : {"temperature", "top_p"}) {
            const auto* field = value->find(key);
            if (field && (field->is_int() || field->is_double())) {
                std::ostringstream number;
                number.imbue(std::locale::classic());
                if (field->is_int()) number << field->as_int();
                else number << std::setprecision(6) << field->as_double();
                detail += "；" + std::string(key) + "=" + number.str();
            }
        }
        detail += "。未展示提示词、密钥或扩展值；字段格式不等于已验证目标端可用。";
        return {true, "预设参数摘要", std::move(detail)};
    }
    return unavailable("此文件类型尚无内容摘要；关联未核验。");
}

TavernObjectSummary read_tavern_summary(const std::filesystem::path& root,
    std::string_view relative_path, const core::EntrySnapshot& observed, TavernSummaryBudget& budget) {
    namespace fs = std::filesystem;
    if (!supports_tavern_summary(relative_path) || !observed.is_present()) return {};
    if (!observed.has_identity()) return unavailable("缺少文件校验依据；未读取内容摘要。");
    const auto size = observed.content.size_bytes;
    if (size > kTavernSummaryMaxFileBytes) return unavailable("文件超过 2 MiB 摘要预算；按文件处理。");
    if (budget.remaining_files == 0 || size > budget.remaining_bytes)
        return unavailable("本次摘要预算已用完；文件同步计划不受影响。");
    --budget.remaining_files;
    budget.remaining_bytes -= static_cast<std::size_t>(size);
    const auto path = core::normalize_relative_path(relative_path, core::PathRules::windows());
    if (!path.ok() || path.path.value != relative_path || root.empty())
        return unavailable("文件位置无法安全核验；未读取内容摘要。");
    std::error_code ec;
    const auto base = fs::canonical(root, ec);
    if (ec) return unavailable("此端内容当前不可读取；仅显示清单信息。");
    auto target = base;
    for (const auto& component : path.path.components) {
        target /= fs::path(std::u8string(reinterpret_cast<const char8_t*>(component.data()), component.size()));
        const auto status = fs::symlink_status(target, ec);
        if (ec || fs::is_symlink(status)) return unavailable("文件位置变化或包含链接；未读取摘要。");
    }
    const auto resolved = fs::canonical(target, ec);
    if (ec) return unavailable("文件位置已变化；未读取摘要。");
    auto base_part = base.begin();
    auto file_part = resolved.begin();
    for (; base_part != base.end() && file_part != resolved.end(); ++base_part, ++file_part)
        if (*base_part != *file_part) return unavailable("文件位置不在所选范围内；未读取摘要。");
    if (base_part != base.end() || file_part == resolved.end())
        return unavailable("文件位置不在所选范围内；未读取摘要。");
    if (!fs::is_regular_file(target, ec) || ec || fs::file_size(target, ec) != size || ec)
        return unavailable("文件与预览信息不符；未读取摘要。");
    std::ifstream input(target, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!input || !input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
        input.peek() != std::char_traits<char>::eof() || core::sha256_hex(bytes) != observed.content.digest.hex)
        return unavailable("文件内容已变化或不可读取；未使用过期摘要。");
    return summarize_tavern_bytes(relative_path, bytes);
}

}  // namespace stsync::desktop
