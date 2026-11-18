#include "owned_snapshot_driver.hpp"
#include "owned_vss_capture.hpp"
#include <test_support.hpp>
#include <string>
#include <vector>

namespace {
using namespace stsync::desktop::snapshot;
using namespace stsync::desktop::detail;
namespace code = stsync::desktop::detail::vss_async_status;
struct Reply { std::uint32_t call{}; std::optional<std::uint32_t> operation{code::finished}; };
struct FakeBackend final : SnapshotTransactionBackend {
    VssRequesterStage fail{VssRequesterStage::Initial};
    std::uint32_t failure{0x80004005U};
    std::vector<Reply> replies{{}};
    std::vector<VssPropertyObservation> properties{VssPropertyObservation::Matches, VssPropertyObservation::Absent};
    std::size_t queries{}, inspections{}, stop_after_queries{999}, stop_checks{}, stop_on_check{999};
    unsigned cancels{}, deletes{}, releases{}, async_releases{}, retains{}, waits{}, captures{};
    bool trace_capture{}, stop_after_capture{}, capture_undrained{};
    std::string calls;
    std::uint32_t call(char name, VssRequesterStage stage) { calls += name; return fail == stage ? failure : 0; }
    std::uint32_t initialize() override { return call('I', VssRequesterStage::Initialize); }
    std::uint32_t start_set() override { return call('S', VssRequesterStage::StartSet); }
    std::uint32_t add_volume() override { return call('V', VssRequesterStage::AddVolume); }
    std::uint32_t begin_create() override { return call('B', VssRequesterStage::BeginCreate); }
    std::uint32_t cancel() override { ++cancels; calls += 'C'; return 0; }
    std::uint32_t query(std::optional<std::uint32_t>& out) override {
        calls += 'Q'; STSYNC_CHECK(queries < replies.size());
        const auto reply = replies[queries++]; out = reply.operation; return reply.call;
    }
    void release_drained_async() override { ++async_releases; calls += 'F'; }
    VssPropertyObservation inspect() override {
        calls += 'P'; STSYNC_CHECK(inspections < properties.size()); return properties[inspections++];
    }
    SnapshotCaptureOutcome capture_verified_snapshot() override {
        ++captures;
        if (trace_capture) calls += 'X';
        return {fail == VssRequesterStage::Capture ? failure : 0, !capture_undrained};
    }
    std::uint32_t abort_backup() override { return call('A', VssRequesterStage::Abort); }
    std::uint32_t delete_owned_snapshot() override { ++deletes; return call('D', VssRequesterStage::Delete); }
    void release_components() override { ++releases; calls += 'R'; }
    void retain_uncertain_resources() override { ++retains; calls += 'K'; }
    std::optional<VssAsyncStopRequest> stop_reason() override {
        return ++stop_checks >= stop_on_check || queries >= stop_after_queries || (stop_after_capture && captures) ? std::optional{VssAsyncStopRequest::UserCancelled} : std::nullopt;
    }
    void wait_before_poll() override { ++waits; }
};
}
STSYNC_TEST(vss_requester_success_is_drained_inspected_aborted_and_precisely_cleaned) {
    FakeBackend backend;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVBQFPADPR"));
    STSYNC_CHECK(result.creation_finished && result.metadata_matched && result.cleanup_confirmed);
    STSYNC_CHECK(!result.retained_for_reconciliation);
    STSYNC_CHECK_EQ(result.stage, VssRequesterStage::Done);
}
STSYNC_TEST(vss_requester_initialization_failure_never_starts_snapshot) {
    FakeBackend backend; backend.fail = VssRequesterStage::Initialize;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("IR"));
    STSYNC_CHECK_EQ(result.failed_stage, VssRequesterStage::Initialize);
    STSYNC_CHECK(!result.cleanup_confirmed);
}
STSYNC_TEST(vss_requester_sync_failure_after_start_is_retained_not_retried) {
    for (auto stage : {VssRequesterStage::StartSet, VssRequesterStage::AddVolume, VssRequesterStage::BeginCreate}) {
        FakeBackend backend; backend.fail = stage;
        const auto result = run_snapshot_transaction(backend);
        STSYNC_CHECK(result.retained_for_reconciliation);
        STSYNC_CHECK_EQ(result.failed_stage, stage);
        STSYNC_CHECK_EQ(backend.deletes, 0U);
        STSYNC_CHECK_EQ(backend.releases, 0U);
        STSYNC_CHECK_EQ(backend.queries, 0U);
    }
}
STSYNC_TEST(vss_requester_pre_cancel_never_starts_snapshot) {
    FakeBackend backend; backend.stop_after_queries = 0;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("IR"));
    STSYNC_CHECK(result.stop_requested);
}
STSYNC_TEST(vss_requester_cancel_drains_late_finish_before_release_or_cleanup) {
    FakeBackend backend;
    backend.replies = {{0, code::pending}, {0, code::pending}, {0, code::finished}};
    backend.stop_after_queries = 1;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVBQCQQFPADPR"));
    STSYNC_CHECK_EQ(backend.cancels, 1U);
    STSYNC_CHECK_EQ(backend.waits, 2U);
    STSYNC_CHECK(!result.creation_finished);
    STSYNC_CHECK(result.stop_requested && result.cleanup_confirmed);
}
STSYNC_TEST(vss_requester_query_error_does_not_release_until_terminal) {
    FakeBackend backend;
    backend.replies = {{backend.failure, code::finished}, {0, code::pending}, {0, code::cancelled}};
    backend.properties = {VssPropertyObservation::Absent};
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVBQCQQFPAR"));
    STSYNC_CHECK(!result.creation_finished);
    STSYNC_CHECK(result.cleanup_confirmed);
    STSYNC_CHECK_EQ(result.hresult, backend.failure);
    STSYNC_CHECK_EQ(backend.deletes, 0U);
}
STSYNC_TEST(vss_requester_missing_query_output_is_not_terminal) {
    FakeBackend backend;
    backend.replies = {{0, {}}, {0, code::finished}};
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.queries, 2U);
    STSYNC_CHECK_EQ(backend.cancels, 1U);
    STSYNC_CHECK(!result.creation_finished);
}
STSYNC_TEST(vss_requester_wrong_snapshot_or_query_unknown_never_deletes) {
    for (auto observation : {VssPropertyObservation::Rejected, VssPropertyObservation::Unknown}) {
        FakeBackend backend; backend.properties = {observation};
        const auto result = run_snapshot_transaction(backend);
        STSYNC_CHECK_EQ(backend.calls, std::string("ISVBQFPAK"));
        STSYNC_CHECK(result.retained_for_reconciliation);
        STSYNC_CHECK_EQ(backend.deletes, 0U);
        STSYNC_CHECK_EQ(backend.releases, 0U);
    }
}
STSYNC_TEST(vss_requester_abort_failure_retains_without_delete) {
    FakeBackend backend; backend.fail = VssRequesterStage::Abort;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK(result.retained_for_reconciliation);
    STSYNC_CHECK_EQ(result.failed_stage, VssRequesterStage::Abort);
    STSYNC_CHECK_EQ(backend.deletes, 0U);
    STSYNC_CHECK_EQ(backend.releases, 0U);
}
STSYNC_TEST(vss_requester_failed_delete_reply_is_reconciled_without_retry) {
    FakeBackend backend; backend.fail = VssRequesterStage::Delete;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK(result.cleanup_confirmed);
    STSYNC_CHECK_EQ(result.failed_stage, VssRequesterStage::Delete);
    STSYNC_CHECK_EQ(backend.deletes, 1U);
    STSYNC_CHECK_EQ(backend.releases, 1U);
}
STSYNC_TEST(vss_requester_still_present_or_unknown_after_delete_is_retained) {
    for (auto observation : {VssPropertyObservation::Matches, VssPropertyObservation::Rejected, VssPropertyObservation::Unknown}) {
        FakeBackend backend; backend.properties[1] = observation;
        const auto result = run_snapshot_transaction(backend);
        STSYNC_CHECK(result.retained_for_reconciliation);
        STSYNC_CHECK(!result.cleanup_confirmed);
        STSYNC_CHECK_EQ(backend.deletes, 1U);
        STSYNC_CHECK_EQ(backend.releases, 0U);
    }
}
STSYNC_TEST(vss_requester_absence_after_success_is_not_valid_source) {
    FakeBackend backend; backend.properties = {VssPropertyObservation::Absent};
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK(result.cleanup_confirmed);
    STSYNC_CHECK(!result.metadata_matched);
    STSYNC_CHECK_EQ(result.failed_stage, VssRequesterStage::Inspect);
    STSYNC_CHECK_EQ(backend.deletes, 0U);
}
#ifndef _WIN32
STSYNC_TEST(vss_requester_native_is_unsupported_on_linux_without_filesystem_access) {
    std::atomic_bool stop{};
    const auto result = run_owned_vss_capture(
        L"not-a-real-path", stop, std::chrono::steady_clock::now(), {}, {}, {});
    STSYNC_CHECK_EQ(result.hresult, 0x80004001U);
    STSYNC_CHECK(!result.creation_finished && !result.cleanup_confirmed);
}
#endif

STSYNC_TEST(vss_requester_cancel_after_set_aborts_without_beginning_creation) {
    FakeBackend backend; backend.stop_on_check = 2;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVAR"));
    STSYNC_CHECK(result.stop_requested && result.cleanup_confirmed);
    STSYNC_CHECK_EQ(backend.queries, 0U);
}
STSYNC_TEST(vss_requester_abort_failure_before_creation_is_retained) {
    FakeBackend backend; backend.stop_on_check = 2; backend.fail = VssRequesterStage::Abort;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVAK"));
    STSYNC_CHECK(result.retained_for_reconciliation);
    STSYNC_CHECK(!result.cleanup_confirmed);
}

STSYNC_TEST(vss_requester_capture_occurs_only_between_verified_snapshot_and_cleanup) {
    FakeBackend backend; backend.trace_capture = true;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVBQFPXADPR"));
    STSYNC_CHECK(result.capture_attempted && result.capture_succeeded && result.cleanup_confirmed);
}
STSYNC_TEST(vss_requester_capture_failure_still_precisely_cleans_snapshot) {
    FakeBackend backend; backend.fail = VssRequesterStage::Capture;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(result.failed_stage, VssRequesterStage::Capture);
    STSYNC_CHECK(result.capture_attempted && !result.capture_succeeded && result.cleanup_confirmed);
    STSYNC_CHECK_EQ(backend.deletes, 1U);
}
STSYNC_TEST(vss_requester_no_capture_after_stop_or_unqualified_snapshot) {
    for (bool stopped : {false, true}) {
        FakeBackend backend;
        if (stopped) { backend.stop_after_queries = 1; }
        else { backend.properties = {VssPropertyObservation::Rejected}; }
        const auto result = run_snapshot_transaction(backend);
        STSYNC_CHECK(!result.capture_attempted);
        STSYNC_CHECK_EQ(backend.captures, 0U);
    }
}
STSYNC_TEST(vss_requester_late_cancel_after_capture_survives_cleanup) {
    FakeBackend backend; backend.stop_after_capture = true;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK(result.capture_succeeded && result.stop_requested && result.cleanup_confirmed);
}

STSYNC_TEST(vss_requester_unknown_source_drain_forbids_abort_delete_release) {
    FakeBackend backend; backend.trace_capture = true; backend.capture_undrained = true;
    const auto result = run_snapshot_transaction(backend);
    STSYNC_CHECK_EQ(backend.calls, std::string("ISVBQFPXK"));
    STSYNC_CHECK(result.retained_for_reconciliation && !result.cleanup_confirmed && !result.capture_succeeded);
    STSYNC_CHECK_EQ(backend.deletes, 0U);
    STSYNC_CHECK_EQ(backend.releases, 0U);
}


STSYNC_TEST(vss_journal_failure_preserves_first_fault_and_denies_completion) {
    for(const auto stage:{VssRequesterStage::Capture,VssRequesterStage::Inspect,VssRequesterStage::Initial}){
        SnapshotTransactionResult result;result.cleanup_confirmed=true;
        result.failed_stage=stage;result.hresult=stage==VssRequesterStage::Inspect?0:0x80004004U;
        const auto original=result.hresult;
        result.journal_confirmation_failed();
        STSYNC_CHECK(result.failed_stage==stage&&result.hresult==original);
        STSYNC_CHECK(!result.cleanup_confirmed&&result.retained_for_reconciliation);
    }
    SnapshotTransactionResult otherwiseSuccessful;otherwiseSuccessful.cleanup_confirmed=true;
    otherwiseSuccessful.journal_confirmation_failed();
    STSYNC_CHECK(otherwiseSuccessful.failed_stage==VssRequesterStage::ConfirmAbsent);
    STSYNC_CHECK(otherwiseSuccessful.hresult==0x80004005U);
    STSYNC_CHECK(!otherwiseSuccessful.cleanup_confirmed&&otherwiseSuccessful.retained_for_reconciliation);
}
