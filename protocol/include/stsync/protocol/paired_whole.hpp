#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "stsync/protocol/messages.hpp"

namespace stsync::protocol {

inline constexpr std::string_view kPairedWholeCapability = capability::kPairedWhole;
inline constexpr std::string_view kPairedWholePolicy = "tavern.instance-portable.v1";
inline constexpr std::size_t kPairedWholeEntriesPage = 24;
inline constexpr std::size_t kPairedWholeRosterLimit = 256;

enum class PairedWholeOp { kOpen, kRoster, kScan, kPage, kSeal, kResultQuery, kResult, kReject };
struct PairedWholeBinding {
    std::string pcMapping, pcRoot, phoneMapping, phoneRoot;
    bool operator==(const PairedWholeBinding&) const = default;
};
struct PairedWholeRow {
    std::string path, digest;
    std::uint64_t size{};
    bool operator==(const PairedWholeRow&) const = default;
};
struct PairedWholeMessage {
    ControlEnvelope envelope;
    PairedWholeOp op{PairedWholeOp::kOpen};
    std::string id; // fresh request UUID (response echoes), not the job ID
    std::string job;
    std::uint64_t generation{};
    PairedWholeBinding binding;
    std::string snapshot; // paged inventory identity; empty on first scan request
    std::uint32_t offset{}, total{}, held{};
    std::vector<std::string> accounts;
    std::vector<PairedWholeRow> entries;
    std::string pcFinal, phoneFinal; // independent final manifests
    std::string outcome, reason;
    bool includeCache{false}; // host-controlled unfiltered full sync flag on kScan
};

// These are nested task-control extensions, not a fallback form of the old
// directory manifest. Caller enforces TLS, paired peer, scope and lifecycle.
bool paired_whole_response(PairedWholeOp op);
JsonValue paired_whole_to_json(const PairedWholeMessage&);
bool paired_whole_from_json(const JsonValue&, MessageType, PairedWholeMessage&);

std::string paired_whole_inventory_id(const PairedWholeBinding& binding, bool phone,
    const std::vector<std::string>& matchedAccounts, const std::vector<PairedWholeRow>& entries,
    std::uint32_t held);

} // namespace stsync::protocol
