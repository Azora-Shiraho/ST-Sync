#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/core/consensus.hpp"
#include "stsync/protocol/messages.hpp"

namespace stsync::desktop {

// Complete, independently verified inventory of one root. A failed or partial
// scan must never present itself as a complete (possibly empty) inventory.
struct PairedManifest {
    std::string rootId;
    std::string scopeId;
    std::vector<protocol::ManifestEntry> entries;
    bool complete = false;
    std::vector<std::string> excludedPrefixes;
};

struct PairedPlanBinding {
    std::string mappingId;
    std::string devicePair;
    std::string scopeId;
    std::string localRootId;
    std::string remoteRootId;
};

struct PairedPlanLimits {
    std::size_t maxEntries = 4096;
    std::uint64_t maxTotalBytes = 64ull * 1024 * 1024 * 1024;
    std::uint64_t maxFileBytes = 8ull * 1024 * 1024 * 1024;
};

enum class PairedPlanAction { kUnchanged, kToPc, kToPhone, kConflict, kHeldDeletion };

struct PairedPlannedItem {
    std::string path;
    core::EntrySnapshot local;
    core::EntrySnapshot remote;
    PairedPlanAction action = PairedPlanAction::kUnchanged;
};

struct PairedSyncPlan {
    std::vector<PairedPlannedItem> items;
    std::string error;
    std::string errorPath;
    bool ok() const { return error.empty(); }
};

// The coordinator must prove both root bindings and completeness before
// calling this pure planner, and revalidate destination paths/CAS on apply.
// For v1 there is intentionally no action that removes a destination file.
PairedSyncPlan planPairedSync(const PairedPlanBinding& binding, const PairedManifest& local,
                              const PairedManifest& remote, const core::Baseline& baseline,
                              const PairedPlanLimits& limits = {});

// Exact, case-sensitive path only, and only for two competing present copies.
bool resolvePairedConflict(PairedSyncPlan& plan, std::string_view path, bool keepComputer);

}  // namespace stsync::desktop
