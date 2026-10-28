#pragma once

#include <string_view>

namespace stsync::desktop {

enum class TavernContentKind {
    kCharacter,
    kChat,
    kGroup,
    kWorldbook,
    kPreset,
    kSettings,
    kUserFile,
    kExtensionData,
    kMedia,
    kOther,
};

TavernContentKind classify_tavern_content(std::string_view relative_path);
bool is_supported_tavern_deployment_path(std::string_view relative_path);
const char* tavern_content_label(TavernContentKind kind);

}  // namespace stsync::desktop
