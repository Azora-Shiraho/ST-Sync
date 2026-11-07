#include "windows_stamp_reader.hpp"

#include <algorithm>
#include <array>
#include <cstring>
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
#include <winternl.h>
#endif

namespace stsync::desktop::test {
namespace {
using Error = WindowsStampError;
constexpr std::size_t maximum_bytes = 32768;
bool fail(WindowsStampStatus& status, Error code, const char* detail, std::uint32_t native = 0) noexcept {
    status.code = code; status.native_error = native;
    try { status.detail = detail; } catch (...) { status.detail.clear(); }
    return false;
}
void copy_status(WindowsStampStatus& target, const WindowsStampStatus& source) noexcept {
    target.code = source.code; target.native_error = source.native_error;
    try { target.detail = source.detail; } catch (...) { target.detail.clear(); }
}
bool valid_handle(std::uintptr_t value) {
    return value != 0 && value != std::numeric_limits<std::uintptr_t>::max();
}
struct OwnedHandle {
    std::shared_ptr<WindowsStampBackendForTest> backend;
    std::uintptr_t value{};
    OwnedHandle() = default;
    OwnedHandle(std::shared_ptr<WindowsStampBackendForTest> owner, std::uintptr_t handle)
        : backend(std::move(owner)), value(handle) {}
    ~OwnedHandle() { reset(); }
    OwnedHandle(OwnedHandle&& other) noexcept
        : backend(std::move(other.backend)), value(std::exchange(other.value, 0)) {}
    OwnedHandle& operator=(OwnedHandle&& other) noexcept {
        if (this != &other) { reset(); backend = std::move(other.backend); value = std::exchange(other.value, 0); }
        return *this;
    }
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    void reset() noexcept { if (valid_handle(value)) backend->close(value); value = 0; }
};
struct RetainedDirectory {
    OwnedHandle handle;
    WindowsSourceFileIdInfo identity;
};
bool parse_root(std::wstring_view root, wchar_t& drive, std::vector<std::wstring>& parts) {
    if (root.size() > 32760 || root.find(L'\0') != std::wstring_view::npos) return false;
    if (root.starts_with(L"\\\\?\\")) root.remove_prefix(4);
    if (root.size() < 4 || !((root[0] >= L'A' && root[0] <= L'Z') ||
        (root[0] >= L'a' && root[0] <= L'z')) || root[1] != L':' || root[2] != L'\\') return false;
    drive = root[0];
    std::size_t begin = 3;
    while (begin < root.size()) {
        const auto end = root.find(L'\\', begin);
        const auto part = root.substr(begin, end == root.npos ? end : end - begin);
        if (part.empty() || part == L"." || part == L".." || part.back() == L' ' || part.back() == L'.' ||
            part.find_first_of(L"/:*?\"<>|") != part.npos ||
            std::any_of(part.begin(), part.end(), [](wchar_t c) { return c < 32; })) return false;
        if (parts.size() == 64) return false;
        parts.emplace_back(part);
        if (end == root.npos) break;
        begin = end + 1;
        if (begin == root.size()) return false;
    }
    return !parts.empty();
}
bool same_file(const WindowsSourceMetadataSample& a, const WindowsSourceMetadataSample& b) {
    return a.id == b.id && a.standard == b.standard && a.attribute_tag == b.attribute_tag &&
        a.basic.creation_time == b.basic.creation_time && a.basic.change_time == b.basic.change_time &&
        a.basic.last_write_time == b.basic.last_write_time && a.basic.attributes == b.basic.attributes;
}

#if defined(_WIN32)
// Native constants from the Windows NT file interface. Kept explicit because
// user-mode SDK winternl.h does not expose every WDK create-option definition.
constexpr ULONG nt_open = 1;
constexpr ULONG nt_opened = 1;
constexpr ULONG nt_directory = 0x00000001;
constexpr ULONG nt_synchronous = 0x00000020;
constexpr ULONG nt_non_directory = 0x00000040;
constexpr ULONG nt_open_reparse = 0x00200000;
constexpr ULONG object_case_insensitive = 0x00000040;
constexpr ULONG object_dont_reparse = 0x00001000;
using NtCreateFileFunction = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);

class NativeBackend final : public WindowsStampBackendForTest {
    NtCreateFileFunction create_file{};
    std::uintptr_t open_native(std::uintptr_t parent, std::wstring_view name,
                               bool directory, ULONG object_flags, WindowsStampStatus& status) {
        UNICODE_STRING native_name{};
        native_name.Buffer = const_cast<PWSTR>(name.data());
        native_name.Length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
        native_name.MaximumLength = native_name.Length;
        OBJECT_ATTRIBUTES attributes{};
        attributes.Length = static_cast<ULONG>(sizeof attributes);
        attributes.RootDirectory = reinterpret_cast<HANDLE>(parent);
        attributes.ObjectName = &native_name;
        attributes.Attributes = object_flags;
        IO_STATUS_BLOCK io{};
        HANDLE handle{};
        const ACCESS_MASK access = FILE_READ_ATTRIBUTES | SYNCHRONIZE |
            (directory ? (FILE_LIST_DIRECTORY | FILE_TRAVERSE) : FILE_READ_DATA);
        const ULONG share = directory ? FILE_SHARE_READ | FILE_SHARE_WRITE : FILE_SHARE_READ;
        const auto result = create_file(&handle, access, &attributes, &io, nullptr, 0,
            share, nt_open, nt_synchronous | nt_open_reparse |
            (directory ? nt_directory : nt_non_directory), nullptr, 0);
        // Synchronous opens must complete, not just return an NT_SUCCESS-like
        // pending/informational code. Never accept an unknown result.
        if (result != 0 || io.Status != 0 || io.Information != nt_opened) {
            if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
            const auto error = result != 0 ? result : io.Status;
            fail(status, Error::Open, "Native open did not complete", static_cast<std::uint32_t>(error));
            return 0;
        }
        return reinterpret_cast<std::uintptr_t>(handle);
    }
public:
    NativeBackend() {
        // ntdll is already loaded by Windows. Never search/load arbitrary DLLs.
        const HMODULE module = GetModuleHandleW(L"ntdll.dll");
        if (module) {
            const auto address = GetProcAddress(module, "NtCreateFile");
            static_assert(sizeof address == sizeof create_file);
            // Avoid cast-function-type diagnostics; the ABI is the declared NT API.
            std::memcpy(&create_file, &address, sizeof create_file);
        }
    }
    std::uintptr_t open_drive(wchar_t letter, WindowsStampStatus& status) override {
        if (!create_file) { fail(status, Error::Unsupported, "NtCreateFile is unavailable"); return 0; }
        // Resolve the DOS drive mapping once, then require an actual local
        // volume root. No FILE_OPEN_FOR_BACKUP_INTENT or privilege adjustment.
        const std::wstring path = std::wstring(L"\\??\\") + letter + L":\\";
        return open_native(0, path, true, object_case_insensitive, status);
    }
    bool local_ntfs(std::uintptr_t handle, WindowsStampStatus& status) override {
        // Network shares have no volume GUID paths. Require the actual volume
        // root, not a SUBST alias to an unwalked directory. This is a handle query
        // and does not re-resolve the possibly changed DOS drive-letter mapping.
        std::array<wchar_t, 64> final_path{};
        const DWORD length = GetFinalPathNameByHandleW(reinterpret_cast<HANDLE>(handle),
            final_path.data(), static_cast<DWORD>(final_path.size()), VOLUME_NAME_GUID | FILE_NAME_OPENED);
        if (length == 0) return fail(status, Error::Unsupported, "Cannot identify mounted volume root", GetLastError());
        if (length != 49 || !std::wstring_view(final_path.data(), length).starts_with(L"\\\\?\\Volume{") ||
            std::wstring_view(final_path.data(), length).substr(47) != L"}\\")
            return fail(status, Error::Unsupported, "Expected a local mounted volume root");
        wchar_t filesystem[32]{};
        if (!GetVolumeInformationByHandleW(reinterpret_cast<HANDLE>(handle), nullptr, 0,
                nullptr, nullptr, nullptr, filesystem, 32))
            return fail(status, Error::Unsupported, "Cannot identify pinned filesystem", GetLastError());
        if (std::wstring_view(filesystem) != L"NTFS")
            return fail(status, Error::Unsupported, "Only NTFS is supported by this test prerequisite");
        return true;
    }
    std::uintptr_t open_child(std::uintptr_t parent, std::wstring_view name,
                             bool directory, WindowsStampStatus& status) override {
        if (!create_file || name.empty() || name.size() > 32767 ||
            name.find_first_of(L"\\/:") != name.npos || name.find(L'\0') != name.npos) {
            fail(status, Error::InvalidArgument, "Relative open requires one component"); return 0;
        }
        return open_native(parent, name, directory, object_case_insensitive | object_dont_reparse, status);
    }
    WindowsSourceInspectionResult inspect(std::uintptr_t handle,
        std::optional<std::uint64_t> volume, const std::atomic_bool* cancelled) override {
        return inspect_windows_source_handle(handle, volume, cancelled);
    }
    bool read(std::uintptr_t handle, std::span<char> bytes, std::size_t& count,
              WindowsStampStatus& status) override {
        DWORD read_bytes{};
        if (!ReadFile(reinterpret_cast<HANDLE>(handle), bytes.data(), static_cast<DWORD>(bytes.size()),
                      &read_bytes, nullptr)) return fail(status, Error::Read, "Stamp read failed", GetLastError());
        count = read_bytes; return true;
    }
    void close(std::uintptr_t handle) noexcept override { CloseHandle(reinterpret_cast<HANDLE>(handle)); }
};
#endif
} // namespace

struct WindowsStampReader::Impl {
    std::shared_ptr<WindowsStampBackendForTest> backend;
    std::shared_ptr<std::atomic_bool> cancelled;
    std::vector<RetainedDirectory> ancestors;
    std::array<std::optional<RetainedDirectory>, 256> buckets;
    WindowsStampStatus failure;
    std::optional<std::uint64_t> volume;
    bool cancellation(WindowsStampStatus& status) const {
        return cancelled->load(std::memory_order_relaxed)
            ? fail(status, Error::Cancelled, "Stamp read cancelled") : true;
    }
    bool measure(std::uintptr_t handle, bool directory, WindowsSourceMetadataSample& sample,
                 WindowsStampStatus& status) {
        if (!cancellation(status)) return false;
        const auto result = backend->inspect(handle, volume, cancelled.get());
        if (!cancellation(status)) return false;
        if (result.status.code != WindowsSourceInspectionError::None || !result.observation)
            return fail(status, Error::Inspection, "Retained handle inspection failed", result.status.native_error);
        sample = result.observation->second;
        if (sample.standard.directory != directory)
            return fail(status, Error::Changed, "Retained entry type changed");
        return true;
    }
    bool check(const RetainedDirectory& retained, WindowsStampStatus& status) {
        WindowsSourceMetadataSample sample;
        if (!measure(retained.handle.value, true, sample, status)) return false;
        return sample.id == retained.identity ? true : fail(status, Error::Changed, "Retained directory identity changed");
    }
    bool check_ancestors(WindowsStampStatus& status) {
        for (const auto& node : ancestors) if (!check(node, status)) return false;
        return true;
    }
    bool retain(OwnedHandle handle, RetainedDirectory& result, WindowsStampStatus& status) {
        if (status.code != Error::None || !valid_handle(handle.value)) {
            if (status.code == Error::None) fail(status, Error::Open, "Native open returned no handle");
            return false;
        }
        WindowsSourceMetadataSample sample;
        if (!measure(handle.value, true, sample, status)) return false;
        result = {std::move(handle), sample.id}; return true;
    }
    bool child(std::uintptr_t parent, std::wstring_view name, RetainedDirectory& result,
               WindowsStampStatus& status) {
        if (!cancellation(status) || !check_ancestors(status)) return false;
        OwnedHandle handle(backend, backend->open_child(parent, name, true, status));
        return retain(std::move(handle), result, status) && check_ancestors(status);
    }
    void close_all() noexcept {
        for (auto& bucket : buckets) bucket.reset();
        ancestors.clear();
    }
    bool stop(WindowsStampStatus& status) noexcept {
        // Latch and close before diagnostics: OOM must not leave a usable reader
        // or retained native handles, even if copying the error text also fails.
        failure.code = status.code == Error::None ? Error::Exception : status.code;
        failure.native_error = status.native_error;
        close_all();
        try { failure.detail = status.detail; } catch (...) { failure.detail.clear(); }
        copy_status(status, failure); return false;
    }
};

WindowsStampReader::WindowsStampReader(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
WindowsStampReader::~WindowsStampReader() = default;

std::unique_ptr<WindowsStampReader> WindowsStampReader::open_for_test(std::wstring_view root,
    std::shared_ptr<WindowsStampBackendForTest> backend, WindowsStampStatus& status,
    std::shared_ptr<std::atomic_bool> cancelled) {
    status = {};
    try {
        wchar_t drive{};
        std::vector<std::wstring> parts;
        if (!backend || !parse_root(root, drive, parts)) {
            fail(status, Error::InvalidArgument, "Expected a bounded drive-absolute snapshot path"); return {};
        }
        auto impl = std::make_unique<Impl>();
        impl->backend = std::move(backend);
        impl->cancelled = cancelled ? std::move(cancelled) : std::make_shared<std::atomic_bool>(false);
        if (!impl->cancellation(status)) return {};
        RetainedDirectory drive_root;
        if (!impl->retain(OwnedHandle(impl->backend, impl->backend->open_drive(drive, status)), drive_root, status)) return {};
        if (!impl->backend->local_ntfs(drive_root.handle.value, status) || !impl->cancellation(status)) return {};
        impl->volume = drive_root.identity.volume_serial_number;
        impl->ancestors.push_back(std::move(drive_root));
        parts.emplace_back(L"keys");
        for (const auto& part : parts) {
            RetainedDirectory child;
            if (!impl->child(impl->ancestors.back().handle.value, part, child, status)) return {};
            impl->ancestors.push_back(std::move(child));
        }
        if (!impl->check_ancestors(status)) return {};
        return std::unique_ptr<WindowsStampReader>(new WindowsStampReader(std::move(impl)));
    } catch (...) { fail(status, Error::Exception, "Stamp reader setup threw an exception"); return {}; }
}

std::unique_ptr<WindowsStampReader> WindowsStampReader::open(std::wstring_view root,
    WindowsStampStatus& status, std::shared_ptr<std::atomic_bool> cancelled) {
#if defined(_WIN32)
    try { return open_for_test(root, std::make_shared<NativeBackend>(), status, std::move(cancelled)); }
    catch (...) { fail(status, Error::Exception, "Cannot allocate native stamp backend"); return {}; }
#else
    (void)root; (void)cancelled;
    fail(status, Error::Unsupported, "Native Windows stamp reader is unavailable on this platform"); return {};
#endif
}

bool WindowsStampReader::read(std::string_view key, std::string& output, WindowsStampStatus& status) {
    auto& impl = *m_impl;
    if (impl.failure.code != Error::None) { copy_status(status, impl.failure); return false; }
    status = {};
    try {
        if (key.size() != 64 || !std::all_of(key.begin(), key.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) {
            fail(status, Error::InvalidArgument, "Stamp key must be lowercase SHA-256 hex"); return impl.stop(status);
        }
        if (!impl.cancellation(status) || !impl.check_ancestors(status)) return impl.stop(status);
        const auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        const auto index = static_cast<std::size_t>(nibble(key[0]) * 16 + nibble(key[1]));
        auto& bucket = impl.buckets[index];
        if (!bucket) {
            RetainedDirectory opened;
            const std::wstring prefix(key.begin(), key.begin() + 2);
            if (!impl.child(impl.ancestors.back().handle.value, prefix, opened, status)) return impl.stop(status);
            bucket = std::move(opened);
        }
        if (!impl.check(*bucket, status) || !impl.cancellation(status)) return impl.stop(status);
        const std::wstring name(key.begin(), key.end());
        OwnedHandle file(impl.backend, impl.backend->open_child(bucket->handle.value, name, false, status));
        if (status.code != Error::None || !valid_handle(file.value)) {
            if (status.code == Error::None) fail(status, Error::Open, "Stamp open returned no handle");
            return impl.stop(status);
        }
        WindowsSourceMetadataSample before;
        if (!impl.measure(file.value, false, before, status)) return impl.stop(status);
        if (before.standard.end_of_file < 0 || before.standard.end_of_file > static_cast<std::int64_t>(maximum_bytes)) {
            fail(status, Error::Limit, "Stamp exceeds 32768-byte limit"); return impl.stop(status);
        }
        std::string bytes;
        std::array<char, 4096> chunk{};
        for (;;) {
            if (!impl.cancellation(status)) return impl.stop(status);
            const auto count_limit = std::min(chunk.size(), maximum_bytes + 1 - bytes.size());
            std::size_t count{};
            if (!impl.backend->read(file.value, std::span<char>(chunk).first(count_limit), count, status) ||
                status.code != Error::None || !impl.cancellation(status)) {
                if (status.code == Error::None) fail(status, Error::Read, "Stamp read failed");
                return impl.stop(status);
            }
            if (count > count_limit || count > maximum_bytes - bytes.size()) {
                fail(status, Error::Limit, "Stamp grew beyond bounded read"); return impl.stop(status);
            }
            if (count == 0) break;
            bytes.append(chunk.data(), count);
        }
        WindowsSourceMetadataSample after;
        if (!impl.measure(file.value, false, after, status) || !impl.check(*bucket, status) ||
            !impl.check_ancestors(status) || !impl.cancellation(status)) return impl.stop(status);
        if (!same_file(before, after) || bytes.size() != static_cast<std::size_t>(before.standard.end_of_file)) {
            fail(status, Error::Changed, "Stamp identity, size or metadata changed"); return impl.stop(status);
        }
        output.swap(bytes); return true;
    } catch (...) { fail(status, Error::Exception, "Stamp read threw an exception"); return impl.stop(status); }
}

} // namespace stsync::desktop::test
