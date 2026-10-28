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
        case TavernContentKind::kPreset: return "预设与脚本";
        case TavernContentKind::kSettings: return "设置文件";
        case TavernContentKind::kUserFile: return "用户文件";
        case TavernContentKind::kExtensionData: return "扩展资料";
        case TavernContentKind::kMedia: return "外观资料";
        case TavernContentKind::kOther: return "其他资料";
    }
    return "其他资料";
}

}  // namespace stsync::desktop
