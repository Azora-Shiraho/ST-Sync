#include "windows_flat_source.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <type_traits>
#include <utility>

#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#endif

namespace stsync::desktop::test {
namespace {
using Error = WindowsFlatError;
constexpr std::size_t enumeration_buffer_bytes = 64 * 1024;
constexpr std::size_t maximum_name_units = 255;
constexpr std::size_t record_alignment = 8;

bool fail(WindowsFlatStatus& status, Error code, const char* detail,
          std::uint32_t native = 0) noexcept {
    status.code = code;
    status.native_error = native;
    try { status.detail = detail; } catch (...) { status.detail.clear(); }
    return false;
}

// FILE_ID_EXTD_DIR_INFORMATION, FileIdExtdDirectoryInformation (60).
// The variable-length UTF-16 name starts at byte 88, not sizeof the SDK
// structure with its one-element FileName array and trailing C++ padding.
// https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-file_id_extd_dir_information
struct alignas(record_alignment) DirectoryRecordPrefix {
    std::uint32_t next_entry_offset;
    std::uint32_t file_index;
    std::int64_t creation_time;
    std::int64_t last_access_time;
    std::int64_t last_write_time;
    std::int64_t change_time;
    std::int64_t end_of_file;
    std::int64_t allocation_size;
    std::uint32_t attributes;
    std::uint32_t name_bytes;
    std::uint32_t ea_size;
    std::uint32_t reparse_tag;
    std::array<std::uint8_t, 16> file_id;
};
static_assert(std::is_trivially_copyable_v<DirectoryRecordPrefix>);
static_assert(std::is_standard_layout_v<DirectoryRecordPrefix>);
static_assert(alignof(DirectoryRecordPrefix) == record_alignment);
static_assert(sizeof(DirectoryRecordPrefix) == 88);
static_assert(offsetof(DirectoryRecordPrefix, next_entry_offset) == 0);
static_assert(offsetof(DirectoryRecordPrefix, file_index) == 4);
static_assert(offsetof(DirectoryRecordPrefix, creation_time) == 8);
static_assert(offsetof(DirectoryRecordPrefix, last_access_time) == 16);
static_assert(offsetof(DirectoryRecordPrefix, last_write_time) == 24);
static_assert(offsetof(DirectoryRecordPrefix, change_time) == 32);
static_assert(offsetof(DirectoryRecordPrefix, end_of_file) == 40);
static_assert(offsetof(DirectoryRecordPrefix, allocation_size) == 48);
static_assert(offsetof(DirectoryRecordPrefix, attributes) == 56);
static_assert(offsetof(DirectoryRecordPrefix, name_bytes) == 60);
static_assert(offsetof(DirectoryRecordPrefix, ea_size) == 64);
static_assert(offsetof(DirectoryRecordPrefix, reparse_tag) == 68);
static_assert(offsetof(DirectoryRecordPrefix, file_id) == 72);
static_assert(sizeof(char16_t) == 2);

// No pointer is reinterpreted as a native record or WCHAR string. Validate
// each prefix and its entire name before memcpy, including the last record.
// This pure parser also permits host-side malformed-buffer regression tests.
[[maybe_unused]] bool validate_records(std::span<const std::byte> bytes,
                                      WindowsFlatStatus& status) noexcept {
    if (bytes.empty() || bytes.size() > enumeration_buffer_bytes)
        return fail(status, Error::Enumeration, "Invalid native directory byte count");
    std::size_t offset = 0;
    for (;;) {
        const auto remaining = bytes.size() - offset;
        if (offset % record_alignment != 0 || remaining < sizeof(DirectoryRecordPrefix))
            return fail(status, Error::Enumeration, "Truncated or unaligned directory prefix");
        DirectoryRecordPrefix prefix{};
        std::memcpy(&prefix, bytes.data() + offset, sizeof prefix);
        if (prefix.name_bytes == 0 || prefix.name_bytes % sizeof(char16_t) != 0 ||
            prefix.name_bytes > maximum_name_units * sizeof(char16_t))
            return fail(status, Error::Enumeration, "Invalid native directory name length");
        const auto record_bytes = sizeof prefix + prefix.name_bytes;
        if (record_bytes > remaining)
            return fail(status, Error::Enumeration, "Truncated native directory name");
        if (prefix.end_of_file < 0 || prefix.allocation_size < 0)
            return fail(status, Error::Enumeration, "Negative native directory entry size");
        for (std::size_t i = 0; i < prefix.name_bytes; i += sizeof(char16_t)) {
            char16_t unit{};
            std::memcpy(&unit, bytes.data() + offset + sizeof prefix + i, sizeof unit);
            if (unit == u'\0' || unit == u'\\' || unit == u'/' || unit == u':')
                return fail(status, Error::Enumeration, "Native directory name is not one component");
        }
        if (prefix.next_entry_offset == 0) {
            // The last name need not be padded. Allow only its optional final
            // alignment bytes, never another unlinked record or unused buffer.
            const auto aligned_bytes = (record_bytes + record_alignment - 1) & ~(record_alignment - 1);
            if (remaining > aligned_bytes)
                return fail(status, Error::Enumeration, "Unexpected bytes after final directory record");
            return true;
        }
        const auto advance = static_cast<std::size_t>(prefix.next_entry_offset);
        if (advance % record_alignment != 0 || advance < record_bytes ||
            advance > remaining || remaining - advance < sizeof(DirectoryRecordPrefix))
            return fail(status, Error::Enumeration, "Invalid native directory next offset");
        offset += advance;
    }
}

#if defined(_WIN32)
// Explicit WDK constants keep the user-mode SDK dependency narrow. There is
// no older information-class fallback and no Win32 pathname enumeration.
constexpr ULONG nt_open = 1;
constexpr ULONG nt_opened = 1;
constexpr ULONG nt_directory = 0x00000001;
constexpr ULONG nt_synchronous = 0x00000020; // FILE_SYNCHRONOUS_IO_NONALERT
constexpr ULONG nt_non_directory = 0x00000040;
constexpr ULONG nt_open_reparse = 0x00200000;
constexpr ULONG object_case_insensitive = 0x00000040;
constexpr ULONG object_dont_reparse = 0x00001000;
constexpr FILE_INFORMATION_CLASS id_extd_directory_information = static_cast<FILE_INFORMATION_CLASS>(60);
constexpr NTSTATUS nt_success = 0;
constexpr NTSTATUS nt_pending = 0x00000103;
constexpr std::uint32_t nt_no_more_files = 0x80000006;

static_assert(sizeof(WCHAR) == sizeof(char16_t));
static_assert(sizeof(ULONG) == sizeof(std::uint32_t));
static_assert(sizeof(LARGE_INTEGER) == sizeof(std::int64_t));
static_assert(sizeof(FILE_ID_128) == 16);
static_assert(sizeof(HANDLE) == sizeof(std::uintptr_t));
// The SDK's Win32 structure has the same documented field layout as the NT
// class. Check it when building Windows, rather than trusting host ABI tests.
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, NextEntryOffset) == 0);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, FileIndex) == 4);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, CreationTime) == 8);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, LastAccessTime) == 16);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, LastWriteTime) == 24);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, ChangeTime) == 32);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, EndOfFile) == 40);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, AllocationSize) == 48);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, FileAttributes) == 56);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, FileNameLength) == 60);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, EaSize) == 64);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, ReparsePointTag) == 68);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, FileId) == 72);
static_assert(offsetof(FILE_ID_EXTD_DIR_INFO, FileName) == sizeof(DirectoryRecordPrefix));

using NtCreateFileFunction = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
using NtQueryDirectoryFileFunction = NTSTATUS (NTAPI*)(HANDLE, HANDLE, PIO_APC_ROUTINE,
    PVOID, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS, BOOLEAN,
    PUNICODE_STRING, BOOLEAN);

bool valid_handle(std::uintptr_t value) noexcept {
    return value != 0 && value != std::numeric_limits<std::uintptr_t>::max();
}
bool volume_root(std::wstring_view path) noexcept {
    if (path.size() != 49 || !path.starts_with(L"\\\\?\\Volume{") || path.substr(47) != L"}\\") return false;
    for (std::size_t i = 11; i < 47; ++i) {
        if (i == 19 || i == 24 || i == 29 || i == 34) {
            if (path[i] != L'-') return false;
        } else if (!((path[i] >= L'0' && path[i] <= L'9') ||
                     (path[i] >= L'a' && path[i] <= L'f') ||
                     (path[i] >= L'A' && path[i] <= L'F'))) return false;
    }
    return true;
}

class NativeBackend final : public WindowsFlatBackendForTest {
    NtCreateFileFunction create_file{};
    NtQueryDirectoryFileFunction query_directory{};
    alignas(record_alignment) std::array<std::byte, enumeration_buffer_bytes> buffer{};
    std::uintptr_t cursor_handle{}; // Borrowed from the owning source's pinned root.
    std::size_t buffered_bytes{}, cursor_offset{};
    bool exhausted{};

    std::uintptr_t open_native(std::uintptr_t parent, std::wstring_view name,
                               bool directory, ULONG object_flags, WindowsFlatStatus& status) {
        UNICODE_STRING native_name{};
        native_name.Buffer = const_cast<PWSTR>(name.data());
        native_name.Length = static_cast<USHORT>(name.size() * sizeof(WCHAR));
        native_name.MaximumLength = native_name.Length;
        OBJECT_ATTRIBUTES attributes{};
        attributes.Length = static_cast<ULONG>(sizeof attributes);
        attributes.RootDirectory = reinterpret_cast<HANDLE>(parent);
        attributes.ObjectName = &native_name;
        attributes.Attributes = object_flags;
        IO_STATUS_BLOCK io{};
        io.Status = nt_pending;
        HANDLE handle{};
        const ACCESS_MASK access = FILE_READ_ATTRIBUTES | SYNCHRONIZE |
            (directory ? (FILE_LIST_DIRECTORY | FILE_TRAVERSE) : FILE_READ_DATA);
        const ULONG share = directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ;
        const auto result = create_file(&handle, access, &attributes, &io, nullptr, 0,
            share, nt_open, nt_synchronous | nt_open_reparse |
            (directory ? nt_directory : nt_non_directory), nullptr, 0);
        // All owned opens are synchronous. Pending/informational results are
        // not completion and never authorize use of a possibly partial handle.
        if (result != nt_success || io.Status != nt_success || io.Information != nt_opened ||
            !valid_handle(reinterpret_cast<std::uintptr_t>(handle))) {
            if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
            fail(status, Error::Open, "Native open did not complete",
                 static_cast<std::uint32_t>(result != nt_success ? result : io.Status));
            return 0;
        }
        status = {};
        return reinterpret_cast<std::uintptr_t>(handle);
    }

    bool refill(bool restart, WindowsFlatStatus& status) {
        buffered_bytes = 0;
        cursor_offset = 0;
        IO_STATUS_BLOCK io{};
        io.Status = nt_pending;
        const auto result = query_directory(reinterpret_cast<HANDLE>(cursor_handle), nullptr,
            nullptr, nullptr, &io, buffer.data(), static_cast<ULONG>(buffer.size()),
            id_extd_directory_information, static_cast<BOOLEAN>(FALSE), nullptr, static_cast<BOOLEAN>(restart));
        const auto returned_status = static_cast<std::uint32_t>(result);
        const auto completed_status = static_cast<std::uint32_t>(io.Status);
        if (io.Information > buffer.size())
            return fail(status, Error::Enumeration, "Native directory byte count exceeds buffer", returned_status);
        if (returned_status == nt_no_more_files && completed_status == nt_no_more_files && io.Information == 0) {
            exhausted = true;
            return true;
        }
        if (result != nt_success || io.Status != nt_success)
            return fail(status, Error::Enumeration, "Native directory query did not complete successfully",
                        result != nt_success ? returned_status : completed_status);
        // Success with no bytes means the fixed buffer could not fit a record,
        // not EOF. Reject overflow, unsupported classes and unknown statuses;
        // do not grow memory, accept partial records or retry another API.
        const auto count = static_cast<std::size_t>(io.Information);
        if (!validate_records(std::span<const std::byte>(buffer.data(), count), status)) return false;
        buffered_bytes = count;
        return true;
    }
public:
    NativeBackend() {
        // ntdll is already loaded by Windows. No DLL search/load or privilege changes.
        const HMODULE module = GetModuleHandleW(L"ntdll.dll");
        if (!module) return;
        const auto create_address = GetProcAddress(module, "NtCreateFile");
        const auto query_address = GetProcAddress(module, "NtQueryDirectoryFile");
        static_assert(sizeof create_address == sizeof create_file);
        static_assert(sizeof query_address == sizeof query_directory);
        std::memcpy(&create_file, &create_address, sizeof create_file);
        std::memcpy(&query_directory, &query_address, sizeof query_directory);
    }
    bool available() const noexcept { return create_file && query_directory; }

    std::uintptr_t open_drive(char16_t letter, WindowsFlatStatus& status) override {
        if (!available()) { fail(status, Error::Unsupported, "Required native file APIs are unavailable"); return 0; }
        if (!((letter >= u'A' && letter <= u'Z') || (letter >= u'a' && letter <= u'z'))) {
            fail(status, Error::InvalidArgument, "Expected a drive letter"); return 0;
        }
        // Resolve the drive mapping just once. The caller immediately verifies
        // the actual handle's volume GUID root, filesystem and metadata.
        wchar_t path[] = L"\\??\\C:\\";
        path[4] = static_cast<wchar_t>(letter);
        return open_native(0, path, true, object_case_insensitive, status);
    }
    bool local_ntfs(std::uintptr_t handle, WindowsFlatStatus& status) override {
        if (!valid_handle(handle)) return fail(status, Error::InvalidArgument, "Invalid volume handle");
        std::array<wchar_t, 64> path{};
        const DWORD length = GetFinalPathNameByHandleW(reinterpret_cast<HANDLE>(handle), path.data(),
            static_cast<DWORD>(path.size()), VOLUME_NAME_GUID | FILE_NAME_OPENED);
        if (length == 0)
            return fail(status, Error::Unsupported, "Cannot identify mounted volume root", GetLastError());
        if (length >= path.size() || !volume_root(std::wstring_view(path.data(), length)))
            return fail(status, Error::Unsupported, "Expected an actual local mounted volume root");
        std::array<wchar_t, 32> filesystem{};
        if (!GetVolumeInformationByHandleW(reinterpret_cast<HANDLE>(handle), nullptr, 0, nullptr,
                nullptr, nullptr, filesystem.data(), static_cast<DWORD>(filesystem.size())))
            return fail(status, Error::Unsupported, "Cannot identify pinned filesystem", GetLastError());
        if (filesystem[0] != L'N' || filesystem[1] != L'T' || filesystem[2] != L'F' ||
            filesystem[3] != L'S' || filesystem[4] != L'\0')
            return fail(status, Error::Unsupported, "Only NTFS is supported by this test prerequisite");
        status = {};
        return true;
    }
    std::uintptr_t open_child(std::uintptr_t parent, std::u16string_view name,
                             bool directory, WindowsFlatStatus& status) override {
        if (!available()) { fail(status, Error::Unsupported, "Required native file APIs are unavailable"); return 0; }
        if (!valid_handle(parent) || name.empty() || name.size() > maximum_name_units ||
            name == u"." || name == u".." || name.find_first_of(u"\\/:") != name.npos ||
            name.find(u'\0') != name.npos) {
            fail(status, Error::InvalidArgument, "Relative open requires one bounded component"); return 0;
        }
        std::array<wchar_t, maximum_name_units> native_name{};
        for (std::size_t i = 0; i < name.size(); ++i) native_name[i] = static_cast<wchar_t>(name[i]);
        // A counted component avoids DOS normalization and path reopening.
        // The owning policy inspects the returned handle before any data use,
        // rejecting every reparse tag even if FILE_OPEN_REPARSE_POINT opens it.
        return open_native(parent, std::wstring_view(native_name.data(), name.size()), directory,
                           object_case_insensitive | object_dont_reparse, status);
    }
    WindowsSourceInspectionResult inspect(std::uintptr_t handle,
        std::optional<std::uint64_t> volume, const std::atomic_bool* cancelled) override {
        return inspect_windows_source_handle(handle, volume, cancelled);
    }
    bool next(std::uintptr_t handle, bool restart, WindowsFlatEntry& output,
              bool& ended, WindowsFlatStatus& status) override {
        if (!available()) return fail(status, Error::Unsupported, "Required native file APIs are unavailable");
        if (!valid_handle(handle) || (cursor_handle != 0 && cursor_handle != handle))
            return fail(status, Error::InvalidArgument, "Directory cursor requires its pinned root handle");
        const bool first_query = cursor_handle == 0;
        cursor_handle = handle;
        bool restart_query = restart || first_query;
        if (restart_query) {
            buffered_bytes = 0;
            cursor_offset = 0;
            exhausted = false;
        }
        for (;;) {
            if (cursor_offset == buffered_bytes && !exhausted) {
                if (!refill(restart_query, status)) return false;
                restart_query = false;
            }
            if (exhausted) { ended = true; status = {}; return true; }
            DirectoryRecordPrefix prefix{};
            std::memcpy(&prefix, buffer.data() + cursor_offset, sizeof prefix);
            WindowsFlatEntry entry;
            entry.name.resize(prefix.name_bytes / sizeof(char16_t));
            std::memcpy(entry.name.data(), buffer.data() + cursor_offset + sizeof prefix, prefix.name_bytes);
            cursor_offset = prefix.next_entry_offset == 0 ? buffered_bytes : cursor_offset + prefix.next_entry_offset;
            if (entry.name == u"." || entry.name == u"..") continue;
            entry.file_id = prefix.file_id;
            entry.size = prefix.end_of_file;
            entry.last_write_time = prefix.last_write_time;
            entry.change_time = prefix.change_time;
            entry.attributes = prefix.attributes;
            // Match the inspector: a tag is meaningful only for a reparse point.
            entry.reparse_tag = (prefix.attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ? prefix.reparse_tag : 0;
            entry.directory = (prefix.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            output = std::move(entry);
            ended = false;
            status = {};
            return true;
        }
    }
    bool read(std::uintptr_t handle, std::span<char> bytes, std::size_t& count,
              WindowsFlatStatus& status) override {
        if (!valid_handle(handle) || bytes.empty() || bytes.size() > std::numeric_limits<DWORD>::max())
            return fail(status, Error::InvalidArgument, "Invalid bounded native read");
        DWORD read_bytes{};
        if (!ReadFile(reinterpret_cast<HANDLE>(handle), bytes.data(), static_cast<DWORD>(bytes.size()),
                      &read_bytes, nullptr)) return fail(status, Error::Read, "Native source read failed", GetLastError());
        if (read_bytes > bytes.size()) return fail(status, Error::Read, "Native read exceeded the requested buffer");
        count = read_bytes;
        status = {};
        return true;
    }
    void close(std::uintptr_t handle) noexcept override {
        if (handle == cursor_handle) {
            cursor_handle = 0;
            buffered_bytes = 0;
            cursor_offset = 0;
            exhausted = false;
        }
        if (valid_handle(handle)) CloseHandle(reinterpret_cast<HANDLE>(handle));
    }
};
#endif
} // namespace

bool validate_windows_flat_directory_records_for_test(std::span<const std::byte> bytes,
                                                       WindowsFlatStatus& status) {
    status = {};
    return validate_records(bytes, status);
}

std::unique_ptr<WindowsFlatBackendForTest> make_windows_flat_native_backend(WindowsFlatStatus& status) {
#if defined(_WIN32)
    try {
        auto backend = std::make_unique<NativeBackend>();
        if (!backend->available()) {
            fail(status, Error::Unsupported, "Required native file APIs are unavailable");
            return {};
        }
        status = {};
        return backend;
    } catch (...) {
        fail(status, Error::Exception, "Cannot allocate native flat source backend");
        return {};
    }
#else
    fail(status, Error::Unsupported, "Native Windows flat source is unavailable on this platform");
    return {};
#endif
}
} // namespace stsync::desktop::test
