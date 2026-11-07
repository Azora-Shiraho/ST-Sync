#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD)
#error "Windows stamp reader requires the isolated test-support build."
#endif
#if defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Production and fixture bootstrap definitions must not be combined."
#endif

#include "windows_source_inspection.hpp"
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace stsync::desktop::test {

enum class WindowsStampError { None, Unsupported, InvalidArgument, Cancelled, Open,
    Inspection, Changed, Limit, Read, Exception };
struct WindowsStampStatus {
    WindowsStampError code{WindowsStampError::None};
    // Win32 error for volume queries/reads, raw NTSTATUS for native opens.
    std::uint32_t native_error{};
    std::string detail;
};

// Explicit test seam. Native implementations must use non-delete-sharing
// directory handles and single-component, no-reparse, handle-relative opens.
// A regular-file handle must additionally exclude write sharing. All returned
// handles are owned by the caller, including a nonzero handle returned on error.
class WindowsStampBackendForTest {
public:
    virtual ~WindowsStampBackendForTest() = default;
    virtual std::uintptr_t open_drive(wchar_t letter, WindowsStampStatus&) = 0;
    virtual bool local_ntfs(std::uintptr_t, WindowsStampStatus&) = 0;
    virtual std::uintptr_t open_child(std::uintptr_t parent, std::wstring_view name,
                                     bool directory, WindowsStampStatus&) = 0;
    virtual WindowsSourceInspectionResult inspect(std::uintptr_t,
        std::optional<std::uint64_t>, const std::atomic_bool*) = 0;
    // A short read is allowed; zero means EOF. Output count must not exceed span.
    virtual bool read(std::uintptr_t, std::span<char>, std::size_t&, WindowsStampStatus&) = 0;
    virtual void close(std::uintptr_t) noexcept = 0;
};

// TEST-ONLY Windows private-metadata reader. Used only by an explicitly enabled
// fixture-copy candidate; default copier and all production targets exclude it.
// Not a source-tree reader, issuer or publication permit.
// Opens an existing snapshot directory; does not write or create anything.
// Accepts drive-absolute local NTFS paths only, at most 64 root components.
// The path must name the private snapshot root, not its keys directory.
//
// Pins the initial drive/ancestor chain, keys directory, and at most 256 hash
// buckets with no delete sharing. Every operation rechecks retained ancestors
// and reads fresh leaf bytes. It never caches file contents or successful checks.
// Relative opens cannot traverse symlinks, junctions or other reparse points.
// Mount/reparse changes, metadata-query failures and cancellation fail closed.
// Pinning can cause other rename/delete attempts to fail until destruction.
// A drive letter's DOS-device mapping itself is NOT pinned; this reader uses
// the initially opened volume, never re-resolves the drive name after open.
// This does not prove immutable data: pre-existing writable mappings can still
// change bytes, as can privileged/kernel writers. Metadata equality is not a
// freeze or a proof that concurrent mapped writes cannot escape observation.
//
// Handle bound: 1 drive + 64 root + 1 keys + 256 buckets + 1 leaf = 323.
// Memory: bounded path components/observations, <=32768 payload bytes and a
// 4096-byte read buffer (plus container allocation overhead).
// Single threaded except cancellation. Cancellation cannot interrupt a pending
// synchronous native operation. Errors are sticky and release all owned handles.
// Output remains unchanged on failure. Non-Windows native open is Unsupported.
class WindowsStampReader {
public:
    static std::unique_ptr<WindowsStampReader> open(std::wstring_view snapshot_root,
        WindowsStampStatus&, std::shared_ptr<std::atomic_bool> cancelled = {});
    static std::unique_ptr<WindowsStampReader> open_for_test(std::wstring_view snapshot_root,
        std::shared_ptr<WindowsStampBackendForTest>, WindowsStampStatus&,
        std::shared_ptr<std::atomic_bool> cancelled = {});
    ~WindowsStampReader();
    WindowsStampReader(const WindowsStampReader&) = delete;
    WindowsStampReader& operator=(const WindowsStampReader&) = delete;
    // Exactly 64 lowercase hex characters, matching keys/<first two>/<key>.
    // Success returns raw bytes only. The caller must still parse JSON and
    // validate path, kind and all expected record fields, then verify the source.
    bool read(std::string_view key, std::string& output, WindowsStampStatus&);
private:
    struct Impl;
    explicit WindowsStampReader(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> m_impl;
};

} // namespace stsync::desktop::test
