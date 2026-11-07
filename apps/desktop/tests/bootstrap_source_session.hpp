#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD)
#error "Bootstrap source session requires the isolated test-support build."
#endif
#if defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Bootstrap source session production and fixture definitions must not be combined."
#endif

#include "bootstrap_source_reader.hpp"
#include "stsync/protocol/bootstrap.hpp"

namespace stsync::desktop::test {

// Caller-supplied FIXTURE context, never authenticated authority. Every operation
// compares the same prepare/session/device/grant binding; changes poison the
// whole session. No resume or durable restoration is supported.
struct SourceFixtureBinding {
    std::string device_id;
    std::uint64_t grant_generation{}, granted_at_ms{};
    protocol::BootstrapMessage prepare;
};

// A diagnostic of bytes actually read, NOT a receipt accepted by production,
// source-wide completeness, application consistency, or an immutable snapshot.
struct SourceFixtureFileObservation {
    std::string relative_path, digest;
    std::uint64_t bytes{};
    SourceNativeIdentity identity;
};

struct SourceSessionHooksForTest {
    // Runs after the underlying read verifies, before the outer commit gate.
    // Never runs under that gate. May revoke; may not reenter other methods.
    std::function<void()> before_read_commit;
};

class BootstrapSourceSessionForTest;
class BootstrapSourceStreamForTest {
public:
    ~BootstrapSourceStreamForTest();
    BootstrapSourceStreamForTest(const BootstrapSourceStreamForTest&) = delete;
    BootstrapSourceStreamForTest& operator=(const BootstrapSourceStreamForTest&) = delete;
    // At most 64 KiB per commit. Errors leave output untouched and poison the
    // entire session. A committed earlier block cannot be revoked retroactively.
    std::size_t read(const SourceFixtureBinding& current, std::span<std::byte> output,
                     SourceReadStatus& status);
    // Requires observed EOF, exact measured length and a fresh handle verify.
    // Closing without finishing abandons this stream, not the whole session.
    std::optional<SourceFixtureFileObservation> finish(
        const SourceFixtureBinding& current, SourceReadStatus& status);
private:
    struct Impl;
    explicit BootstrapSourceStreamForTest(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
    friend class BootstrapSourceSessionForTest;
};

// Actual Linux pinned-reader integration, TEST ONLY. The selected fixture root
// must represent the complete requested root (source_relative must be empty).
// It enumerates raw fixture files: it does not classify categories, expand
// dependencies, apply exclusions, create private copies, emit ready/complete,
// issue source proof or authorize publication. Windows/macOS remain unsupported.
//
// Retained entries remain caller-owned and can retain directory chains; this
// wrapper does NOT establish a total descriptor/whole-job memory bound.
// One owner thread, at most one active file stream. Only revoke() may run on a
// second thread while the session object remains alive. A bounded commit mutex
// orders revocation against byte/hash/count and observation publication. No I/O
// or test callback runs under that mutex. A commit winning before revoke may
// return afterward; bytes already delivered must be discarded by the consumer.
// Owner destruction revokes retained streams. Failure is sticky across all
// operations. Total byte budget counts every committed read, including retries;
// it is a committed-byte cap, not a physical-I/O cap, manifest total or disk reservation.
class BootstrapSourceSessionForTest {
public:
    static std::unique_ptr<BootstrapSourceSessionForTest> open(
        const std::filesystem::path& fixture_root, const SourceFixtureBinding& binding,
        SourceReadStatus& status, SourceReaderLimits limits = {},
        SourceReaderTestHooks hooks = {}, SourceSessionHooksForTest session_hooks = {});
    ~BootstrapSourceSessionForTest();
    BootstrapSourceSessionForTest(const BootstrapSourceSessionForTest&) = delete;
    BootstrapSourceSessionForTest& operator=(const BootstrapSourceSessionForTest&) = delete;
    bool next(const SourceFixtureBinding& current, BootstrapSourceEntry& output,
              SourceReadStatus& status);
    std::unique_ptr<BootstrapSourceStreamForTest> open_file(
        const SourceFixtureBinding& current, const BootstrapSourceEntry& entry,
        SourceReadStatus& status);
    void revoke();
    std::uint64_t committed_bytes() const;
private:
    struct Impl;
    explicit BootstrapSourceSessionForTest(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
} // namespace stsync::desktop::test
