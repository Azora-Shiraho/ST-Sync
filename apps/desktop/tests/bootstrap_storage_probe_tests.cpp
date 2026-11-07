#include "runtime/bootstrap_storage_probe.hpp"
#include "test_support.hpp"

#include <functional>
#include <limits>
#include <string>

using namespace stsync::desktop::detail;

namespace {
struct FakeStorage {
    bool valid{true}, ready{true}, read_only{false};
    std::int64_t available{4ll * 1024 * 1024 * 1024};
    std::string root{"root"}, volume{"volume"}, sub{"subvolume"};
    bool isValid() const { return valid; }
    bool isReady() const { return ready; }
    bool isReadOnly() const { return read_only; }
    std::int64_t bytesAvailable() const { return available; }
    const std::string& rootPath() const { return root; }
    const std::string& device() const { return volume; }
    const std::string& subvolume() const { return sub; }
};
using Probe = BootstrapStorageProbe<FakeStorage>;
struct Fixture {
    Probe probe;
    FakeStorage observed;
    Probe::Clock::time_point now{};
    std::uint64_t constructed{0}, refreshed{0};
    bool cancelled{false};
    bool retain_resolved_identity{false};
    std::function<void()> on_create, on_refresh;
    bool check(std::uint64_t bytes = 0, bool force = false) {
        return probe.check(bytes, force, [&] {
            ++constructed;
            if (on_create) on_create();
            return observed;
        }, [&](FakeStorage& storage) {
            ++refreshed;
            const auto identity = storage;
            storage = observed;
            if (retain_resolved_identity) {
                storage.root = identity.root;
                storage.volume = identity.volume;
                storage.sub = identity.sub;
            }
            if (on_refresh) on_refresh();
        }, [&] { return cancelled; }, now);
    }
};
}

STSYNC_TEST(bootstrap_storage_reserve_arithmetic_matches_existing_policy) {
    const auto reserve = static_cast<std::int64_t>(kBootstrapSpaceReserve);
    STSYNC_CHECK(bootstrap_snapshot_space_sufficient(reserve + 10, 10));
    STSYNC_CHECK(!bootstrap_snapshot_space_sufficient(reserve + 9, 10));
    STSYNC_CHECK(bootstrap_snapshot_space_sufficient(reserve, 0));
    STSYNC_CHECK(!bootstrap_snapshot_space_sufficient(-1, 0));
    STSYNC_CHECK(!bootstrap_snapshot_space_sufficient(0, 0));
    STSYNC_CHECK(!bootstrap_snapshot_space_sufficient(std::numeric_limits<std::int64_t>::max(),
        std::numeric_limits<std::uint64_t>::max()));
}

STSYNC_TEST(bootstrap_storage_refreshes_every_check_and_bounds_resolution_count) {
    Fixture f;
    for (std::uint64_t i = 1; i <= 65; ++i) {
        STSYNC_CHECK(f.check());
        STSYNC_CHECK_EQ(f.refreshed, i);
        STSYNC_CHECK_EQ(f.constructed, (i + 63) / 64);
    }
    // This models only the 5002-file scan's calls, not elapsed disk-copy time.
    Fixture scan;
    for (int i = 0; i < 5002; ++i) {
        STSYNC_CHECK(scan.check(1));
        STSYNC_CHECK(scan.check(32768 + 512));
    }
    STSYNC_CHECK_EQ(scan.refreshed, std::uint64_t{10004});
    STSYNC_CHECK_EQ(scan.constructed, std::uint64_t{157});
}

STSYNC_TEST(bootstrap_storage_resolution_has_monotonic_age_and_explicit_boundaries) {
    Fixture f;
    STSYNC_CHECK(f.check());
    f.now += Probe::kMaxAge - std::chrono::milliseconds(1);
    STSYNC_CHECK(f.check()); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{1});
    f.now += std::chrono::milliseconds(1);
    STSYNC_CHECK(f.check()); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{2});
    f.now -= std::chrono::milliseconds(1);
    STSYNC_CHECK(f.check()); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{3});
    for (const auto stage : {"initial_metadata", "sort_run", "sort_merge", "sort_merge_progress",
                            "index_output", "summary", "completion", "unknown_future_writer"}) {
        const auto before = f.constructed;
        STSYNC_CHECK(bootstrap_storage_resolve_boundary(stage));
        STSYNC_CHECK(f.check(0, bootstrap_storage_resolve_boundary(stage)));
        STSYNC_CHECK_EQ(f.constructed, before + 1);
    }
    for (const auto stage : {"payload", "file_metadata", "directory_metadata", "exclusion_metadata"})
        STSYNC_CHECK(!bootstrap_storage_resolve_boundary(stage));
}

STSYNC_TEST(bootstrap_storage_resolution_byte_bound_does_not_overflow) {
    Fixture f;
    STSYNC_CHECK(f.check(Probe::kMaxRequestedBytes - 2));
    STSYNC_CHECK(f.check(1)); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{1});
    STSYNC_CHECK(f.check(1)); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{2});
    STSYNC_CHECK(f.check(Probe::kMaxRequestedBytes)); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{3});
    STSYNC_CHECK(f.check()); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{4});
    STSYNC_CHECK(f.check(Probe::kMaxRequestedBytes + 1)); STSYNC_CHECK_EQ(f.constructed, std::uint64_t{5});
    STSYNC_CHECK(!f.check(std::numeric_limits<std::uint64_t>::max()));
    STSYNC_CHECK_EQ(f.constructed, std::uint64_t{6});
    STSYNC_CHECK_EQ(f.probe.bytes_available(), std::int64_t{-1});
}

STSYNC_TEST(bootstrap_storage_observes_consumption_and_release_without_cached_admission) {
    Fixture f;
    f.observed.available = static_cast<std::int64_t>(kBootstrapSpaceReserve) + 10;
    STSYNC_CHECK(f.check(10));
    // Repeated outstanding-byte checks must not consume a fictitious reservation.
    STSYNC_CHECK(f.check(10));
    f.observed.available += 20;
    STSYNC_CHECK(f.check(30));
    STSYNC_CHECK_EQ(f.probe.bytes_available(), f.observed.available);
    --f.observed.available;
    STSYNC_CHECK(!f.check(30));
    STSYNC_CHECK_EQ(f.constructed, std::uint64_t{1});
    STSYNC_CHECK_EQ(f.refreshed, std::uint64_t{4});
    f.observed.available += 100;
    STSYNC_CHECK(!f.check(1)); // A failed job cannot reuse earlier observations.
    STSYNC_CHECK_EQ(f.refreshed, std::uint64_t{4});
}

STSYNC_TEST(bootstrap_storage_bad_observations_fail_closed_at_all_query_paths) {
    for (int mode = 0; mode < 3; ++mode) {
        for (int fault = 0; fault < 5; ++fault) {
            Fixture f;
            if (mode != 0) STSYNC_CHECK(f.check());
            if (fault == 0) f.observed.valid = false;
            if (fault == 1) f.observed.ready = false;
            if (fault == 2) f.observed.read_only = true;
            if (fault == 3) f.observed.available = -1;
            if (fault == 4) f.observed.available = static_cast<std::int64_t>(kBootstrapSpaceReserve) - 1;
            STSYNC_CHECK(!f.check(0, mode == 2));
            STSYNC_CHECK_EQ(f.probe.bytes_available(), std::int64_t{-1});
            const auto before = f.refreshed;
            f.observed = FakeStorage{};
            STSYNC_CHECK(!f.check(0, true));
            STSYNC_CHECK_EQ(f.refreshed, before);
        }
    }
}

STSYNC_TEST(bootstrap_storage_pins_volume_identity_across_refresh_and_resolution) {
    for (bool force : {false, true}) {
        for (int part = 0; part < 3; ++part) {
            Fixture f;
            STSYNC_CHECK(f.check());
            if (part == 0) f.observed.root = "other";
            if (part == 1) f.observed.volume = "other";
            if (part == 2) f.observed.sub = "other";
            STSYNC_CHECK(!f.check(0, force));
            f.observed = FakeStorage{};
            STSYNC_CHECK(!f.check());
        }
    }
}

STSYNC_TEST(bootstrap_storage_cancellation_before_and_during_queries_denies_admission) {
    Fixture before;
    before.cancelled = true;
    STSYNC_CHECK(!before.check());
    STSYNC_CHECK_EQ(before.constructed, std::uint64_t{0});
    STSYNC_CHECK_EQ(before.refreshed, std::uint64_t{0});
    Fixture construct;
    construct.on_create = [&] { construct.cancelled = true; };
    STSYNC_CHECK(!construct.check());
    STSYNC_CHECK_EQ(construct.constructed, std::uint64_t{1});
    STSYNC_CHECK_EQ(construct.refreshed, std::uint64_t{0});
    for (int mode = 0; mode < 3; ++mode) {
        Fixture refresh;
        if (mode != 0) STSYNC_CHECK(refresh.check());
        refresh.on_refresh = [&] { refresh.cancelled = true; };
        STSYNC_CHECK(!refresh.check(0, mode == 2));
        STSYNC_CHECK_EQ(refresh.probe.bytes_available(), std::int64_t{-1});
        refresh.cancelled = false;
        refresh.on_refresh = {};
        const auto calls = refresh.refreshed;
        STSYNC_CHECK(!refresh.check());
        STSYNC_CHECK_EQ(refresh.refreshed, calls);
    }
}

STSYNC_TEST(bootstrap_storage_bounded_resolution_detects_changed_mount_with_stale_refresh_identity) {
    for (int boundary = 0; boundary < 4; ++boundary) {
        Fixture f;
        f.retain_resolved_identity = true;
        STSYNC_CHECK(f.check());
        f.observed.volume = "replacement-at-same-path";
        // Some backends refresh the resolved root, not the original directory.
        STSYNC_CHECK(f.check());
        STSYNC_CHECK_EQ(f.constructed, std::uint64_t{1});
        if (boundary == 0) {
            for (std::uint64_t i = 2; i < Probe::kMaxChecks; ++i) STSYNC_CHECK(f.check());
        }
        if (boundary == 1) f.now += Probe::kMaxAge;
        const auto bytes = boundary == 2 ? Probe::kMaxRequestedBytes : 0;
        STSYNC_CHECK(!f.check(bytes, boundary == 3));
        STSYNC_CHECK_EQ(f.constructed, std::uint64_t{2});
        STSYNC_CHECK_EQ(f.probe.bytes_available(), std::int64_t{-1});
    }
}

STSYNC_TEST(bootstrap_storage_jobs_do_not_share_cache_or_failure_state) {
    Fixture first, second;
    STSYNC_CHECK(first.check());
    second.observed.volume = "second-volume";
    STSYNC_CHECK(second.check());
    STSYNC_CHECK_EQ(second.constructed, std::uint64_t{1});
    first.cancelled = true;
    STSYNC_CHECK(!first.check());
    STSYNC_CHECK(second.check());
    STSYNC_CHECK_EQ(second.constructed, std::uint64_t{1});
}
