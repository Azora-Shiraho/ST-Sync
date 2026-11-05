#include <test_support.hpp>

#include "runtime/managed_process_probe.hpp"
#include <limits>

using namespace stsync::desktop;

STSYNC_TEST(managed_process_probe_rejects_incomplete_or_foreign_identity) {
    STSYNC_CHECK(probe_managed_process({}) == ManagedProcessState::Unknown);
    RunRecordIdentity identity;
    identity.pid = 1;
    identity.creation_time_ticks = 1;
    identity.platform = "unsupported-platform";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
    identity = current_process_identity();
    STSYNC_CHECK(identity.present());
    identity.creation_time_ticks = 0;
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
    identity = current_process_identity();
    identity.pid = 0;
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
    identity = current_process_identity();
    identity.platform.clear();
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
    identity.platform = "unsupported-platform";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#endif
}

STSYNC_TEST(managed_process_probe_reads_self_and_distinguishes_creation_generation) {
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)
    auto identity = current_process_identity();
    STSYNC_CHECK(identity.present());
    STSYNC_CHECK(identity.creation_time_ticks != 0);
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::MatchingLive);
    identity.creation_time_ticks = identity.creation_time_ticks == std::numeric_limits<std::uint64_t>::max()
        ? identity.creation_time_ticks - 1 : identity.creation_time_ticks + 1;
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::ProvenGone);
    // A stale generation observation must not affect the actual current process.
    STSYNC_CHECK(probe_managed_process(current_process_identity()) == ManagedProcessState::MatchingLive);
#else
    RunRecordIdentity identity;
    identity.pid = 1;
    identity.creation_time_ticks = 1;
    identity.platform = "macos";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#endif
}

#include "engine/macos_process_identity.hpp"
#include <cerrno>

STSYNC_TEST(macos_process_query_result_requires_full_snapshot_or_independent_absence) {
    constexpr int expected = 136;
    for (const auto error : {0, ESRCH, EPERM, EACCES, EINVAL, EIO}) {
        STSYNC_CHECK(classify_macos_query_result(expected, expected, error) == MacosQueryClass::kSnapshot);
        STSYNC_CHECK(classify_macos_query_result(expected - 1, expected, error) == MacosQueryClass::kUnknown);
        STSYNC_CHECK(classify_macos_query_result(expected + 1, expected, error) == MacosQueryClass::kUnknown);
        STSYNC_CHECK(classify_macos_query_result(-1, expected, error) == MacosQueryClass::kUnknown);
        STSYNC_CHECK(classify_macos_query_result(0, expected, error) ==
            (error == ESRCH ? MacosQueryClass::kNeedsAbsenceCheck : MacosQueryClass::kUnknown));
        STSYNC_CHECK(!macos_absence_confirmed(0, error));
        STSYNC_CHECK(macos_absence_confirmed(-1, error) == (error == ESRCH));
    }
    STSYNC_CHECK(classify_macos_query_result(0, 0, 0) == MacosQueryClass::kUnknown);
}

STSYNC_TEST(macos_process_evidence_validates_pid_time_and_native_state) {
    MacosProcessEvidence facts;
    facts.complete_snapshot = true; facts.pid = 123;
    facts.start_seconds = 1234; facts.start_microseconds = 567890;
    for (const auto state : {MacosProcessState::kRunning, MacosProcessState::kSleeping, MacosProcessState::kStopped}) {
        facts.state = state;
        const auto result = reduce_macos_process_evidence(123, facts);
        STSYNC_CHECK(result.kind == MacosObservationKind::kAlive);
        STSYNC_CHECK_EQ(result.creation_time_ticks, 1234567890ULL);
    }
    facts.state = MacosProcessState::kZombie;
    STSYNC_CHECK(reduce_macos_process_evidence(123, facts).kind == MacosObservationKind::kExited);
    for (const auto state : {MacosProcessState::kStarting, MacosProcessState::kUnknown}) {
        facts.state = state;
        STSYNC_CHECK(reduce_macos_process_evidence(123, facts).kind == MacosObservationKind::kUnknown);
    }
    facts.state = MacosProcessState::kRunning;
    STSYNC_CHECK(reduce_macos_process_evidence(124, facts).kind == MacosObservationKind::kUnknown);
    STSYNC_CHECK(reduce_macos_process_evidence(0, facts).kind == MacosObservationKind::kUnknown);
    STSYNC_CHECK(reduce_macos_process_evidence(std::numeric_limits<std::uint32_t>::max(), facts).kind == MacosObservationKind::kUnknown);
    facts.start_microseconds = 1000000;
    STSYNC_CHECK(reduce_macos_process_evidence(123, facts).kind == MacosObservationKind::kUnknown);
    facts.start_microseconds = 1; facts.start_seconds = std::numeric_limits<std::uint64_t>::max();
    STSYNC_CHECK(reduce_macos_process_evidence(123, facts).kind == MacosObservationKind::kUnknown);
    facts.start_microseconds = 0; facts.start_seconds = 0;
    STSYNC_CHECK(reduce_macos_process_evidence(123, facts).kind == MacosObservationKind::kUnknown);
}

STSYNC_TEST(macos_process_evidence_unknown_and_absence_never_invent_identity) {
    MacosProcessEvidence facts;
    // Partial/native-denied results cannot become live from leftover fields.
    facts.pid = 123; facts.start_seconds = 4; facts.state = MacosProcessState::kRunning;
    auto result = reduce_macos_process_evidence(123, facts);
    STSYNC_CHECK(result.kind == MacosObservationKind::kUnknown && result.creation_time_ticks == 0);
    facts.absence_confirmed = true;
    result = reduce_macos_process_evidence(123, facts);
    STSYNC_CHECK(result.kind == MacosObservationKind::kExited && result.creation_time_ticks == 0);
    STSYNC_CHECK(reduce_macos_process_evidence(0, facts).kind == MacosObservationKind::kUnknown);
    facts.complete_snapshot = true; facts.pid = 456;
    STSYNC_CHECK(reduce_macos_process_evidence(123, facts).kind == MacosObservationKind::kUnknown);
}
