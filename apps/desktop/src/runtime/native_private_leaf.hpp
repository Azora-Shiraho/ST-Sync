#pragma once
#include "snapshot_capture_budget.hpp"
#if defined(STSYNC_OWNED_COPY_TEST_BUILD) && defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Private copy injection must not enter a production build."
#endif
#include "stsync/core/sha256.hpp"
#include <memory>
#include <span>
#include <string_view>

namespace stsync::desktop::snapshot {
enum class PrivateLeafError { None, Unsupported, InvalidArgument, Create, Write, Flush,
    ReduceAccess, Verify, Read, Limit, InvalidState, Cleanup, CreateQuarantined, IoQuarantined };
struct PrivateLeafStatus {
    PrivateLeafError error{PrivateLeafError::None};
    std::uint32_t native_error{};
    bool cleanup_failed{};
    std::uint32_t cleanup_native_error{};
};
enum class PrivateLeafCreateOutcome { Created, TerminalFailure, Quarantine };
// Only exact native success authorizes reading create outputs. Error severity
// is terminal but confers no handle ownership; pending/warnings/information and
// contradictory success require bounded quarantine, never guessed cleanup.
PrivateLeafCreateOutcome classify_private_leaf_create_result(std::uint32_t call_status,
    std::uint32_t completion_status, std::uint64_t information, bool valid_handle) noexcept;

enum class PrivateLeafIoOutcome { Completed, Failed, Quarantine };
// A failed Win32 call never authorizes reading its count output. ERROR_IO_PENDING
// is 997; the Windows adapter verifies that value against its SDK. Completion
// with an impossible byte count is rejected without publishing output.
constexpr PrivateLeafIoOutcome classify_private_leaf_io_result(bool succeeded,
    std::uint32_t native_error, std::uint64_t reported, std::uint64_t requested) noexcept {
    if (!succeeded) return native_error == 997 ? PrivateLeafIoOutcome::Quarantine : PrivateLeafIoOutcome::Failed;
    return reported <= requested ? PrivateLeafIoOutcome::Completed : PrivateLeafIoOutcome::Failed;
}

enum class PrivateLeafPhase { Writing, ReadOnlyVerified, Failed, Closed };

class NativeCopyParent;
class PrivateLeafBackend;
// One transient private leaf, NOT a durable private directory, immutable source
// proof, authenticated grant, full-tree seal, or restartable stage. All methods
// are serialized by the owner. The borrowed parent must remain alive throughout
// create. NativeCopyParent establishes local directory/object and private ACL
// checks. Placement outside the source and real held-job binding remain caller obligations. Maximum 1 GiB per object (not per
// job), 64 KiB per append/read. No path/handle escapes. No source/publication qualification.
// Windows uses FILE_CREATE + share=0 + DELETE_ON_CLOSE and closes only its own
// created handles. Reduced rights are not Linux kernel seals and do not protect
// against privileged actors. Last owned handle close lets the kernel remove the
// transient file, including after a normal process exit; cleanup is not durable
// recovery evidence. Call discard() to observe a close failure; destruction is
// best-effort and cannot report one. No pathname retry or broader deletion.
// Unexpected pending I/O preserves its copied buffer, count, pinned duplicate
// and this leaf's handles in one bounded process-wide quarantine. That leaf's
// discard never reports drained/closed afterward. This is not auto recovery.
class NativePrivateLeaf final {
public:
    static std::unique_ptr<NativePrivateLeaf> create(const NativeCopyParent& parent,
        std::uint64_t maximum_bytes, PrivateLeafStatus&);
#if defined(STSYNC_OWNED_COPY_TEST_BUILD)
    static std::unique_ptr<NativePrivateLeaf> create_for_test(std::uintptr_t parent,
        std::u16string_view name, std::uint64_t maximum_bytes,
        std::unique_ptr<PrivateLeafBackend>, PrivateLeafStatus&);
#endif
    ~NativePrivateLeaf();
    NativePrivateLeaf(const NativePrivateLeaf&) = delete;
    NativePrivateLeaf& operator=(const NativePrivateLeaf&) = delete;
    bool append(std::span<const std::byte>, PrivateLeafStatus&);
    // Flush, drop writable access, then reread all bytes plus EOF and compare
    // against the digest of accepted appends. Any failure invalidates the leaf.
    bool finish(PrivateLeafStatus&);
    // Returns false without modifying output/count on error; prior returned
    // bytes are historical and cannot be retracted after a later failure.
    bool read_at(std::uint64_t, std::span<std::byte>, std::size_t&, PrivateLeafStatus&);
    bool discard(PrivateLeafStatus&) noexcept;
    PrivateLeafPhase phase() const noexcept { return phase_; }
    std::uint64_t size() const noexcept { return size_; }
private:
    explicit NativePrivateLeaf(std::unique_ptr<PrivateLeafBackend>, std::uint64_t);
    static std::unique_ptr<NativePrivateLeaf> create_owned(std::uintptr_t, std::u16string_view,
        std::uint64_t, std::unique_ptr<PrivateLeafBackend>, PrivateLeafStatus&);
    bool fail(PrivateLeafStatus&, PrivateLeafError);
    std::unique_ptr<PrivateLeafBackend> backend_;
    std::uint64_t maximum_{}, size_{};
    core::Sha256 hash_;
    PrivateLeafPhase phase_{PrivateLeafPhase::Writing};
    PrivateLeafStatus failure_;
};
} // namespace stsync::desktop::snapshot

