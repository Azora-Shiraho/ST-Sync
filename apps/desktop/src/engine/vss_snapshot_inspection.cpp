#include "vss_snapshot_inspection.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>
#ifdef _WIN32
#include <cstring>
#endif

namespace stsync::desktop::detail {
namespace {
bool nonzero(const VssIdentifier& id) {
    return std::any_of(id.begin(), id.end(), [](auto v) { return v != 0; });
}
wchar_t ascii_lower(wchar_t c) { return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c + (L'a' - L'A')) : c; }
bool equal_ascii(const std::wstring& a, const std::wstring& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
        [](wchar_t x, wchar_t y) { return ascii_lower(x) == ascii_lower(y); });
}
bool volume_name(const std::wstring& value) {
    // Only a canonical local volume GUID root, never UNC, a drive path, a
    // nested directory, an embedded NUL, or a prefix match.
    const std::wstring prefix = L"\\\\?\\Volume{";
    if (value.size() != prefix.size() + 36 + 2 ||
        !equal_ascii(value.substr(0, prefix.size()), prefix) ||
        value.substr(value.size() - 2) != L"}\\") return false;
    const auto guid = value.substr(prefix.size(), 36);
    for (std::size_t i = 0; i != guid.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (guid[i] != L'-') return false;
        } else {
            const auto c = ascii_lower(guid[i]);
            if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return false;
        }
    }
    return true;
}
bool valid_expectation(const VssSnapshotExpectation& value) {
    return nonzero(value.snapshot) && nonzero(value.snapshot_set) &&
        nonzero(value.provider) && volume_name(value.original_volume);
}
bool device_object(const std::wstring& value) {
    const std::wstring prefix = L"\\\\?\\GLOBALROOT\\Device\\HarddiskVolumeShadowCopy";
    if (value.size() <= prefix.size() || value.size() > prefix.size() + 10 ||
        !equal_ascii(value.substr(0, prefix.size()), prefix)) return false;
    return std::all_of(value.begin() + static_cast<std::ptrdiff_t>(prefix.size()), value.end(),
        [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}
VssSnapshotInspection fail(VssSnapshotInspectionError code, std::uint32_t hresult = 0) {
    return {code, hresult, std::nullopt};
}
}

VssSnapshotInspection validate_vss_snapshot_metadata(
    const VssSnapshotExpectation& expected, VssSnapshotMetadata observed) {
    if (!valid_expectation(expected)) return fail(VssSnapshotInspectionError::InvalidExpectation);
    if (observed.snapshot != expected.snapshot || observed.snapshot_set != expected.snapshot_set ||
        observed.provider != expected.provider) return fail(VssSnapshotInspectionError::IdentityMismatch);
    if (!volume_name(observed.original_volume) ||
        !equal_ascii(observed.original_volume, expected.original_volume))
        return fail(VssSnapshotInspectionError::VolumeMismatch);
    if (!device_object(observed.device_object)) return fail(VssSnapshotInspectionError::InvalidDeviceObject);
    if (!observed.created) return fail(VssSnapshotInspectionError::NotCreated);
    if (observed.snapshot_count != 1 || observed.imported || observed.transportable ||
        observed.exposed_locally || observed.exposed_remotely || observed.persistent || observed.no_auto_release)
        return fail(VssSnapshotInspectionError::UnsupportedSnapshot);
    return {VssSnapshotInspectionError::None, 0, std::move(observed)};
}

#ifdef _WIN32
namespace {
VssIdentifier id_bytes(const GUID& id) {
    VssIdentifier bytes{};
    static_assert(sizeof(id) == sizeof(VssIdentifier));
    std::memcpy(bytes.data(), &id, bytes.size());
    return bytes;
}
}
VssSnapshotInspection inspect_native_vss_snapshot(
    IVssBackupComponents& components, const VssSnapshotExpectation& expected) {
    if (!valid_expectation(expected)) return fail(VssSnapshotInspectionError::InvalidExpectation);
    GUID snapshot{};
    static_assert(sizeof(snapshot) == sizeof(VssIdentifier));
    std::memcpy(&snapshot, expected.snapshot.data(), sizeof(snapshot));
    VSS_SNAPSHOT_PROP properties{};
    // Release successful query allocations even when validation or allocation
    // of the copied strings throws. Failed queries have no valid output to free.
    const auto result = components.GetSnapshotProperties(snapshot, &properties);
    if (result != S_OK)
        return fail(VssSnapshotInspectionError::QueryFailed, static_cast<std::uint32_t>(result));
    struct PropertyOwner {
        VSS_SNAPSHOT_PROP& value;
        ~PropertyOwner() { VssFreeSnapshotProperties(&value); }
    } owner{properties};
    if (!properties.m_pwszOriginalVolumeName || !properties.m_pwszSnapshotDeviceObject)
        return fail(VssSnapshotInspectionError::MissingProperty);
    VssSnapshotMetadata observed;
    observed.snapshot = id_bytes(properties.m_SnapshotId);
    observed.snapshot_set = id_bytes(properties.m_SnapshotSetId);
    observed.provider = id_bytes(properties.m_ProviderId);
    observed.original_volume = properties.m_pwszOriginalVolumeName;
    observed.device_object = properties.m_pwszSnapshotDeviceObject;
    observed.snapshot_count = properties.m_lSnapshotsCount;
    observed.created = properties.m_eStatus == VSS_SS_CREATED;
    observed.imported = (properties.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_IMPORTED) != 0;
    observed.transportable = (properties.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_TRANSPORTABLE) != 0;
    observed.exposed_locally = (properties.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_EXPOSED_LOCALLY) != 0;
    observed.exposed_remotely = (properties.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_EXPOSED_REMOTELY) != 0;
    observed.persistent = (properties.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_PERSISTENT) != 0;
    observed.no_auto_release = (properties.m_lSnapshotAttributes & VSS_VOLSNAP_ATTR_NO_AUTO_RELEASE) != 0;
    return validate_vss_snapshot_metadata(expected, std::move(observed));
}
#endif
} // namespace stsync::desktop::detail

