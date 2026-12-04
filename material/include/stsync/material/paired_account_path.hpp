#pragma once

#include <optional>
#include <string_view>

namespace stsync::material {

enum class PairedMaterialRoute { kCopy, kSettings, kOpenAiPreset, kGroup, kHeld, kPrivate };
struct PairedAccountPath {
    std::string_view logical, account, relative;
    PairedMaterialRoute route;
};

// Syntactic and material-policy check only. Caller must also bind the exact
// account id to both authoritative local account views and the paired scope.
std::optional<PairedAccountPath> paired_account_path(std::string_view logical,
                                                     bool include_cache = false);
bool paired_account_handle(std::string_view handle);

}  // namespace stsync::material
