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
#if defined(_WIN32) || defined(__linux__)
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
#if defined(_WIN32) || defined(__linux__)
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
