#include "owned_snapshot_driver.hpp"

namespace stsync::desktop::snapshot {
SnapshotTransactionResult run_snapshot_transaction(SnapshotTransactionBackend& backend) {
    using namespace detail;
    SnapshotTransactionResult result;
    auto fault = [&](VssRequesterStage stage, std::uint32_t hr) {
        if (result.failed_stage == VssRequesterStage::Initial) {
            result.failed_stage = stage; result.hresult = hr;
        }
    };
    auto retain = [&]() {
        backend.retain_uncertain_resources();
        result.retained_for_reconciliation = true;
        result.stage = VssRequesterStage::Retained;
        return result;
    };
    auto release = [&]() {
        result.stage = VssRequesterStage::Release;
        backend.release_components();
        result.stage = VssRequesterStage::Done;
        return result;
    };
    result.stage = VssRequesterStage::Initialize;
    const auto initialized = backend.initialize();
    if (initialized != 0) {
        fault(result.stage, initialized);
        return release(); // No snapshot/async operation has been requested.
    }
    if (backend.stop_reason()) {
        result.stop_requested = true;
        return release();
    }
    result.stage = VssRequesterStage::StartSet;
    auto hr = backend.start_set();
    if (hr != 0) { fault(result.stage, hr); return retain(); }
    result.stage = VssRequesterStage::AddVolume;
    hr = backend.add_volume();
    if (hr != 0) { fault(result.stage, hr); return retain(); }
    result.stage = VssRequesterStage::BeginCreate;
    // If already stopped, no creation is issued; the acquired set still needs
    // AbortBackup before its requester can be released.
    const auto early_stop = backend.stop_reason();
    if (early_stop) {
        result.stop_requested = true;
        result.stage = VssRequesterStage::Abort;
        hr = backend.abort_backup();
        if (hr != 0) { fault(result.stage, hr); return retain(); }
        result.cleanup_confirmed = true; // No DoSnapshotSet was ever issued.
        return release();
    }
    hr = backend.begin_create();
    if (hr != 0) { fault(result.stage, hr); return retain(); }
    result.stage = VssRequesterStage::Drain;
    VssAsyncCompletion async;
    while (async.needs_query()) {
        if (const auto stop = backend.stop_reason()) {
            result.stop_requested = true;
            async.request_stop(*stop);
        }
        if (async.claim_cancel_attempt()) async.observe_cancel(backend.cancel());
        std::optional<std::uint32_t> output;
        const auto query = backend.query(output);
        async.observe_query(query, output);
        if (async.claim_cancel_attempt()) async.observe_cancel(backend.cancel());
        if (async.needs_query()) backend.wait_before_poll();
    }
    result.creation_finished = async.may_inspect_result();
    if (!result.creation_finished) fault(VssRequesterStage::Drain,
        async.first_error_hresult().value_or(async.terminal_hresult().value_or(0)));
    backend.release_drained_async();
    // A late local stop must not turn successful completion into usability.
    if (backend.stop_reason()) result.stop_requested = true;
    result.stage = VssRequesterStage::Inspect;
    const auto observation = backend.inspect();
    result.metadata_matched = observation == VssPropertyObservation::Matches;
    if (!result.metadata_matched) fault(result.stage, 0);
    if (result.metadata_matched && result.creation_finished && !result.stop_requested) {
        result.stage = VssRequesterStage::Capture;
        result.capture_attempted = true;
        const auto captured = backend.capture_verified_snapshot();
        result.capture_succeeded = captured.hresult == 0 && captured.resources_drained;
        if (!result.capture_succeeded) fault(result.stage, captured.hresult);
        if (!captured.resources_drained) return retain();
        if (backend.stop_reason()) result.stop_requested = true;
    }

    result.stage = VssRequesterStage::Abort;
    hr = backend.abort_backup();
    if (hr != 0) { fault(result.stage, hr); return retain(); }
    if (observation == VssPropertyObservation::Absent) {
        result.cleanup_confirmed = true;
        return release();
    }
    if (!result.metadata_matched) return retain();
    result.stage = VssRequesterStage::Delete;
    hr = backend.delete_owned_snapshot();
    if (hr != 0) fault(result.stage, hr);
    // A failed delete reply can have taken effect; reconcile exactly once,
    // never repeat deletion and never broaden to a set/volume/all snapshots.
    result.stage = VssRequesterStage::ConfirmAbsent;
    if (backend.inspect() != VssPropertyObservation::Absent) {
        fault(result.stage, 0);
        return retain();
    }
    result.cleanup_confirmed = true;
    return release();
}
} // namespace stsync::desktop::snapshot

