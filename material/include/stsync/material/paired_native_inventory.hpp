#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/material/paired_inventory.hpp"

namespace stsync::material {

// All paths are local, derived from a previously verified installation grant,
// and supplied as canonical absolute UTF-8. "current" rechecks that same grant,
// pinned platform root identity and stopped writer, not merely connectivity.
using PairedNativeCurrent = std::function<bool()>;
struct PairedAccountRoster {
    std::vector<std::string> handles;
    bool operator==(const PairedAccountRoster&) const = default;
};

std::optional<PairedAccountRoster> native_paired_roster(
    std::string_view absoluteDir, const PairedNativeCurrent& current, std::string* reason = nullptr);
PairedInventoryResult native_paired_inventory(
    std::string_view absoluteDir, const PairedAccountRoster& expectedRoster,
    const std::vector<std::string>& matched, const PairedNativeCurrent& current,
    bool include_cache = false);

// Read or hash the same account-qualified native file after revalidating the
// anchored root. Portable documents are returned in projected form only.
std::optional<core::ContentId> native_paired_identity(
    std::string_view absoluteDir, std::string_view logicalPath,
    const PairedNativeCurrent& current);
std::optional<std::string> native_paired_projected_document(
    std::string_view absoluteDir, std::string_view logicalPath,
    const PairedNativeCurrent& current);

using PairedNativeSink = std::function<bool(std::string_view)>;
bool native_paired_stream(std::string_view absoluteDir, std::string_view logicalPath,
    const core::ContentId& expected, const PairedNativeCurrent& current, const PairedNativeSink& sink);
struct PairedLocalPreference {
    core::ContentId rawIdentity;
    std::string localBytes; // local writer only
    std::string projected;
};
std::optional<PairedLocalPreference> native_paired_local_preference(
    std::string_view absoluteDir, std::string_view logicalPath, const PairedNativeCurrent& current);

// Conservative target-name preflight across the entire selected batch.
bool native_paired_target_names(const std::vector<std::string>& logicalPaths);

enum class PairedCommitStatus { kApplied, kHeld, kInterrupted };
struct PairedNativeIntent {
    std::string path;
    std::optional<core::ContentId> rawBefore;
    core::ContentId rawAfter;
};
struct PairedNativeWrite {
    std::string absoluteDataRoot;
    std::string path;
    std::optional<core::ContentId> expectedPortable;
    core::ContentId incomingPortable;
    // Existing app-private backup directory; not supplied by the peer.
    std::string absoluteBackupRoot;
    std::string operationId; // local journal id, used only for fixed temp leaves
    bool groupPlanDurable{false};
};
bool native_paired_read_stage(std::string_view absolutePrivateFile, std::uint64_t limit,
    const PairedNativeCurrent& current,const PairedNativeSink& sink);
std::optional<core::ContentId> native_paired_raw_identity(std::string_view absoluteDir,
    std::string_view logicalPath,const PairedNativeCurrent& current);
using PairedNativeProducer = std::function<bool(const PairedNativeSink&)>;
using PairedArm = std::function<bool(const PairedNativeIntent&)>;

// Streams verified transfer bytes into a sibling temp, backs up existing
// content, persists the exact local before/after intent, then commits once.
// Any ambiguous interruption stays on that intent; caller must query by hash
// before replay. current also proves the stopped writer and account grant.
PairedCommitStatus native_paired_commit(const PairedNativeWrite&,
    const PairedNativeCurrent& current,const PairedNativeProducer& produce,const PairedArm& arm);

}  // namespace stsync::material
