#pragma once

#include <cstdint>
#include <string>

#include "stsync/core/consensus.hpp"
#include "stsync/protocol/paired_sync.hpp"

namespace stsync::desktop {

struct PairedSyncRoots {
    std::string computer_mapping, computer_read_root, computer_write_root;
    std::string phone_mapping, phone_read_root, phone_write_root;
};

// Stored independently of transport staging. It identifies a particular local
// poll-owned plan, never selected from an unsolicited/replayed wire response.
struct PairedSyncHistoryTicket {
    std::string device_pair;
    std::string scope_id;
    std::string baseline_mapping_id;
    PairedSyncRoots roots;
    std::uint64_t expected_entry_revision{0};
    protocol::PairedSyncMessage request;
    bool target_is_local{false};
};

enum class PairedSyncHistoryResult {
    kAdvanced, kAlreadyConfirmed, kWrongScope, kStale, kUnproven, kNotDurable
};

// Applies one proof to a candidate copy of the baseline. A live caller can
// publish it only after saving that copy to a per-pair, per-scope durable store.
// Both end observations must be fresh and from independently bound scopes.
PairedSyncHistoryResult confirm_paired_write(
    core::Baseline& baseline, const PairedSyncHistoryTicket& active_ticket,
    const protocol::PairedSyncMessage& receipt, const core::EntrySnapshot& computer,
    const core::EntrySnapshot& phone, bool receipt_durable);

// Binds the baseline to identities instead of paths from the wire. Rotation on
// re-pair/regrant/root replacement prevents inherited deletions or choices.
std::string paired_sync_scope_id(std::string_view device_pair, const PairedSyncRoots& roots);

}  // namespace stsync::desktop
