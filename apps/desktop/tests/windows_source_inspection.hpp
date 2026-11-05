#pragma once
#if !defined(STSYNC_BOOTSTRAP_TEST_BUILD)
#error "Windows source inspection requires the isolated test-support build."
#endif
#if defined(STSYNC_BOOTSTRAP_PRODUCTION_BUILD)
#error "Production and fixture bootstrap definitions must not be combined."
#endif

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <string>

namespace stsync::desktop::test {

// Portable values for the TEST-ONLY backend, checked against the Windows SDK in
// the native adapter. 0x40000 also names EA; directory-enumeration recall
// semantics must not be inferred from a handle metadata query.
namespace windows_source_metadata {
inline constexpr std::uint32_t file_type_disk = 0x0001;
inline constexpr std::uint32_t attribute_directory = 0x0010;
inline constexpr std::uint32_t attribute_reparse_point = 0x0400;
inline constexpr std::uint32_t attribute_offline = 0x1000;
inline constexpr std::uint32_t unsupported_attribute_0x40000 = 0x40000;
inline constexpr std::uint32_t attribute_recall_on_data_access = 0x400000;
} // namespace windows_source_metadata

struct WindowsSourceFileIdInfo {
    std::uint64_t volume_serial_number{};
    std::array<std::uint8_t, 16> file_id{};
    bool operator==(const WindowsSourceFileIdInfo&) const = default;
};
struct WindowsSourceBasicInfo {
    // Raw signed Windows 100 ns timestamp values, not converted wall times.
    std::int64_t creation_time{}, last_access_time{}, last_write_time{}, change_time{};
    std::uint32_t attributes{};
};
struct WindowsSourceStandardInfo {
    std::int64_t allocation_size{}, end_of_file{};
    std::uint32_t number_of_links{};
    bool delete_pending{}, directory{};
    bool operator==(const WindowsSourceStandardInfo&) const = default;
};
struct WindowsSourceAttributeTagInfo {
    std::uint32_t attributes{}, reparse_tag{};
    bool operator==(const WindowsSourceAttributeTagInfo&) const = default;
};
struct WindowsSourceMetadataSample {
    std::uint32_t file_type{};
    WindowsSourceFileIdInfo id;
    WindowsSourceBasicInfo basic;
    WindowsSourceStandardInfo standard;
    // ReparseTag is undefined without REPARSE_POINT and is normalized to zero.
    WindowsSourceAttributeTagInfo attribute_tag;
};
struct WindowsSourceObservation {
    WindowsSourceMetadataSample first, second;
};

enum class WindowsSourceInspectionError {
    None, Unsupported, InvalidHandle, Cancelled, QueryFailed, NotDisk,
    InconsistentMetadata, InvalidSize, DeletePending, HardLink, VolumeMismatch,
    ReparsePoint, UnsupportedAttribute, Changed
};
enum class WindowsSourceQuery {
    None, FileType, FileIdInfo, FileBasicInfo, FileStandardInfo, FileAttributeTagInfo
};
struct WindowsSourceInspectionStatus {
    WindowsSourceInspectionError code{WindowsSourceInspectionError::None};
    WindowsSourceQuery query{WindowsSourceQuery::None};
    unsigned sample_number{}; // 1 or 2 for a query/sample failure; 0 otherwise.
    std::uint32_t native_error{};
    std::string detail;
};
struct WindowsSourceInspectionResult {
    WindowsSourceInspectionStatus status;
    // Present only after both complete samples pass the narrow checks below.
    // Every error/cancellation returns an empty observation, never partial data.
    std::optional<WindowsSourceObservation> observation;
};

// TEST-ONLY injection seam. Implementations provide diagnostic metadata, not a
// trusted OS abstraction or an authorization source. No ownership is transferred.
struct WindowsSourceQueryResult {
    bool succeeded{};
    std::uint32_t native_error{};
};
class WindowsSourceQueryBackendForTest {
public:
    virtual ~WindowsSourceQueryBackendForTest() = default;
    virtual WindowsSourceQueryResult file_type(std::uintptr_t, std::uint32_t&) = 0;
    virtual WindowsSourceQueryResult file_id_info(std::uintptr_t, WindowsSourceFileIdInfo&) = 0;
    virtual WindowsSourceQueryResult basic_info(std::uintptr_t, WindowsSourceBasicInfo&) = 0;
    virtual WindowsSourceQueryResult standard_info(std::uintptr_t, WindowsSourceStandardInfo&) = 0;
    virtual WindowsSourceQueryResult attribute_tag_info(std::uintptr_t, WindowsSourceAttributeTagInfo&) = 0;
};

// TEST-ONLY metadata observation of an ALREADY OPEN borrowed Windows HANDLE.
// The caller must keep the same handle generation alive, without closing or
// rebinding it, for the entire synchronous call. The inspector never opens a
// path, duplicates/closes a handle, enumerates, reads content, or changes a file.
// Cancellation storage (if supplied) must also outlive the call. Cancellation
// is checked before/after each query; it cannot interrupt a blocking OS call.
//
// Two matching samples are only observations, NOT a capability, lease, freeze,
// snapshot, write exclusion, immutable-content or whole-tree consistency proof.
// Windows may delay timestamp updates; changes between samples can be missed.
// No pathname ancestry, local-volume scope, ADS exclusion, or exclusion of
// volume/device handles is established by FILE_TYPE_DISK or these queries.
// expected_volume only compares the caller's number; even a match proves none
// of those properties. Zero volume serials and all-zero 128-bit IDs are retained.
// Last-access time is recorded but never used to detect a change. This is not
// a complete filesystem permissions/attributes model or a production reader.
// Non-Windows native calls return Unsupported without interpreting the handle.
WindowsSourceInspectionResult inspect_windows_source_handle(
    std::uintptr_t borrowed_handle,
    std::optional<std::uint64_t> expected_volume = {},
    const std::atomic_bool* cancelled = nullptr);

// Explicit fake-backend policy entry: runs the SAME orchestration as the native
// adapter, on any platform. Passing fabricated metadata is not native acceptance.
WindowsSourceInspectionResult inspect_windows_source_handle_for_test(
    std::uintptr_t borrowed_handle, WindowsSourceQueryBackendForTest& backend,
    std::optional<std::uint64_t> expected_volume = {},
    const std::atomic_bool* cancelled = nullptr);

} // namespace stsync::desktop::test
