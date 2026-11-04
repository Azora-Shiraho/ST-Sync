#include "engine/tavern_content.hpp"

#include <algorithm>
#include <string>
#include <vector>

#include "stsync/core/relative_path.hpp"

namespace stsync::desktop {
namespace {

std::string lower_ascii(std::string_view value) {
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
        return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch);
    });
    return result;
}

std::vector<std::string> components(std::string_view path) {
    std::vector<std::string> result;
    std::size_t begin = 0;
    while (begin < path.size()) {
        while (begin < path.size() && (path[begin] == '/' || path[begin] == '\\')) ++begin;
        if (begin == path.size()) break;
        const std::size_t end = path.find_first_of("/\\", begin);
        result.push_back(lower_ascii(path.substr(begin, end == std::string_view::npos
                                                           ? path.size() - begin
                                                           : end - begin)));
        if (end == std::string_view::npos) break;
        begin = end + 1;
    }
    return result;
}

}  // namespace

TavernContentKind classify_tavern_content(std::string_view relative_path) {
    const std::vector<std::string> parts = components(relative_path);
    if (parts.empty()) return TavernContentKind::kOther;

    std::size_t root = 0;
    const auto user_root = std::find(parts.begin(), parts.end(), "default-user");
    if (user_root != parts.end()) root = static_cast<std::size_t>(user_root - parts.begin()) + 1;
    if (root >= parts.size()) return TavernContentKind::kOther;

    const std::string& first = parts[root];
    if (first == "settings.json") return TavernContentKind::kSettings;
    if (first == "characters") return TavernContentKind::kCharacter;
    if (first == "chats") return TavernContentKind::kChat;
    if (first == "groups" || first == "group chats") return TavernContentKind::kGroup;
    if (first == "worlds") return TavernContentKind::kWorldbook;
    if (first == "context" || first == "instruct" || first == "sysprompt" ||
        first == "reasoning" || first == "quickreplies" || first == "presets" ||
        first == "koboldai settings" || first == "novelai settings" ||
        first == "openai settings" || first == "textgen settings") {
        return TavernContentKind::kPreset;
    }
    if (first == "user" && parts.size() > root + 1 && parts[root + 1] == "files") {
        return TavernContentKind::kUserFile;
    }
    if (first == "extensions") return TavernContentKind::kExtensionData;
    if (first == "backgrounds" || first == "assets" || first == "user avatars" ||
        first == "themes") {
        return TavernContentKind::kMedia;
    }
    return TavernContentKind::kOther;
}

const char* tavern_display_group_label(TavernDisplayGroup group) {
    switch (group) {
        case TavernDisplayGroup::kCharacters: return "角色卡";
        case TavernDisplayGroup::kChats: return "聊天";
        case TavernDisplayGroup::kGroups: return "群组与群聊";
        case TavernDisplayGroup::kWorldbooks: return "世界书";
        case TavernDisplayGroup::kPresets: return "预设";
        case TavernDisplayGroup::kScripts: return "脚本文件与快捷回复";
        case TavernDisplayGroup::kSettings: return "设置";
        case TavernDisplayGroup::kFiles: return "其他已分类文件";
        case TavernDisplayGroup::kUnknown: return "未识别文件";
    }
    return "未识别文件";
}

TavernDisplayIdentity describe_tavern_file(std::string_view relative_path) {
    TavernDisplayIdentity result;
    std::string normalized(relative_path);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    const auto slash = normalized.find_last_of('/');
    result.name = normalized.substr(slash == std::string::npos ? 0 : slash + 1);
    if (result.name.empty()) result.name = "未命名文件";
    const auto folded = components(normalized);
    std::size_t root = 0;
    const auto user = std::find(folded.begin(), folded.end(), "default-user");
    if (user != folded.end()) root = static_cast<std::size_t>(user - folded.begin()) + 1;
    result.explanation = "按文件名显示；未解析内容，未确认业务身份或关联。";
    if (root >= folded.size()) return result;
    const std::string& first = folded[root];
    const auto kind = classify_tavern_content(relative_path);
    switch (kind) {
        case TavernContentKind::kCharacter: result.group = TavernDisplayGroup::kCharacters; break;
        case TavernContentKind::kChat: result.group = TavernDisplayGroup::kChats; break;
        case TavernContentKind::kGroup: result.group = TavernDisplayGroup::kGroups; break;
        case TavernContentKind::kWorldbook: result.group = TavernDisplayGroup::kWorldbooks; break;
        case TavernContentKind::kPreset: result.group = first == "quickreplies"
            ? TavernDisplayGroup::kScripts : TavernDisplayGroup::kPresets; break;
        case TavernContentKind::kSettings: result.group = TavernDisplayGroup::kSettings; break;
        case TavernContentKind::kUserFile:
        case TavernContentKind::kMedia: result.group = TavernDisplayGroup::kFiles; break;
        case TavernContentKind::kExtensionData: {
            const auto name = lower_ascii(result.name);
            result.group = name.ends_with(".js") || name.ends_with(".mjs") || name.ends_with(".cjs")
                ? TavernDisplayGroup::kScripts : TavernDisplayGroup::kFiles;
            result.context = "扩展目录文件，未确认插件归属";
            break;
        }
        case TavernContentKind::kOther: break;
    }
    // Preserve original Unicode/case in a directory hint, without declaring a
    // character/group relationship from its name alone.
    if (kind == TavernContentKind::kChat && folded.size() > root + 2 && slash != std::string::npos) {
        const auto previous = normalized.find_last_of('/', slash - 1);
        result.context = "会话目录：" + normalized.substr(previous == std::string::npos ? 0 : previous + 1,
            slash - (previous == std::string::npos ? 0 : previous + 1)) + "（关联未核验）";
    } else if (kind == TavernContentKind::kGroup) {
        result.context = first == "group chats" ? "群聊文件，群组关联未核验" : "群组定义文件";
    } else if (kind == TavernContentKind::kPreset) {
        result.context = first == "quickreplies" ? "快捷回复文件" : "预设目录：" + first;
    } else if (kind == TavernContentKind::kSettings) {
        result.context = "设置文件，可能含嵌入脚本或插件设置";
    }
    return result;
}

bool is_supported_tavern_deployment_path(std::string_view relative_path) {
    const core::PathValidation validation =
        core::normalize_relative_path(relative_path, core::PathRules::windows());
    if (!validation.ok() || validation.path.value != relative_path) return false;

    const std::vector<std::string>& parts = validation.path.components;
    if (parts.size() < 2) return false;
    for (const std::string& part : parts) {
        const std::string folded = lower_ascii(part);
        if (folded.starts_with('.') || folded == "backups" || folded == "thumbnails" ||
            folded == "vectors" || folded == "_storage" || folded == "secrets" ||
            folded == "credentials" || folded == "accounts" || folded == "tokens" ||
            folded == ".git" || folded == ".stsync") {
            return false;
        }
    }

    const std::string first = lower_ascii(parts.front());
    static const std::vector<std::string> preset_directories = {
        "context", "instruct", "sysprompt", "reasoning", "quickreplies", "presets",
        "koboldai settings", "novelai settings", "openai settings", "textgen settings",
    };
    if (std::find(preset_directories.begin(), preset_directories.end(), first) !=
        preset_directories.end()) {
        const std::string filename = lower_ascii(parts.back());
        return filename.size() > 5 && filename.ends_with(".json");
    }
    return first == "user" && parts.size() >= 3 &&
           lower_ascii(parts[1]) == "files";
}

const char* tavern_content_label(TavernContentKind kind) {
    switch (kind) {
        case TavernContentKind::kCharacter: return "角色资料";
        case TavernContentKind::kChat: return "聊天";
        case TavernContentKind::kGroup: return "群组资料";
        case TavernContentKind::kWorldbook: return "世界书";
        case TavernContentKind::kPreset: return "预设与快捷回复文件";
        case TavernContentKind::kSettings: return "设置文件";
        case TavernContentKind::kUserFile: return "用户文件";
        case TavernContentKind::kExtensionData: return "扩展资料";
        case TavernContentKind::kMedia: return "外观资料";
        case TavernContentKind::kOther: return "其他资料";
    }
    return "其他资料";
}

}  // namespace stsync::desktop
