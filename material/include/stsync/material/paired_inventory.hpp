#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "stsync/core/content.hpp"
#include "stsync/material/paired_account_path.hpp"

namespace stsync::material {

struct PairedInventoryObservation {
    std::string rootRelativePath;
    enum class Kind { kUnknown, kDirectory, kRegular };
    Kind kind{Kind::kUnknown};
};

struct PairedInventoryReaders {
    // Readers require the same pinned root and complete, authoritative account
    // view that backed the scan. They must refuse redirects, changed identities
    // and incomplete reads. The configuration reader is local only.
    std::function<std::optional<core::ContentId>(const PairedAccountPath&)> readContentId;
    std::function<std::optional<std::string>(const PairedAccountPath&)> readPrivateDocument;
    std::function<bool()> stillCurrent;
};

struct PairedInventory {
    struct Item {
        std::string path;
        core::ContentId portableIdentity;
        PairedMaterialRoute route;
    };
    std::vector<Item> entries;
    std::size_t held = 0;
};

enum class PairedInventoryError { kNone, kIncomplete, kBound, kUnsafeName, kChanged };
struct PairedInventoryResult {
    std::optional<PairedInventory> inventory;
    PairedInventoryError error{PairedInventoryError::kIncomplete};
};

// Assemble a complete PORTABLE inventory from a trusted platform scan. The
// account list contains only verified matches on this paired scope. Missing
// owners/unsupported material are reported as held without transmitting paths.
// Callers must not claim a clean sync if either side has held material.
PairedInventoryResult assemble_paired_inventory(
    bool complete, const std::vector<std::string>& matchedAccounts,
    const std::vector<PairedInventoryObservation>& observations,
    const PairedInventoryReaders& readers,
    bool include_cache = false);

}  // namespace stsync::material
