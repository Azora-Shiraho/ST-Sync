#pragma once
#include "engine/vss_async_completion.hpp"
#include <cstdint>
#include <optional>

namespace stsync::desktop::snapshot {
enum class VssRequesterStage {
    Initial, Initialize, StartSet, AddVolume, BeginCreate, Drain,
    Inspect, Capture, Abort, Delete, ConfirmAbsent, Release, Done, Retained
};
enum class VssPropertyObservation { Matches, Absent, Rejected, Unknown };
struct SnapshotTransactionResult {
    VssRequesterStage stage{VssRequesterStage::Initial};
    VssRequesterStage failed_stage{VssRequesterStage::Initial};
    std::uint32_t hresult{};
    bool creation_finished{}, metadata_matched{}, stop_requested{};
    bool capture_attempted{}, capture_succeeded{};
    bool cleanup_confirmed{}, retained_for_reconciliation{};
    void journal_confirmation_failed() noexcept {
        cleanup_confirmed=false;
        retained_for_reconciliation=true;
        // A failed terminal record cannot replace the original native failure.
        if(failed_stage==VssRequesterStage::Initial&&hresult==0){
            failed_stage=VssRequesterStage::ConfirmAbsent;
            hresult=0x80004005U;
        }
    }
};
struct SnapshotCaptureOutcome {
    std::uint32_t hresult{};
    // A failed copy and an undrained source are distinct. Only confirmed drain
    // permits Abort/Delete; unknown source I/O must retain the snapshot owner.
    bool resources_drained{false};
};
// Internal resource transaction driver. The concrete native implementation owns all IDs;
// no deletion method accepts an externally supplied ID, path, or collection.
// Call success never substitutes for async completion or property verification.
class SnapshotTransactionBackend {
public:
    virtual ~SnapshotTransactionBackend() = default;
    virtual std::uint32_t initialize() = 0;
    virtual std::uint32_t start_set() = 0;
    virtual std::uint32_t add_volume() = 0;
    virtual std::uint32_t begin_create() = 0;
    virtual std::uint32_t cancel() = 0;
    virtual std::uint32_t query(std::optional<std::uint32_t>& output) = 0;
    virtual void release_drained_async() = 0;
    virtual VssPropertyObservation inspect() = 0;
    virtual SnapshotCaptureOutcome capture_verified_snapshot() = 0;
    virtual std::uint32_t abort_backup() = 0;
    virtual std::uint32_t delete_owned_snapshot() = 0;
    virtual void release_components() = 0;
    virtual void retain_uncertain_resources() = 0;
    virtual std::optional<detail::VssAsyncStopRequest> stop_reason() = 0;
    virtual void wait_before_poll() = 0;
};

// Runs only on a dedicated one-shot helper worker, never UI. A deadline requests
// Cancel but DOES NOT permit abandonment: unknown async state keeps draining.
// Sync errors after StartSet are conservatively retained, not blindly retried.
// Even successful captures always remove their one snapshot before returning.
// Only the synchronous callback may create a private copy; this driver itself
// supplies no application freeze, source qualification or publication credential.
SnapshotTransactionResult run_snapshot_transaction(SnapshotTransactionBackend& backend);
} // namespace stsync::desktop::snapshot

