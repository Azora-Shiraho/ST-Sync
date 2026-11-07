#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD)
#error "Flat Windows source requires the isolated fixture build."
#endif
#if defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Production and fixture bootstrap definitions must not be combined."
#endif

#include "windows_source_inspection.hpp"
#include <cstddef>
#include <memory>
#include <span>
#include <string_view>

namespace stsync::desktop::test {
enum class WindowsFlatError { None, Unsupported, InvalidArgument, Cancelled,
    Open, Inspection, Changed, Limit, Read, Enumeration, Exception };
struct WindowsFlatStatus {
    WindowsFlatError code{WindowsFlatError::None};
    std::uint32_t native_error{};
    std::string detail;
};
struct WindowsFlatEntry {
    // Discovery only, not an accepted source object. Excluded entries may be
    // skipped without opening; open_file rejects unsupported discovered flags
    // and validates the fresh native handle before exposing metadata or bytes.
    std::u16string name;
    std::array<std::uint8_t, 16> file_id{};
    std::int64_t size{}, last_write_time{}, change_time{};
    std::uint32_t attributes{}, reparse_tag{};
    bool directory{};
};

// Explicit policy test seam, not an authority. Each reader owns its backend.
// Native directories exclude delete sharing; files share READ only. Child
// opens must be one-component, handle-relative and reject all reparses.
class WindowsFlatBackendForTest {
public:
    virtual ~WindowsFlatBackendForTest() = default;
    virtual std::uintptr_t open_drive(char16_t, WindowsFlatStatus&) = 0;
    virtual bool local_ntfs(std::uintptr_t, WindowsFlatStatus&) = 0;
    virtual std::uintptr_t open_child(std::uintptr_t, std::u16string_view, bool, WindowsFlatStatus&) = 0;
    virtual WindowsSourceInspectionResult inspect(std::uintptr_t, std::optional<std::uint64_t>, const std::atomic_bool*) = 0;
    // One owned directory cursor. restart starts a NEW kernel enumeration;
    // ended is true only for a validated end-of-directory status.
    virtual bool next(std::uintptr_t, bool restart, WindowsFlatEntry&, bool& ended, WindowsFlatStatus&) = 0;
    virtual bool read(std::uintptr_t, std::span<char>, std::size_t&, WindowsFlatStatus&) = 0;
    virtual void close(std::uintptr_t) noexcept = 0;
};

// TEST-ONLY flat-root reader. Only the explicit flat fixture-copy candidate
// may use it; production and the default copier remain disconnected. No path reopens after the initial root walk: enumeration, metadata,
// reads and the second pass all use retained native handles. Not a source
// proof, authenticated grant, write freeze or immutable snapshot.
// Drive-absolute local NTFS only; root <=64 components and <=32767 UTF-16 units.
// Entry names <=255 units; one active leaf; at most 66 handles total. The native
// enumeration buffer is 64 KiB and the policy scratch buffer is 256 KiB.
// Each pass visits at most maximum_entries, including entries a caller skips.
// No implicit recursion: open_file rejects directories. Every consumer must
// reject non-excluded directories, not fall back to pathname traversal.
// No successful-check/content cache. Fresh ancestor and file observations are
// required before and after every read and at finish. Writable mappings or
// privileged writers can still evade timestamp observations; no freeze proof.
// Only cancellation is thread-safe. It cannot interrupt blocking native I/O.
// Cancellation is cooperative, not atomic with payload return: a flag set
// after the final check can race with the scratch-to-caller copy. No grant or
// cancellation/byte-publication linearization is established by this API.
// Failures are sticky and close all handles; output remains unchanged on error.
// Earlier returned chunks must be discarded after a later failure.
class WindowsFlatSource {
public:
    static std::unique_ptr<WindowsFlatSource> open(std::u16string_view root,
        WindowsFlatStatus&, std::shared_ptr<std::atomic_bool> cancelled = {},
        std::uint64_t maximum_entries = 1000000);
    static std::unique_ptr<WindowsFlatSource> open_for_test(std::u16string_view root,
        std::unique_ptr<WindowsFlatBackendForTest>, WindowsFlatStatus&,
        std::shared_ptr<std::atomic_bool> cancelled = {}, std::uint64_t maximum_entries = 1000000);
    ~WindowsFlatSource();
    WindowsFlatSource(const WindowsFlatSource&) = delete;
    WindowsFlatSource& operator=(const WindowsFlatSource&) = delete;
    // False + None means end. next abandons the preceding leaf; no observation
    // is issued. Consumers must finish() before accepting that file's bytes.
    bool next(WindowsFlatEntry&, WindowsFlatStatus&);
    bool open_file(WindowsFlatStatus&);
    std::size_t read(std::span<char>, WindowsFlatStatus&);
    // Requires exact length AND an actual EOF read, then fresh metadata checks.
    bool finish(WindowsFlatStatus&);
    // New enumeration from the SAME pinned root, not its original pathname.
    bool restart(WindowsFlatStatus&);
    // Borrowed until next/restart/failure/destruction; never exposes a HANDLE.
    const WindowsSourceMetadataSample* opened_metadata() const noexcept;
private:
    struct Impl;
    explicit WindowsFlatSource(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> m_impl;
};

// TEST-ONLY seam for the native directory wire parser, not an OS observation.
// Portable tests exercise the exact parser used by the Windows adapter.
bool validate_windows_flat_directory_records_for_test(std::span<const std::byte>, WindowsFlatStatus&);

// Internal native factory. Non-Windows returns Unsupported, never a fallback.
std::unique_ptr<WindowsFlatBackendForTest> make_windows_flat_native_backend(WindowsFlatStatus&);
} // namespace stsync::desktop::test
