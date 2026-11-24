#include "engine/paired_sync_history.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;

std::string paired_sync_scope_id(std::string_view device_pair, const PairedSyncRoots& roots) {
    const std::string_view components[]{
        "paired-sync-v1", device_pair,
        roots.computer_mapping, roots.computer_read_root, roots.computer_write_root,
        roots.phone_mapping, roots.phone_read_root, roots.phone_write_root};
    p::JsonArray ids;
    for (const auto id : components) {
        if (id.empty() || id.size() > 512) return {};
        ids.push_back(p::JsonValue::string(std::string(id)));
    }
    const auto bytes = p::write_canonical(p::JsonValue::array(std::move(ids)));
    return core::ContentDigest::from_bytes(bytes).hex;
}

PairedSyncHistoryResult confirm_paired_write(
    core::Baseline& baseline, const PairedSyncHistoryTicket& ticket,
    const p::PairedSyncMessage& receipt, const core::EntrySnapshot& computer,
    const core::EntrySnapshot& phone, bool receipt_durable) {
    if (ticket.device_pair.empty() || ticket.scope_id.empty() || ticket.baseline_mapping_id.empty() ||
        baseline.device_pair != ticket.device_pair || baseline.scope_id != ticket.scope_id ||
        baseline.mapping_id != ticket.baseline_mapping_id) return PairedSyncHistoryResult::kWrongScope;
    if ((ticket.request.op != p::PairedSyncOp::kApply && ticket.request.op != p::PairedSyncOp::kQuery) ||
        receipt.status != p::PairedSyncStatus::kApplied ||
        !p::paired_sync_receipt_matches(ticket.request, receipt))
        return PairedSyncHistoryResult::kUnproven;
    if (!receipt_durable) return PairedSyncHistoryResult::kNotDurable;
    const auto& binding = ticket.request.binding;
    // Verify ordered root binding; swapping the destination does not preserve
    // either an authorized operation or the meaning of a prior baseline.
    const auto& roots = ticket.roots;
    const bool direction_matches = ticket.target_is_local
        ? binding.mapping_id == roots.phone_mapping && binding.source_root_id == roots.phone_read_root &&
          binding.target_mapping_id == roots.computer_mapping && binding.target_root_id == roots.computer_write_root
        : binding.mapping_id == roots.computer_mapping && binding.source_root_id == roots.computer_read_root &&
          binding.target_mapping_id == roots.phone_mapping && binding.target_root_id == roots.phone_write_root;
    if (!direction_matches || ticket.scope_id != paired_sync_scope_id(ticket.device_pair, roots))
        return PairedSyncHistoryResult::kWrongScope;
    const auto& content = *binding.content;  // codec requires content for apply/query
    if (!core::same_observed_content(computer, phone) || !computer.has_identity() ||
        computer.content.size_bytes != content.size || computer.content.digest.qualified() != content.digest)
        return PairedSyncHistoryResult::kUnproven;

    const auto* entry = baseline.find(binding.path);
    if (entry && entry->last_task_id == binding.operation_id &&
        entry->state == core::EntryState::kPresent && entry->content.same_content(computer.content))
        return PairedSyncHistoryResult::kAlreadyConfirmed;
    if (ticket.expected_entry_revision != (entry ? entry->revision : 0))
        return PairedSyncHistoryResult::kStale;
    if (entry && entry->state == core::EntryState::kPresent && entry->content.same_content(computer.content))
        return PairedSyncHistoryResult::kAlreadyConfirmed;

    core::TaskResultSet result;
    result.task_id = binding.operation_id;
    result.device_pair = ticket.device_pair;
    result.mapping_id = ticket.baseline_mapping_id;
    result.generation = binding.generation;
    result.items.push_back({binding.path, core::VerificationOutcome::kDeployed, computer, {}});
    const auto changes = core::apply_task_result(baseline, result);
    if (changes.size() != 1 || (changes[0].outcome != core::ConsensusOutcome::kAdded &&
        changes[0].outcome != core::ConsensusOutcome::kUpdated)) return PairedSyncHistoryResult::kUnproven;
    return PairedSyncHistoryResult::kAdvanced;
}
}  // namespace stsync::desktop
