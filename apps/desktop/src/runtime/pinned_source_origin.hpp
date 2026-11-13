#pragma once
#include "native_private_leaf.hpp"
#include "snapshot_capture_budget.hpp"
#include "owned_vss_capture.hpp"
#include "source_directory_identity.hpp"
#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <vector>
namespace stsync::desktop::snapshot {
class NativeCopyParent;
enum class SnapshotFileError { None, Unsupported, InvalidArgument, Revoked, Busy, Open, Metadata,
    Changed, VolumeMismatch, Mapping, Read, Limit, Target, Cleanup, Uncertain, Exception };
struct SnapshotFileStatus {
    SnapshotFileError error{SnapshotFileError::None};
    std::uint32_t native_error{};
    PrivateLeafStatus target;
};
struct SnapshotFileCopyResult {
    std::unique_ptr<NativePrivateLeaf> content;
    std::unique_ptr<NativePrivateLeaf> cleanup_pending;
    SnapshotFileStatus status;
    bool resources_drained{true};
};
// Resource inventory from one borrowed snapshot, not a source authority.
struct SnapshotTreeEntry {
    std::vector<std::u16string> components;
    std::array<std::uint8_t,16> identity{};
    std::uint64_t volume{}, size{};
    bool directory{};
    bool operator==(const SnapshotTreeEntry&) const = default;
};
struct SnapshotTreeInventory {
    std::vector<SnapshotTreeEntry> entries;
    SnapshotFileStatus status;
    bool completed{},resources_drained{true};
};
// Native resource binding, not browser/writer/held-job/source authority. Inputs
// must come from the authenticated controller; the reported identity is only an
// observation for that controller to compare with its actual captured object.
// No backend injection, raw handle or test-issued lease in the public API.
// Exactly one origin per helper; use on its synchronous COM owner thread only.
class PinnedSourceOrigin final {
public:
    static std::unique_ptr<PinnedSourceOrigin> open(const std::filesystem::path& source,
        std::shared_ptr<const std::atomic_bool> cancelled,
        std::chrono::steady_clock::time_point fixed_deadline,
        CaptureStillCurrent still_current, SnapshotFileStatus&);
    // expected must be received from the actual holder over authenticated private IPC.
    // A matching caller struct does not itself authorize source publication.
    static std::unique_ptr<PinnedSourceOrigin> open_bound(const std::filesystem::path& source,
        const SourceDirectoryIdentity& expected, std::shared_ptr<const std::atomic_bool> cancelled,
        std::chrono::steady_clock::time_point fixed_deadline,
        CaptureStillCurrent still_current, SnapshotFileStatus&,SnapshotCaptureBudget budget={});
    ~PinnedSourceOrigin();
    PinnedSourceOrigin(const PinnedSourceOrigin&)=delete;
    PinnedSourceOrigin& operator=(const PinnedSourceOrigin&)=delete;
    const SourceDirectoryIdentity& identity() const noexcept;
    bool current(SnapshotFileStatus&) noexcept;
    // Explicit owner-thread close so a composition can observe cleanup failure.
    bool close(SnapshotFileStatus&) noexcept;
    // Denial-only actual-handle source exclusion, not an authorization token.
    bool allows_private_parent(const NativeCopyParent&,SnapshotFileStatus&) noexcept;
    // Only inside this actual borrowed VSS callback: no source reader, handle,
    // or view escapes. Path components are relative to the pinned source root.
    // Maps actual owned shadow root, reads synchronously into a new private leaf,
    // verifies leaf bytes, samples source again, and rechecks both revocations.
    // A returned leaf is resource content only, NEVER publication qualification.
    // Bounds across this origin are explicit; defaults 8192 attempts / 64MiB.
    // Exhaustive bounded inventory in the same owned snapshot. No live-path
    // traversal or caller-provided list. Exceeding any budget fails the whole capture.
    SnapshotTreeInventory enumerate_tree(const BorrowedOwnedSnapshot&,const NativeCopyParent&);
    SnapshotFileCopyResult copy_file(const BorrowedOwnedSnapshot&,
        const std::vector<std::u16string>& relative_components, const NativeCopyParent&,
        const SnapshotTreeEntry* expected_inventory = nullptr);
private:
    struct Impl;
    explicit PinnedSourceOrigin(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
}
