#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace stsync::desktop::detail {
using VssIdentifier = std::array<std::uint8_t, 16>;

// Expected identities come from the requester's existing ownership record, not
// network input or persisted diagnostic output. This record is not a capability.
struct VssSnapshotExpectation {
    VssIdentifier snapshot{}, snapshot_set{}, provider{};
    std::wstring original_volume;
};
struct VssSnapshotMetadata {
    VssIdentifier snapshot{}, snapshot_set{}, provider{};
    std::wstring original_volume, device_object;
    std::int32_t snapshot_count{};
    bool created{};
    bool imported{}, transportable{}, exposed_locally{}, exposed_remotely{};
    bool persistent{}, no_auto_release{};
};
enum class VssSnapshotInspectionError {
    None, Unsupported, InvalidExpectation, QueryFailed, MissingProperty,
    IdentityMismatch, VolumeMismatch, InvalidDeviceObject, NotCreated,
    UnsupportedSnapshot
};
struct VssSnapshotInspection {
    VssSnapshotInspectionError error{VssSnapshotInspectionError::Unsupported};
    std::uint32_t native_hresult{};
    std::optional<VssSnapshotMetadata> metadata;
};

// Pure validation of observations only; accepting fabricated values never grants
// source access. A property query cannot prove handle/path mapping, immutability,
// application drain, authorization, ownership, or safe cleanup/read lifetimes.
VssSnapshotInspection validate_vss_snapshot_metadata(
    const VssSnapshotExpectation& expected, VssSnapshotMetadata observed);

} // namespace stsync::desktop::detail

#ifdef _WIN32
#include <windows.h>
#include <vss.h>
#include <vswriter.h>
#include <vsbackup.h>
namespace stsync::desktop::detail {
// Read-only native query for ONE existing snapshot. Caller retains the backup
// component on its serialized COM worker and has already drained its creation
// operation. This function never creates/deletes snapshots, exposes volumes,
// opens files, changes VSS configuration, or issues production source proofs.
// Successful query allocations are released with VssFreeSnapshotProperties on
// every subsequent path, including validation failure and allocation exceptions.
VssSnapshotInspection inspect_native_vss_snapshot(
    IVssBackupComponents& components, const VssSnapshotExpectation& expected);
} // namespace stsync::desktop::detail
#endif

