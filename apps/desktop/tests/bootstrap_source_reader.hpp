#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD)
#error "Bootstrap source reader requires the isolated test-support build."
#endif
#if defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Production and fixture bootstrap definitions must not be combined."
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace stsync::desktop::test {

enum class SourceReadError {
    None, Unsupported, InvalidArgument, Cancelled, Io, LinkOrSpecial,
    CrossDevice, HardLink, Changed, LimitExceeded
};
struct SourceReadStatus {
    SourceReadError code{SourceReadError::None};
    std::string detail;
};
struct SourceNativeIdentity {
    std::uint64_t device{}, inode{}, size{}, links{}, mode{};
    std::int64_t mtime_seconds{}, mtime_nanoseconds{}, ctime_seconds{}, ctime_nanoseconds{};
    bool operator==(const SourceNativeIdentity&) const = default;
};
enum class SourceEntryKind { File, Directory };
struct SourceReaderLimits {
    std::size_t maximum_depth{128};
    std::uint64_t maximum_entries{1000000};
    std::size_t maximum_chunk_bytes{64 * 1024};
};
enum class SourceReaderHookPoint {
    RootComponentDiscovered, EntryDiscovered, BeforeDirectoryOpen, BeforeFileOpen,
    AfterFileOpen, BeforeChunkRead, AfterChunkRead
};
struct SourceReaderTestHooks {
    // Deterministic race injection only. The root hook receives the absolute
    // component prefix; every other hook receives a display-only relative name.
    std::function<void(SourceReaderHookPoint, std::string_view)> at_boundary;
    // Deny-only policy unit injection, not a real mount or OS acceptance. An
    // injected device may add a rejection but cannot mask a native mismatch.
    std::function<std::optional<std::uint64_t>(std::string_view)> device_override;
};

class BootstrapSourceEntry {
public:
    BootstrapSourceEntry();
    ~BootstrapSourceEntry();
    BootstrapSourceEntry(BootstrapSourceEntry&&) noexcept;
    BootstrapSourceEntry& operator=(BootstrapSourceEntry&&) noexcept;
    BootstrapSourceEntry(const BootstrapSourceEntry&) = delete;
    BootstrapSourceEntry& operator=(const BootstrapSourceEntry&) = delete;
    std::string_view relative_path() const;
    SourceEntryKind kind() const;
    const SourceNativeIdentity& identity() const;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    friend class BootstrapSourceReader;
};

class BootstrapSourceReadHandle {
public:
    ~BootstrapSourceReadHandle();
    BootstrapSourceReadHandle(BootstrapSourceReadHandle&&) noexcept;
    BootstrapSourceReadHandle& operator=(BootstrapSourceReadHandle&&) noexcept;
    BootstrapSourceReadHandle(const BootstrapSourceReadHandle&) = delete;
    BootstrapSourceReadHandle& operator=(const BootstrapSourceReadHandle&) = delete;
    // Each call reads at most maximum_chunk_bytes. Error/cancellation leaves the
    // caller's buffer untouched, closes this file handle, and is sticky. Zero
    // with status None means EOF. Previously returned bytes must be discarded if
    // a later read or final verify fails; no multi-file consistency is promised.
    std::size_t read(std::span<std::byte> output, SourceReadStatus& status);
    bool verify(SourceReadStatus& status);
    const SourceNativeIdentity& measured_identity() const;
private:
    struct Impl;
    explicit BootstrapSourceReadHandle(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
    friend class BootstrapSourceReader;
};

// TEST-ONLY I/O prerequisite, not an issuer, freeze, snapshot, write exclusion,
// whole-tree consistency proof, or publication authority. The Linux backend keeps the
// selected root descriptor and all discovered directory edges pinned. A renamed
// root cannot redirect reads to a replacement pathname. Links, special files,
// multiply-linked regular files and cross-device descendants are rejected.
// Device checks use st_dev; same-device bind mounts are NOT excluded. Neither
// mount-topology stability nor protection from privileged writers is proven.
//
// No consumer API reopens an arbitrary pathname or exposes a raw descriptor.
// Enumeration is incremental DFS, bounded by depth/entry limits. Reader-owned
// handles are O(depth), with bounded storage for the retained path prefixes.
// Consumers own the entries/handles they retain.
// The reader/handles are single-threaded; only cancellation is thread-safe.
// Windows and macOS fail closed until native implementations are verified.
class BootstrapSourceReader {
public:
    static std::unique_ptr<BootstrapSourceReader> open(
        const std::filesystem::path& absolute_root, SourceReadStatus& status,
        std::shared_ptr<std::atomic_bool> cancelled = {},
        SourceReaderLimits limits = {}, SourceReaderTestHooks hooks = {});
    ~BootstrapSourceReader();
    BootstrapSourceReader(const BootstrapSourceReader&) = delete;
    BootstrapSourceReader& operator=(const BootstrapSourceReader&) = delete;
    // False with status None means end of enumeration. Failure is sticky.
    bool next(BootstrapSourceEntry& output, SourceReadStatus& status);
    std::unique_ptr<BootstrapSourceReadHandle> open_file(
        const BootstrapSourceEntry& entry, SourceReadStatus& status) const;
    const SourceNativeIdentity& root_identity() const;
private:
    struct Impl;
    explicit BootstrapSourceReader(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};
} // namespace stsync::desktop::test
