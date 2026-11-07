#include "bootstrap_private_content.hpp"
#include <test_support.hpp>

#include <array>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <map>
#include <limits>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <vector>

#if defined(__linux__)
#include <cstdlib>
#include <dirent.h>
#endif

namespace {
using namespace stsync::desktop::test;
namespace fs = std::filesystem;
using Error = PrivateCopyError;
using Phase = PrivateCopyPhase;
using Boundary = PrivateCopyBoundaryForTest;
using Fault = PrivateCopyFaultForTest;
static_assert(!std::is_copy_constructible_v<BootstrapPrivateContentForTest>);
static_assert(std::is_nothrow_move_constructible_v<BootstrapPrivateContentForTest>);
static_assert(std::is_nothrow_move_assignable_v<BootstrapPrivateContentForTest>);
static_assert(!std::is_constructible_v<BootstrapPrivateContentForTest, fs::path>);
static_assert(!std::is_constructible_v<BootstrapPrivateContentForTest, int>);
#if defined(__linux__)
void require(bool value, const std::string& detail = "fixture prerequisite failed") {
    if (!value) throw std::runtime_error(detail);
}
struct Fixture {
    fs::path base, root;
    SourceFixtureBinding binding;
    std::unique_ptr<BootstrapSourceSessionForTest> source;
    BootstrapSourceEntry entry;
    std::shared_ptr<PrivateCopyControlForTest> control = std::make_shared<PrivateCopyControlForTest>();
    explicit Fixture(const std::string& bytes = "abc", SourceReaderTestHooks hooks = {}) {
        auto pattern = (fs::canonical(fs::temp_directory_path()) / "stsync-private-seal-XXXXXX").string();
        const auto created = ::mkdtemp(pattern.data()); require(created != nullptr);
        base = created; root = base / "source"; fs::create_directory(root); write(bytes);
        binding.device_id = "fixture-device"; binding.grant_generation = 1; binding.granted_at_ms = 100;
        auto& p = binding.prepare; p.op = "prepare"; p.job_id = "job"; p.mapping_id = "mapping"; p.root_id = "root";
        p.envelope.request_id = "request"; p.envelope.session_id = "session"; p.envelope.task_id = "job";
        p.categories = {"source"}; p.max_bytes = 4 * 1024 * 1024; p.max_file_bytes = 2 * 1024 * 1024;
        SourceReadStatus status;
        source = BootstrapSourceSessionForTest::open(root, binding, status, {}, std::move(hooks));
        require(source != nullptr, status.detail); require(source->next(binding, entry, status), status.detail);
    }
    ~Fixture() { source.reset(); std::error_code ignored; fs::remove_all(base, ignored); }
    void write(const std::string& bytes) {
        std::ofstream out(root / "source.txt", std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); require(out.good());
    }
    std::unique_ptr<BootstrapPrivateContentForTest> capture(PrivateCopyStatus& status,
        PrivateCopyHooksForTest hooks = {}, PrivateCopyLimitsForTest limits = {}) {
        return BootstrapPrivateContentForTest::capture(*source, binding, entry, control, status, limits, std::move(hooks));
    }
};
std::string read_all(BootstrapPrivateContentForTest& object) {
    std::array<std::byte, 100000> buffer;
    std::string result; PrivateCopyStatus status;
    for (;;) {
        const auto count = object.read_at(result.size(), buffer, status);
        require(status.code == Error::None); STSYNC_CHECK(count <= 64 * 1024);
        if (count == 0) break;
        result.append(reinterpret_cast<const char*>(buffer.data()), count);
    }
    return result;
}
void rejected_read(BootstrapPrivateContentForTest& object, Error expected, std::uint64_t offset = 0) {
    std::array<std::byte, 20> buffer; buffer.fill(std::byte{0x55}); PrivateCopyStatus status;
    STSYNC_CHECK_EQ(object.read_at(offset, buffer, status), std::size_t{0}); STSYNC_CHECK_EQ(status.code, expected);
    for (const auto value : buffer) STSYNC_CHECK(value == std::byte{0x55});
}
std::size_t descriptors() {
    DIR* list = ::opendir("/proc/self/fd"); require(list != nullptr); std::size_t count = 0;
    while (const auto* item = ::readdir(list)) if (item->d_name[0] != '.') ++count;
    ::closedir(list); return count;
}

STSYNC_TEST(private_content_real_kernel_seals_preserve_known_sha256_bytes) {
    Fixture f; PrivateCopyStatus status; auto object = f.capture(status);
    require(object != nullptr); STSYNC_CHECK_EQ(status.code, Error::None); STSYNC_CHECK_EQ(f.control->phase(), Phase::Sealed);
    STSYNC_CHECK_EQ(object->observation().digest,
        std::string("sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    STSYNC_CHECK_EQ(object->observation().bytes, std::uint64_t{3});
    STSYNC_CHECK(object->observation().identity == f.entry.identity());
    STSYNC_CHECK_EQ(object->observation().relative_path, std::string("source.txt"));
    const auto probe = object->probe_kernel_mutations_for_test();
    STSYNC_CHECK(probe.write_denied); STSYNC_CHECK(probe.grow_denied); STSYNC_CHECK(probe.shrink_denied);
    STSYNC_CHECK(probe.shared_write_map_denied); STSYNC_CHECK(probe.add_seal_denied);
    STSYNC_CHECK(probe.close_on_exec); STSYNC_CHECK(probe.seals_unchanged);
    STSYNC_CHECK_EQ(read_all(*object), std::string("abc"));
}

STSYNC_TEST(private_content_empty_and_chunk_boundary_lengths_roundtrip) {
    for (const auto count : {std::size_t{0}, std::size_t{65535}, std::size_t{65536}, std::size_t{65537}, std::size_t{131072}}) {
        std::string expected(count, '\0'); for (std::size_t i = 0; i < count; ++i) expected[i] = static_cast<char>(i % 251);
        Fixture f(expected); PrivateCopyStatus status; auto object = f.capture(status); require(object != nullptr);
        STSYNC_CHECK_EQ(read_all(*object), expected); STSYNC_CHECK_EQ(object->observation().bytes, count);
        if (count == 0) STSYNC_CHECK_EQ(object->observation().digest,
            std::string("sha256:e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    }
}

STSYNC_TEST(private_content_bounded_write_requests_and_injected_eintr_keep_actual_bytes) {
    for (const auto fault : {Fault::None, Fault::InterruptWriteOnce, Fault::InterruptVerificationOnce}) {
        Fixture f(std::string(130001, 'x')); PrivateCopyStatus status;
        PrivateCopyHooksForTest hooks; hooks.fault = fault; hooks.maximum_write_request = 997;
        auto object = f.capture(status, hooks); require(object != nullptr);
        STSYNC_CHECK_EQ(read_all(*object), std::string(130001, 'x'));
        STSYNC_CHECK_EQ(object->observation().digest, "sha256:" + stsync::core::sha256_hex(std::string(130001, 'x')));
    }
}

STSYNC_TEST(private_content_faults_never_return_unsealed_or_wrong_bytes) {
    const std::array faults{Fault::DenyCreate, Fault::DenyWrite, Fault::ZeroWrite, Fault::DenySeal,
        Fault::CorruptBeforeSeal, Fault::TruncateBeforeSeal, Fault::DenyVerificationRead};
    for (const auto fault : faults) {
        Fixture f; PrivateCopyStatus status; PrivateCopyHooksForTest hooks; hooks.fault = fault;
        const auto before = descriptors();
        auto object = f.capture(status, hooks); STSYNC_CHECK(!object); STSYNC_CHECK(status.code != Error::None);
        STSYNC_CHECK_EQ(f.control->phase(), Phase::Failed); STSYNC_CHECK_EQ(descriptors(), before);
        auto retry = f.capture(status); STSYNC_CHECK(!retry); STSYNC_CHECK_EQ(f.control->phase(), Phase::Failed);
    }
}

STSYNC_TEST(private_content_empty_copy_corruption_and_readback_denial_are_rejected) {
    for (const auto fault : {Fault::CorruptBeforeSeal, Fault::TruncateBeforeSeal, Fault::DenyVerificationRead}) {
        Fixture f(""); PrivateCopyStatus status; PrivateCopyHooksForTest hooks; hooks.fault = fault;
        STSYNC_CHECK(!f.capture(status, hooks));
        STSYNC_CHECK_EQ(status.code, fault == Fault::DenyVerificationRead ? Error::Io : Error::ContentMismatch);
    }
}

STSYNC_TEST(private_content_exact_file_and_maximum_policy_limits_are_accepted) {
    for (const auto limit : {std::uint64_t{3}, std::uint64_t{67108864}}) {
        Fixture f; PrivateCopyStatus status; auto object = f.capture(status, {}, {limit}); require(object != nullptr);
        STSYNC_CHECK_EQ(read_all(*object), std::string("abc"));
    }
    // The accepted policy ceiling is exercised with tiny bytes, not a 64 MiB payload test.
}

STSYNC_TEST(private_content_cancel_before_start_creates_no_kernel_object) {
    Fixture f; PrivateCopyStatus status; f.control->cancel(); const auto before = descriptors();
    STSYNC_CHECK(!f.capture(status)); STSYNC_CHECK_EQ(status.code, Error::Cancelled);
    STSYNC_CHECK_EQ(f.source->committed_bytes(), std::uint64_t{0}); STSYNC_CHECK_EQ(descriptors(), before);
    STSYNC_CHECK(!f.capture(status)); STSYNC_CHECK_EQ(status.code, Error::Cancelled);
}

STSYNC_TEST(private_content_cancel_at_each_capture_boundary_returns_nothing) {
    for (const auto point : {Boundary::Created, Boundary::AfterWrite, Boundary::BeforeSeal,
        Boundary::AfterSeal, Boundary::BeforeVerifyRead, Boundary::BeforeReturn}) {
        Fixture f(std::string(90000, 'q')); PrivateCopyStatus status; bool reached = false;
        const auto before = descriptors(); PrivateCopyHooksForTest hooks;
        hooks.at_boundary = [&](auto actual) { if (actual == point) { reached = true; f.control->cancel(); } };
        STSYNC_CHECK(!f.capture(status, hooks)); STSYNC_CHECK(reached); STSYNC_CHECK_EQ(status.code, Error::Cancelled);
        STSYNC_CHECK_EQ(descriptors(), before); STSYNC_CHECK_EQ(f.control->phase(), Phase::Cancelled);
    }
}

STSYNC_TEST(private_content_source_revoke_during_capture_cannot_finish_observation) {
    for (const auto point : {Boundary::Created, Boundary::AfterWrite, Boundary::BeforeSeal,
        Boundary::AfterSeal, Boundary::BeforeVerifyRead}) {
        Fixture f(std::string(90000, 'q')); PrivateCopyStatus status; bool reached = false;
        PrivateCopyHooksForTest hooks;
        hooks.at_boundary = [&](auto actual) { if (actual == point) { reached = true; f.source->revoke(); } };
        STSYNC_CHECK(!f.capture(status, hooks)); STSYNC_CHECK(reached); STSYNC_CHECK_EQ(status.code, Error::SourceFailed);
        STSYNC_CHECK_EQ(status.source_error, SourceReadError::Cancelled); STSYNC_CHECK_EQ(f.control->phase(), Phase::Failed);
    }
}

STSYNC_TEST(private_content_source_revoke_after_final_observation_keeps_historical_bytes_only) {
    Fixture f; PrivateCopyStatus status; bool reached = false; PrivateCopyHooksForTest hooks;
    hooks.at_boundary = [&](auto point) { if (point == Boundary::BeforeReturn) { reached = true; f.source->revoke(); } };
    auto object = f.capture(status, hooks); require(object != nullptr); STSYNC_CHECK(reached);
    // This is explicitly not a source/session authorization token.
    SourceReadStatus rejected; STSYNC_CHECK(!f.source->open_file(f.binding, f.entry, rejected));
    STSYNC_CHECK_EQ(rejected.code, SourceReadError::Cancelled); STSYNC_CHECK_EQ(read_all(*object), std::string("abc"));
}

STSYNC_TEST(private_content_mutation_before_final_source_observation_is_rejected) {
    Fixture f; PrivateCopyStatus status; PrivateCopyHooksForTest hooks;
    hooks.at_boundary = [&](auto point) { if (point == Boundary::AfterSeal) f.write("changed after private seal"); };
    STSYNC_CHECK(!f.capture(status, hooks)); STSYNC_CHECK_EQ(status.code, Error::SourceFailed);
    STSYNC_CHECK_EQ(status.source_error, SourceReadError::Changed);
}

STSYNC_TEST(private_content_source_changes_and_owner_close_do_not_change_historical_bytes) {
    Fixture f; PrivateCopyStatus status; auto object = f.capture(status); require(object != nullptr);
    f.write("changed source"); f.source.reset();
    STSYNC_CHECK_EQ(read_all(*object), std::string("abc"));
    f.control->cancel(); rejected_read(*object, Error::Cancelled);
}

STSYNC_TEST(private_content_wrong_binding_and_foreign_entry_fail_without_private_object) {
    for (bool foreign : {false, true}) {
        Fixture f, other; PrivateCopyStatus status;
        if (foreign) STSYNC_CHECK(!BootstrapPrivateContentForTest::capture(*f.source, f.binding, other.entry, f.control, status));
        else { ++f.binding.grant_generation; STSYNC_CHECK(!f.capture(status)); }
        STSYNC_CHECK_EQ(status.code, Error::SourceFailed); STSYNC_CHECK_EQ(f.control->phase(), Phase::Failed);
    }
}

STSYNC_TEST(private_content_resource_bounds_are_checked_before_source_bytes) {
    for (const auto limit : {std::uint64_t{0}, std::uint64_t{2}, std::uint64_t{67108865}, std::numeric_limits<std::uint64_t>::max()}) {
        Fixture f; PrivateCopyStatus status; bool created = false; PrivateCopyHooksForTest hooks;
        hooks.at_boundary = [&](auto) { created = true; };
        STSYNC_CHECK(!f.capture(status, hooks, {limit})); STSYNC_CHECK_EQ(status.code, Error::LimitExceeded);
        STSYNC_CHECK(!created); STSYNC_CHECK_EQ(f.source->committed_bytes(), std::uint64_t{0});
    }
}

STSYNC_TEST(private_content_control_cannot_create_two_objects_or_resurrect_cancelled_copy) {
    Fixture f; PrivateCopyStatus status; auto object = f.capture(status); require(object != nullptr);
    STSYNC_CHECK(!f.capture(status)); STSYNC_CHECK_EQ(status.code, Error::InvalidArgument);
    STSYNC_CHECK_EQ(read_all(*object), std::string("abc"));
    f.control->cancel(); STSYNC_CHECK(!f.capture(status)); STSYNC_CHECK_EQ(status.code, Error::Cancelled);
    rejected_read(*object, Error::Cancelled);
}

STSYNC_TEST(private_content_read_offsets_are_independent_and_checked) {
    Fixture f("0123456789"); PrivateCopyStatus status; auto object = f.capture(status); require(object != nullptr);
    std::array<std::byte, 4> buffer;
    STSYNC_CHECK_EQ(object->read_at(4, buffer, status), std::size_t{4});
    STSYNC_CHECK_EQ(std::string(reinterpret_cast<const char*>(buffer.data()), 4), std::string("4567"));
    STSYNC_CHECK_EQ(read_all(*object), std::string("0123456789"));
    STSYNC_CHECK_EQ(object->read_at(10, buffer, status), std::size_t{0}); STSYNC_CHECK_EQ(status.code, Error::None);
    rejected_read(*object, Error::InvalidArgument, std::numeric_limits<std::uint64_t>::max());
    rejected_read(*object, Error::InvalidArgument);
}

STSYNC_TEST(private_content_empty_output_is_sticky_error) {
    Fixture f; PrivateCopyStatus status; auto object = f.capture(status); require(object != nullptr);
    STSYNC_CHECK_EQ(object->read_at(0, {}, status), std::size_t{0}); STSYNC_CHECK_EQ(status.code, Error::InvalidArgument);
    f.control->cancel(); STSYNC_CHECK_EQ(f.control->phase(), Phase::Failed); rejected_read(*object, Error::InvalidArgument);
}

STSYNC_TEST(private_content_cancel_before_read_commit_preserves_caller_buffer) {
    Fixture f; PrivateCopyStatus status; PrivateCopyHooksForTest hooks;
    hooks.at_boundary = [&](auto point) { if (point == Boundary::BeforeReadCommit) f.control->cancel(); };
    auto object = f.capture(status, hooks); require(object != nullptr); rejected_read(*object, Error::Cancelled);
}

STSYNC_TEST(private_content_other_thread_cancel_does_not_wait_for_read_io_callback) {
    Fixture f; PrivateCopyStatus status; std::mutex mutex; std::condition_variable cv;
    bool entered = false, cancelled = false; PrivateCopyHooksForTest hooks;
    hooks.at_boundary = [&](auto point) {
        if (point != Boundary::BeforeReadCommit) return;
        std::unique_lock lock(mutex); entered = true; cv.notify_all();
        require(cv.wait_for(lock, std::chrono::seconds(5), [&] { return cancelled; }), "Cancellation blocked by callback");
    };
    auto object = f.capture(status, hooks); require(object != nullptr);
    std::thread other([&] {
        { std::unique_lock lock(mutex); if (!cv.wait_for(lock, std::chrono::seconds(5), [&] { return entered; })) return; }
        f.control->cancel();
        { std::lock_guard lock(mutex); cancelled = true; } cv.notify_all();
    });
    rejected_read(*object, Error::Cancelled); other.join();
}

STSYNC_TEST(private_content_committed_bytes_cannot_be_retracted_by_later_cancel) {
    Fixture f; PrivateCopyStatus status; auto object = f.capture(status); require(object != nullptr);
    std::array<std::byte, 3> buffer; STSYNC_CHECK_EQ(object->read_at(0, buffer, status), std::size_t{3});
    f.control->cancel(); STSYNC_CHECK_EQ(std::string(reinterpret_cast<const char*>(buffer.data()), 3), std::string("abc"));
    rejected_read(*object, Error::Cancelled);
}

STSYNC_TEST(private_content_throwing_hooks_fail_closed_and_release_kernel_objects) {
    for (const auto point : {Boundary::Created, Boundary::AfterWrite, Boundary::BeforeSeal,
        Boundary::AfterSeal, Boundary::BeforeVerifyRead, Boundary::BeforeReturn}) {
        Fixture f; PrivateCopyStatus status; const auto before = descriptors();
        PrivateCopyHooksForTest hooks; hooks.at_boundary = [&](auto actual) { if (actual == point) throw std::runtime_error("injected"); };
        STSYNC_CHECK(!f.capture(status, hooks)); STSYNC_CHECK_EQ(status.code, Error::Io);
        STSYNC_CHECK_EQ(f.control->phase(), Phase::Failed); STSYNC_CHECK_EQ(descriptors(), before);
    }
    Fixture f; PrivateCopyStatus status; PrivateCopyHooksForTest hooks;
    hooks.at_boundary = [&](auto point) { if (point == Boundary::BeforeReadCommit) throw std::runtime_error("injected"); };
    auto object = f.capture(status, hooks); require(object != nullptr);
    rejected_read(*object, Error::Io); rejected_read(*object, Error::Io);
}

STSYNC_TEST(private_content_move_ownership_does_not_close_survivor_or_leak) {
    Fixture a("first"), b("second"); PrivateCopyStatus status; const auto before = descriptors();
    {
        auto first = a.capture(status); auto second = b.capture(status); require(first != nullptr && second != nullptr);
        BootstrapPrivateContentForTest moved(std::move(*first));
        rejected_read(*first, Error::InvalidArgument); first.reset(); STSYNC_CHECK_EQ(read_all(moved), std::string("first"));
        moved = std::move(*second); rejected_read(*second, Error::InvalidArgument); second.reset();
        STSYNC_CHECK_EQ(read_all(moved), std::string("second"));
    }
    STSYNC_CHECK_EQ(descriptors(), before);
}

STSYNC_TEST(private_content_sealing_never_creates_paths_or_modifies_original_content) {
    Fixture f("retained original"); const auto before = descriptors(); PrivateCopyStatus status;
    for (int i = 0; i < 30; ++i) {
        f.control = std::make_shared<PrivateCopyControlForTest>(); auto object = f.capture(status); require(object != nullptr);
        STSYNC_CHECK_EQ(read_all(*object), std::string("retained original"));
    }
    STSYNC_CHECK_EQ(descriptors(), before);
    std::vector<fs::path> actual;
    for (const auto& path : fs::recursive_directory_iterator(f.base)) actual.push_back(fs::relative(path.path(), f.base));
    STSYNC_CHECK_EQ(actual.size(), std::size_t{2});
    std::ifstream in(f.root / "source.txt", std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    STSYNC_CHECK_EQ(bytes, std::string("retained original"));
}
STSYNC_TEST(private_content_actual_sealed_reads_feed_synthetic_protocol_integrity) {
    namespace protocol = stsync::protocol;
    for (const bool cancel_second_block : {false, true}) {
        Fixture f(std::string(90001, 'q')); PrivateCopyStatus status; unsigned commits = 0;
        PrivateCopyHooksForTest hooks;
        hooks.at_boundary = [&](auto point) {
            if (point == Boundary::BeforeReadCommit && ++commits == 2 && cancel_second_block) f.control->cancel();
        };
        auto content = f.capture(status, hooks); require(content != nullptr);
        const auto& observed = content->observation();
        protocol::BootstrapEntry entry{0, observed.relative_path, "source", "fixture", observed.digest, observed.bytes};
        auto ready = f.binding.prepare; ready.op = "ready"; ready.snapshot_id = "SYNTHETIC-SEALED-BYTES-NOT-SOURCE-PROOF";
        ready.scope_digest = protocol::bootstrap_scope_digest(f.binding.prepare); ready.total_files = 1; ready.total_bytes = observed.bytes;
        ready.index_digest = "sha256:" + stsync::core::sha256_hex(protocol::bootstrap_index_line(entry));
        auto roundtrip = [](const protocol::BootstrapMessage& value) {
            protocol::BootstrapMessage decoded;
            require(protocol::bootstrap_from_json(protocol::bootstrap_to_json(value), protocol::bootstrap_frame_type(value.op), decoded));
            return decoded;
        };
        protocol::BootstrapVerifier verifier(roundtrip(f.binding.prepare), roundtrip(ready));
        auto page = ready; page.op = "page"; page.entries = {entry}; page.more = false;
        STSYNC_CHECK(verifier.accept_page(roundtrip(page)));
        std::array<std::byte, 100000> buffer; std::uint64_t bytes = 0; stsync::core::Sha256 received;
        for (;;) {
            const auto count = content->read_at(bytes, buffer, status);
            if (status.code != Error::None || count == 0) break;
            received.update(buffer.data(), count); bytes += count;
        }
        auto complete = ready; complete.op = "complete";
        if (cancel_second_block) {
            STSYNC_CHECK_EQ(status.code, Error::Cancelled); STSYNC_CHECK_EQ(bytes, std::uint64_t{65536});
            STSYNC_CHECK(!verifier.complete(roundtrip(complete))); // Partial bytes never become verified.
        } else {
            STSYNC_CHECK_EQ(status.code, Error::None);
            auto verified = ready; verified.op = "file_verified"; verified.entry = entry; verified.stream_id = 1;
            verified.transferred_bytes = bytes;
            STSYNC_CHECK(verifier.accept_verified(roundtrip(verified), bytes,
                "sha256:" + stsync::core::to_lower_hex(received.finish())));
            STSYNC_CHECK(verifier.complete(roundtrip(complete)));
        }
    }
}

#else
STSYNC_TEST(private_content_non_linux_pipeline_has_no_native_source_session) {
    SourceFixtureBinding b; b.device_id = "fixture"; b.grant_generation = 1;
    b.prepare.op = "prepare"; b.prepare.job_id = "job"; b.prepare.mapping_id = "map"; b.prepare.root_id = "root";
    b.prepare.envelope.request_id = "request"; b.prepare.envelope.session_id = "session"; b.prepare.envelope.task_id = "job";
    b.prepare.categories = {"source"}; b.prepare.max_bytes = 100; b.prepare.max_file_bytes = 100;
    SourceReadStatus status;
    auto source = BootstrapSourceSessionForTest::open("/unused", b, status);
    STSYNC_CHECK(!source); STSYNC_CHECK_EQ(status.code, SourceReadError::Unsupported);
    // No source object is available to invoke capture. This is not native Windows acceptance.
}
#endif
} // namespace
