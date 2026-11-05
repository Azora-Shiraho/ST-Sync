#include "windows_source_inspection.hpp"

#include <limits>
#include <utility>

#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace stsync::desktop::test {
namespace {
using Error = WindowsSourceInspectionError;
using Query = WindowsSourceQuery;
using namespace windows_source_metadata;

bool is_cancelled(const std::atomic_bool* cancelled) {
    return cancelled && cancelled->load(std::memory_order_relaxed);
}

WindowsSourceInspectionStatus failure(Error code, std::string detail,
                                      unsigned sample_number = 0,
                                      Query query = Query::None,
                                      std::uint32_t native_error = 0) {
    return {code, query, sample_number, native_error, std::move(detail)};
}

template <typename Call>
bool query_metadata(Call&& call, Query query, unsigned sample_number,
                    const std::atomic_bool* cancelled,
                    WindowsSourceInspectionStatus& status) {
    if (is_cancelled(cancelled)) {
        status = failure(Error::Cancelled, "Cancelled before metadata query", sample_number, query);
        return false;
    }
    const WindowsSourceQueryResult result = call();
    if (is_cancelled(cancelled)) {
        status = failure(Error::Cancelled, "Cancelled after metadata query", sample_number, query);
        return false;
    }
    if (!result.succeeded) {
        status = failure(Error::QueryFailed, "Handle metadata query failed", sample_number,
                         query, result.native_error);
        return false;
    }
    return true;
}

WindowsSourceInspectionStatus check_sample(WindowsSourceMetadataSample& sample,
                                           std::optional<std::uint64_t> expected_volume,
                                           unsigned sample_number) {
    const auto reject = [sample_number](Error code, const char* detail) {
        return failure(code, detail, sample_number);
    };
    if (sample.basic.attributes != sample.attribute_tag.attributes ||
        sample.standard.directory != ((sample.basic.attributes & attribute_directory) != 0)) {
        return reject(Error::InconsistentMetadata, "Attribute and directory observations disagree");
    }
    if ((sample.basic.attributes & attribute_reparse_point) != 0) {
        // Reject every tag, including zero and unknown tags, when the bit is set.
        return reject(Error::ReparsePoint, "REPARSE_POINT attribute observed");
    }
    // The tag field has no defined meaning when REPARSE_POINT is absent.
    sample.attribute_tag.reparse_tag = 0;
    if ((sample.basic.attributes & attribute_offline) != 0) {
        return reject(Error::UnsupportedAttribute, "OFFLINE attribute observed");
    }
    if ((sample.basic.attributes & attribute_recall_on_data_access) != 0) {
        return reject(Error::UnsupportedAttribute, "RECALL_ON_DATA_ACCESS attribute observed");
    }
    if ((sample.basic.attributes & unsupported_attribute_0x40000) != 0) {
        return reject(Error::UnsupportedAttribute, "unsupported_attribute_0x40000");
    }
    if (sample.standard.allocation_size < 0 || sample.standard.end_of_file < 0) {
        return reject(Error::InvalidSize, "Negative allocation size or end of file observed");
    }
    if (sample.standard.delete_pending) {
        return reject(Error::DeletePending, "Delete-pending handle observed");
    }
    if (!sample.standard.directory && sample.standard.number_of_links != 1) {
        return reject(Error::HardLink, "Non-directory link count must be exactly one");
    }
    if (expected_volume && sample.id.volume_serial_number != *expected_volume) {
        return reject(Error::VolumeMismatch, "Volume serial differs from caller's comparison value");
    }
    return {};
}

bool take_sample(std::uintptr_t handle, WindowsSourceQueryBackendForTest& backend,
                 std::optional<std::uint64_t> expected_volume,
                 const std::atomic_bool* cancelled, unsigned sample_number,
                 WindowsSourceMetadataSample& sample, WindowsSourceInspectionStatus& status) {
    const auto query = [&](Query kind, auto&& call) {
        return query_metadata(std::forward<decltype(call)>(call), kind, sample_number,
                              cancelled, status);
    };
    if (!query(Query::FileType, [&] { return backend.file_type(handle, sample.file_type); })) return false;
    if (sample.file_type != file_type_disk) {
        status = failure(Error::NotDisk, "Only FILE_TYPE_DISK is inspected", sample_number, Query::FileType);
        return false;
    }
    if (!query(Query::FileIdInfo, [&] { return backend.file_id_info(handle, sample.id); }) ||
        !query(Query::FileBasicInfo, [&] { return backend.basic_info(handle, sample.basic); }) ||
        !query(Query::FileStandardInfo, [&] { return backend.standard_info(handle, sample.standard); }) ||
        !query(Query::FileAttributeTagInfo, [&] { return backend.attribute_tag_info(handle, sample.attribute_tag); })) {
        return false;
    }
    status = check_sample(sample, expected_volume, sample_number);
    return status.code == Error::None;
}

bool same_observed_metadata(const WindowsSourceMetadataSample& a, const WindowsSourceMetadataSample& b) {
    return a.file_type == b.file_type && a.id == b.id && a.standard == b.standard &&
        a.attribute_tag == b.attribute_tag && a.basic.creation_time == b.basic.creation_time &&
        a.basic.last_write_time == b.basic.last_write_time && a.basic.change_time == b.basic.change_time &&
        a.basic.attributes == b.basic.attributes;
}

#if defined(_WIN32)
static_assert(file_type_disk == FILE_TYPE_DISK);
static_assert(attribute_directory == FILE_ATTRIBUTE_DIRECTORY);
static_assert(attribute_reparse_point == FILE_ATTRIBUTE_REPARSE_POINT);
static_assert(attribute_offline == FILE_ATTRIBUTE_OFFLINE);
static_assert(unsupported_attribute_0x40000 == FILE_ATTRIBUTE_EA);
static_assert(unsupported_attribute_0x40000 == FILE_ATTRIBUTE_RECALL_ON_OPEN);
static_assert(attribute_recall_on_data_access == FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS);
static_assert(sizeof(FILE_ID_128) == 16);
static_assert(sizeof(FILE_ID_INFO{}.FileId.Identifier) == 16);
static_assert(sizeof(FILE_ID_INFO{}.VolumeSerialNumber) == sizeof(std::uint64_t));
static_assert(sizeof(HANDLE) == sizeof(std::uintptr_t));

class NativeQueryBackend final : public WindowsSourceQueryBackendForTest {
    template <typename Info>
    static WindowsSourceQueryResult get(std::uintptr_t handle, FILE_INFO_BY_HANDLE_CLASS kind, Info& info) {
        if (!GetFileInformationByHandleEx(reinterpret_cast<HANDLE>(handle), kind, &info,
                                          static_cast<DWORD>(sizeof info))) {
            return {false, GetLastError()};
        }
        return {true, 0};
    }
public:
    WindowsSourceQueryResult file_type(std::uintptr_t handle, std::uint32_t& output) override {
        SetLastError(ERROR_SUCCESS);
        output = GetFileType(reinterpret_cast<HANDLE>(handle));
        if (output == FILE_TYPE_UNKNOWN) {
            const DWORD error = GetLastError();
            if (error != ERROR_SUCCESS) return {false, error};
        }
        return {true, 0};
    }
    WindowsSourceQueryResult file_id_info(std::uintptr_t handle, WindowsSourceFileIdInfo& output) override {
        FILE_ID_INFO info{};
        const auto result = get(handle, FileIdInfo, info);
        if (result.succeeded) {
            output.volume_serial_number = info.VolumeSerialNumber;
            for (std::size_t i = 0; i < output.file_id.size(); ++i) output.file_id[i] = info.FileId.Identifier[i];
        }
        return result; // No legacy 64-bit file ID fallback.
    }
    WindowsSourceQueryResult basic_info(std::uintptr_t handle, WindowsSourceBasicInfo& output) override {
        FILE_BASIC_INFO info{};
        const auto result = get(handle, FileBasicInfo, info);
        if (result.succeeded) {
            output = {info.CreationTime.QuadPart, info.LastAccessTime.QuadPart, info.LastWriteTime.QuadPart,
                      info.ChangeTime.QuadPart, info.FileAttributes};
        }
        return result;
    }
    WindowsSourceQueryResult standard_info(std::uintptr_t handle, WindowsSourceStandardInfo& output) override {
        FILE_STANDARD_INFO info{};
        const auto result = get(handle, FileStandardInfo, info);
        if (result.succeeded) {
            output = {info.AllocationSize.QuadPart, info.EndOfFile.QuadPart, info.NumberOfLinks,
                      info.DeletePending != FALSE, info.Directory != FALSE};
        }
        return result;
    }
    WindowsSourceQueryResult attribute_tag_info(std::uintptr_t handle, WindowsSourceAttributeTagInfo& output) override {
        FILE_ATTRIBUTE_TAG_INFO info{};
        const auto result = get(handle, FileAttributeTagInfo, info);
        if (result.succeeded) output = {info.FileAttributes, info.ReparseTag};
        return result;
    }
};
#endif
} // namespace

WindowsSourceInspectionResult inspect_windows_source_handle_for_test(
    std::uintptr_t borrowed_handle, WindowsSourceQueryBackendForTest& backend,
    std::optional<std::uint64_t> expected_volume, const std::atomic_bool* cancelled) {
    if (is_cancelled(cancelled)) return {failure(Error::Cancelled, "Cancelled before inspection"), {}};
    if (borrowed_handle == 0 || borrowed_handle == std::numeric_limits<std::uintptr_t>::max()) {
        return {failure(Error::InvalidHandle, "Null or INVALID_HANDLE_VALUE borrowed handle"), {}};
    }
    WindowsSourceObservation observation;
    WindowsSourceInspectionStatus status;
    if (!take_sample(borrowed_handle, backend, expected_volume, cancelled, 1, observation.first, status) ||
        !take_sample(borrowed_handle, backend, expected_volume, cancelled, 2, observation.second, status)) {
        return {std::move(status), {}};
    }
    if (is_cancelled(cancelled)) return {failure(Error::Cancelled, "Cancelled after inspection"), {}};
    if (!same_observed_metadata(observation.first, observation.second)) {
        return {failure(Error::Changed, "Metadata samples differ", 2), {}};
    }
    return {{}, observation};
}

WindowsSourceInspectionResult inspect_windows_source_handle(
    std::uintptr_t borrowed_handle, std::optional<std::uint64_t> expected_volume,
    const std::atomic_bool* cancelled) {
#if defined(_WIN32)
    NativeQueryBackend backend;
    return inspect_windows_source_handle_for_test(borrowed_handle, backend, expected_volume, cancelled);
#else
    (void)borrowed_handle;
    (void)expected_volume;
    (void)cancelled;
    return {failure(Error::Unsupported, "Native Windows handle inspection is unavailable on this platform"), {}};
#endif
}
} // namespace stsync::desktop::test
