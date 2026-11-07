#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD)
#error "Bootstrap private content requires the isolated test-support build."
#endif
#if defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Bootstrap private content production and fixture definitions must not be combined."
#endif

#include "bootstrap_source_session.hpp"
#include <mutex>

namespace stsync::desktop::test {

enum class PrivateCopyError { None, Unsupported, InvalidArgument, Cancelled, SourceFailed,
                              LimitExceeded, Io, SealFailed, ContentMismatch };
struct PrivateCopyStatus {
    PrivateCopyError code{PrivateCopyError::None};
    SourceReadError source_error{SourceReadError::None};
    int native_error{};
};
enum class PrivateCopyPhase { New, Copying, Sealed, Cancelled, Failed };

// Irreversible, single-capture control. Only cancel()/phase() may run on another
// thread. A shared gate orders cancellation against returning the sealed object
// or committing a read buffer. It never covers I/O or callbacks.
class PrivateCopyControlForTest {
public:
    void cancel();
    PrivateCopyPhase phase() const;
    PrivateCopyControlForTest() = default;
    PrivateCopyControlForTest(const PrivateCopyControlForTest&) = delete;
    PrivateCopyControlForTest& operator=(const PrivateCopyControlForTest&) = delete;
private:
    mutable std::mutex mutex_;
    PrivateCopyPhase phase_{PrivateCopyPhase::New};
    PrivateCopyStatus failure_;
    friend class BootstrapPrivateContentForTest;
};
struct PrivateCopyLimitsForTest {
    // Prototype resource safety bound only, not a wire/protocol limit. There is
    // no memory reservation, durable disk copy, or whole-job memory bound.
    std::uint64_t maximum_bytes{8 * 1024 * 1024};
};
enum class PrivateCopyBoundaryForTest {
    Created, AfterWrite, BeforeSeal, AfterSeal, BeforeVerifyRead, BeforeReturn, BeforeReadCommit
};
enum class PrivateCopyFaultForTest {
    None, DenyCreate, DenyWrite, ZeroWrite, InterruptWriteOnce, InterruptVerificationOnce,
    DenySeal, CorruptBeforeSeal, TruncateBeforeSeal, DenyVerificationRead
};
struct PrivateCopyHooksForTest {
    // Deny/corrupt only: no fake successful seal, bytes, identity or provider.
    PrivateCopyFaultForTest fault{PrivateCopyFaultForTest::None};
    // Force smaller native write requests for deterministic loop coverage.
    std::size_t maximum_write_request{64 * 1024};
    // Runs on the owner thread, outside locks. May cancel or revoke the source;
    // must not recursively invoke capture/read. An exception fails closed.
    std::function<void(PrivateCopyBoundaryForTest)> at_boundary;
};
struct PrivateContentMutationProbeForTest {
    bool write_denied{}, grow_denied{}, shrink_denied{}, shared_write_map_denied{}, add_seal_denied{},
         close_on_exec{}, seals_unchanged{};
};

// Test-only immutable HISTORICAL BYTES, not source proof or authorization.
// Linux: actual anonymous memfd plus WRITE/GROW/SHRINK/SEAL kernel seals. No raw
// handle or path is exposed. Non-Linux fails closed without a path fallback.
// Capture keeps the source stream through sealed-byte verification, then takes
// its final source observation. Later source-session revocation does not erase
// the immutable private bytes: production must independently recheck authority.
// No source-wide point-in-time/app consistency, persisted index, restart, private
// directory ownership, or publication capability is implemented here.
//
// One owner thread per object; independent objects may be used independently.
// At most 64 KiB user buffers per stage, but memfd backing scales with captured
// bytes and can consume RAM/swap. A test-only 64 MiB ceiling bounds EACH object,
// not their aggregate. Destroying the last owned descriptor releases the kernel
// object; nothing is unlinked by pathname. This is not a durable copy mechanism.
class BootstrapPrivateContentForTest {
public:
    static std::unique_ptr<BootstrapPrivateContentForTest> capture(
        BootstrapSourceSessionForTest& source, const SourceFixtureBinding& current,
        const BootstrapSourceEntry& entry, std::shared_ptr<PrivateCopyControlForTest> control,
        PrivateCopyStatus& status, PrivateCopyLimitsForTest limits = {},
        PrivateCopyHooksForTest hooks = {});
    ~BootstrapPrivateContentForTest();
    BootstrapPrivateContentForTest(BootstrapPrivateContentForTest&&) noexcept;
    BootstrapPrivateContentForTest& operator=(BootstrapPrivateContentForTest&&) noexcept;
    BootstrapPrivateContentForTest(const BootstrapPrivateContentForTest&) = delete;
    BootstrapPrivateContentForTest& operator=(const BootstrapPrivateContentForTest&) = delete;
    const SourceFixtureFileObservation& observation() const;
    // Failures leave output untouched and irreversibly fail this private copy.
    // Cancellation ordered after a successful commit cannot retract old bytes.
    std::size_t read_at(std::uint64_t offset, std::span<std::byte> output, PrivateCopyStatus& status);
    // Explicit negative-test probe using the OWNED kernel object. No descriptor
    // escapes. These real mutations must be rejected by the kernel seals.
    PrivateContentMutationProbeForTest probe_kernel_mutations_for_test() const;
private:
    struct Impl;
    explicit BootstrapPrivateContentForTest(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace stsync::desktop::test
