#pragma once

#include <string>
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

// Presentation only: file-derived labels are not parsed business identities or
// evidence that dependencies can be renamed/deleted together.
enum class TavernDisplayGroup { kCharacters, kChats, kGroups, kWorldbooks, kPresets,
                                kScripts, kSettings, kFiles, kUnknown };
struct TavernDisplayIdentity {
    TavernDisplayGroup group{TavernDisplayGroup::kUnknown};
    std::string name;
    std::string context;
    std::string explanation;
};
TavernDisplayIdentity describe_tavern_file(std::string_view relative_path);
const char* tavern_display_group_label(TavernDisplayGroup group);

TavernContentKind classify_tavern_content(std::string_view relative_path);
bool is_supported_tavern_deployment_path(std::string_view relative_path);
const char* tavern_content_label(TavernContentKind kind);

}  // namespace stsync::desktop
