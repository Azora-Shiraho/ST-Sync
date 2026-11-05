#pragma once

// Include once in runtime_tests.cpp. All process probes are read-only: these
// cases inspect this test host and an unavailable PID, never start a tavern or
// terminate a process. No profile or run-store files are modified.
#include <test_support.hpp>

#include "engine/run_state.hpp"
#include "runtime/managed_process_probe.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#if defined(__linux__)
#include <cerrno>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace stsync::desktop::test::recovery_process_detail {

inline RunRecord stopped_record() {
    RunRecord record;
    record.instance_id = "recovery-instance";
    record.generation = 4;
    record.intent_version = 7;
    record.started_utc = "2026-11-05T01:00:00Z";
    record.stopped_utc = "2026-11-05T01:01:00Z";
    record.process.pid = 1234;
    record.process.creation_time_ticks = 5678;
    record.process.platform = "windows";
    return record;
}

inline RunIntentState stopped_intent() {
    RunIntentState intent;
    intent.intent = RunIntent::kStopped;
    intent.intent_version = 8;
    intent.last_generation = 4;
    intent.updated_utc = "2026-11-05T01:00:59Z";
    return intent;
}

inline bool matches(const RunIntentState& intent, const RunRecord& record) {
    return stopped_run_record_matches_intent("recovery-instance", intent, record);
}

}  // namespace stsync::desktop::test::recovery_process_detail

STSYNC_TEST(recovery_process_accepts_consistent_stopped_receipt_without_mutating_it) {
    using namespace stsync::desktop;
    using namespace stsync::desktop::test::recovery_process_detail;
    auto intent = stopped_intent();
    auto record = stopped_record();
    const auto intent_before = run_intent_to_json(intent);
    const auto record_before = run_record_to_json(record);
    STSYNC_CHECK(matches(intent, record));
    STSYNC_CHECK(run_intent_to_json(intent) == intent_before);
    STSYNC_CHECK(run_record_to_json(record) == record_before);

    // A repeated stop can advance the intent after this stop receipt was saved.
    ++intent.intent_version;
    intent.updated_utc = "2026-11-05T01:02:00Z";
    STSYNC_CHECK(matches(intent, record));
    // An immediate start/stop in the same timestamp second is also valid.
    record.stopped_utc = record.started_utc;
    intent.updated_utc = record.started_utc;
    STSYNC_CHECK(matches(intent, record));
}

STSYNC_TEST(recovery_process_rejects_stale_or_inconsistent_intent_and_generation) {
    using namespace stsync::desktop;
    using namespace stsync::desktop::test::recovery_process_detail;
    const auto good_intent = stopped_intent();
    const auto good_record = stopped_record();
    STSYNC_CHECK(!stopped_run_record_matches_intent("", good_intent, good_record));
    STSYNC_CHECK(!stopped_run_record_matches_intent("different-instance", good_intent, good_record));
    STSYNC_CHECK(!matches({}, good_record));

    auto intent = good_intent;
    intent.intent = RunIntent::kRunning;
    STSYNC_CHECK(!matches(intent, good_record));
    intent.intent = static_cast<RunIntent>(2);
    STSYNC_CHECK(!matches(intent, good_record));
    intent = good_intent;
    intent.intent_version = good_record.intent_version;
    STSYNC_CHECK(!matches(intent, good_record));
    intent.intent_version = good_record.intent_version - 1;
    STSYNC_CHECK(!matches(intent, good_record));
    intent = good_intent;
    ++intent.last_generation;
    STSYNC_CHECK(!matches(intent, good_record));
    intent.last_generation = good_record.generation - 1;
    STSYNC_CHECK(!matches(intent, good_record));
    intent = good_intent;
    intent.intent_version = std::numeric_limits<std::uint64_t>::max();
    STSYNC_CHECK(!matches(intent, good_record));

    auto record = good_record;
    record.intent_version = 0;
    STSYNC_CHECK(!matches(good_intent, record));
    record = good_record;
    record.generation = 0;
    intent = good_intent;
    intent.last_generation = 0;
    STSYNC_CHECK(!matches(intent, record));
    record.generation = std::numeric_limits<std::uint64_t>::max();
    intent.last_generation = record.generation;
    STSYNC_CHECK(!matches(intent, record));
}

STSYNC_TEST(recovery_process_rejects_missing_identity_and_noncanonical_stop_time) {
    using namespace stsync::desktop;
    using namespace stsync::desktop::test::recovery_process_detail;
    const auto good_intent = stopped_intent();
    const auto good_record = stopped_record();
    auto record = good_record;
    record.process.pid = 0;
    STSYNC_CHECK(!matches(good_intent, record));
    record = good_record;
    record.process.creation_time_ticks = 0;
    STSYNC_CHECK(!matches(good_intent, record));
    record.process.creation_time_ticks = std::numeric_limits<std::uint64_t>::max();
    STSYNC_CHECK(!matches(good_intent, record));
    record = good_record;
    record.process.platform.clear();
    STSYNC_CHECK(!matches(good_intent, record));

    constexpr std::string_view invalid_times[] = {
        "", "stopped", "2026-11-05T01:01:00", "2026-11-05T01:01:00+00:00",
        "2026-11-05T01:01:00.000Z", "2026-11-05T01:01:00Zjunk",
        "2026-11-05T24:00:00Z", "2026-11-05T01:60:00Z", "2026-11-05T01:01:60Z",
        "2026-00-05T01:01:00Z", "2026-13-05T01:01:00Z", "2026-11-00T01:01:00Z",
        "2026-11-31T01:01:00Z", "2026-02-29T01:01:00Z", "2100-02-29T01:01:00Z",
        "0000-11-05T01:01:00Z", "202x-11-05T01:01:00Z", "2026-11-05t01:01:00z"};
    for (const auto timestamp : invalid_times) {
        record = good_record;
        record.stopped_utc = timestamp;
        STSYNC_CHECK(!matches(good_intent, record));
        record = good_record;
        record.started_utc = timestamp;
        STSYNC_CHECK(!matches(good_intent, record));
        auto intent = good_intent;
        intent.updated_utc = timestamp;
        STSYNC_CHECK(!matches(intent, good_record));
    }
    record = good_record;
    record.stopped_utc = "2026-11-05T00:59:59Z";
    STSYNC_CHECK(!matches(good_intent, record));
    auto intent = good_intent;
    intent.updated_utc = "2026-11-05T00:59:59Z";
    STSYNC_CHECK(!matches(intent, good_record));

    for (const auto timestamp : {"2024-02-29T01:01:00Z", "2000-02-29T01:01:00Z"}) {
        record = good_record;
        record.started_utc = timestamp;
        record.stopped_utc = timestamp;
        intent = good_intent;
        intent.updated_utc = timestamp;
        STSYNC_CHECK(matches(intent, record));
    }
}

STSYNC_TEST(recovery_process_strict_probe_keeps_incomplete_and_unsupported_identity_unknown) {
    using namespace stsync::desktop;
    STSYNC_CHECK(probe_managed_process({}) == ManagedProcessState::Unknown);
    RunRecordIdentity identity;
    identity.pid = 1;
    identity.creation_time_ticks = 1;
    identity.platform = "unsupported-platform";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#if defined(_WIN32) || defined(__linux__)
    identity = current_process_identity();
    STSYNC_CHECK(identity.present());
    identity.creation_time_ticks = 0;
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
    identity = current_process_identity();
    identity.platform.clear();
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
    identity.platform = "macos";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#else
    identity.platform = "macos";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#endif
#if defined(__linux__)
    identity.platform = "linux";
    identity.pid = std::numeric_limits<std::uint32_t>::max();
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#endif
}

STSYNC_TEST(recovery_process_strict_probe_reads_host_and_detects_reused_identity) {
    using namespace stsync::desktop;
#if defined(_WIN32) || defined(__linux__)
    const auto self = current_process_identity();
    STSYNC_CHECK(self.present());
    STSYNC_CHECK(self.creation_time_ticks != 0);
    STSYNC_CHECK(probe_managed_process(self) == ManagedProcessState::MatchingLive);
    auto old = self;
    old.creation_time_ticks = self.creation_time_ticks == std::numeric_limits<std::uint64_t>::max()
        ? self.creation_time_ticks - 1 : self.creation_time_ticks + 1;
    STSYNC_CHECK(probe_managed_process(old) == ManagedProcessState::ProvenGone);
    STSYNC_CHECK(probe_managed_process(self) == ManagedProcessState::MatchingLive);
#else
    RunRecordIdentity identity;
    identity.pid = 1;
    identity.creation_time_ticks = 1;
    identity.platform = "macos";
    STSYNC_CHECK(probe_managed_process(identity) == ManagedProcessState::Unknown);
#endif
}

STSYNC_TEST(recovery_process_strict_probe_only_proves_missing_pid_when_os_confirms) {
    using namespace stsync::desktop;
#if defined(_WIN32)
    RunRecordIdentity missing;
    missing.pid = 0xfffffffeU;
    missing.creation_time_ticks = 1;
    missing.platform = "windows";
    STSYNC_CHECK(probe_managed_process(missing) == ManagedProcessState::ProvenGone);
#elif defined(__linux__)
    RunRecordIdentity missing;
    missing.pid = static_cast<std::uint32_t>(std::numeric_limits<int>::max());
    missing.creation_time_ticks = 1;
    missing.platform = "linux";
    // Old kernels, denied syscalls and unsupported PID lookups must not turn an
    // absent /proc file into proof. Test the platform's actual available branch.
    bool kernel_confirms_absence = false;
#if defined(SYS_pidfd_open)
    const long descriptor = syscall(SYS_pidfd_open, static_cast<int>(missing.pid), 0U);
    if (descriptor >= 0) close(static_cast<int>(descriptor));
    else kernel_confirms_absence = errno == ESRCH;
#endif
    const auto observed = probe_managed_process(missing);
    STSYNC_CHECK(observed == (kernel_confirms_absence ? ManagedProcessState::ProvenGone
                                                    : ManagedProcessState::Unknown));
#else
    RunRecordIdentity missing;
    missing.pid = 1;
    missing.creation_time_ticks = 1;
    missing.platform = "macos";
    STSYNC_CHECK(probe_managed_process(missing) == ManagedProcessState::Unknown);
#endif
}
