#if !defined(STSYNC_OWNED_VSS_HELPER_BUILD)
#error "Native private copy must remain in the dedicated helper."
#endif
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include "copy_detail/private_leaf_backend.hpp"
#include <string>
#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <algorithm>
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
#include <aclapi.h>
#include <vector>
#endif
namespace stsync::desktop::snapshot {
namespace {
#if defined(_WIN32)
using NtCreateFileFunction = NTSTATUS (NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES,
    PIO_STATUS_BLOCK, PLARGE_INTEGER, ULONG, ULONG, ULONG, ULONG, PVOID, ULONG);
constexpr ULONG file_create = 2;
constexpr ULONG file_synchronous_io_nonalert = 0x20, file_non_directory = 0x40;
constexpr ULONG file_delete_on_close = 0x1000, file_open_reparse_point = 0x200000;
constexpr ULONG obj_dont_reparse = 0x1000;
constexpr NTSTATUS pending = 0x103;
static_assert(sizeof(wchar_t) == sizeof(char16_t));
static_assert(ERROR_IO_PENDING == 997);
bool error(PrivateLeafStatus& status, PrivateLeafError code, DWORD native = GetLastError()) {
    status = {code, native}; return false;
}
// If a supposedly synchronous call ever reports an unclassifiable result,
// neither its output handle nor stack-lifetime completion storage is safe to
// reclaim. Keep ONE bounded request alive until process exit and disable this
// helper provider. Do not wait/cancel using a handle not proven to be owned.
struct NativeRequest {
    HANDLE pinned{}; // Independently duplicated, known owned reference.
    HANDLE retained_writer{}, retained_reader{}; // Only populated on quarantine.
    virtual ~NativeRequest() { if (pinned) CloseHandle(pinned); }
};
struct CreateRequest final : NativeRequest {
    std::wstring name;
    UNICODE_STRING unicode{};
    OBJECT_ATTRIBUTES attributes{};
    IO_STATUS_BLOCK io{};
    HANDLE output{};
    std::vector<unsigned char> token_user;
    SECURITY_DESCRIPTOR security{};
    PACL acl{};
    ~CreateRequest() override { if (acl) LocalFree(acl); }
};
struct IoRequest final : NativeRequest {
    std::array<std::byte, 65536> bytes{};
    DWORD count{};
};
// Explicit protected current-user DACL avoids inheriting a raced parent ACL.
// The descriptor, SID storage and ACL outlive any unknown NtCreateFile result.
bool private_security(CreateRequest& request, PrivateLeafStatus& status) {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return error(status, PrivateLeafError::Create);
    DWORD size{};
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (!size || size > 65536) { CloseHandle(token); return error(status, PrivateLeafError::Create, ERROR_INVALID_DATA); }
    try { request.token_user.resize(size); } catch (...) { CloseHandle(token); throw; }
    const auto got = GetTokenInformation(token, TokenUser, request.token_user.data(), size, &size);
    const auto native = GetLastError(); CloseHandle(token);
    if (!got) return error(status, PrivateLeafError::Create, native);
    auto sid = reinterpret_cast<TOKEN_USER*>(request.token_user.data())->User.Sid;
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = FILE_ALL_ACCESS; access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID; access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
    PACL built_acl{};
    const auto built = SetEntriesInAclW(1, &access, nullptr, &built_acl);
    if (built != ERROR_SUCCESS) return error(status, PrivateLeafError::Create, built);
    if (!built_acl) return error(status, PrivateLeafError::Create, ERROR_INVALID_DATA);
    request.acl = built_acl;
    if (!InitializeSecurityDescriptor(&request.security, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&request.security, sid, FALSE) ||
        !SetSecurityDescriptorDacl(&request.security, TRUE, request.acl, FALSE) ||
        !SetSecurityDescriptorControl(&request.security, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
        return error(status, PrivateLeafError::Create);
    return true;
}
std::mutex request_mutex;
NativeRequest* quarantined_request{}; // Intentionally not destroyed while unknown.

class NativeLeaf final : public PrivateLeafBackend {
    HANDLE writable_{}, readonly_{};
    NtCreateFileFunction create_file_{};
    bool unsettled_{};
    PrivateLeafStatus unsettled_status_;
    bool quarantine(std::unique_ptr<NativeRequest> request, PrivateLeafStatus& status,
                    PrivateLeafError reason, DWORD native_error) noexcept {
        // Called only while request_mutex is held and its one slot is empty.
        // Transfer all known leaf handles too: destructor/discard must neither
        // claim completion nor destroy dependencies of the retained request.
        request->retained_writer = std::exchange(writable_, nullptr);
        request->retained_reader = std::exchange(readonly_, nullptr);
        quarantined_request = request.release();
        unsettled_ = true;
        status = {reason, native_error, true, native_error};
        unsettled_status_ = status;
        return false;
    }
    bool close_request(std::unique_ptr<NativeRequest>& request, PrivateLeafStatus& status) noexcept {
        if (!request->pinned) return true;
        if (CloseHandle(request->pinned)) { request->pinned = nullptr; return true; }
        const auto native = GetLastError();
        return quarantine(std::move(request), status, PrivateLeafError::Cleanup, native);
    }
    bool pin(HANDLE source, NativeRequest& request, PrivateLeafStatus& status, PrivateLeafError reason) {
        HANDLE duplicate{};
        if (!DuplicateHandle(GetCurrentProcess(), source, GetCurrentProcess(), &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS))
            return error(status, reason);
        if (!duplicate || duplicate == INVALID_HANDLE_VALUE) return error(status, reason, ERROR_INVALID_HANDLE);
        request.pinned = duplicate;
        return true;
    }
public:
    NativeLeaf() {
        const auto module = GetModuleHandleW(L"ntdll.dll");
        const auto address = module ? GetProcAddress(module, "NtCreateFile") : nullptr;
        static_assert(sizeof(address) == sizeof(create_file_));
        std::memcpy(&create_file_, &address, sizeof(create_file_));
    }
    ~NativeLeaf() override { PrivateLeafStatus ignored; close(ignored); }
    bool create(std::uintptr_t parent_value, std::u16string_view name, PrivateLeafStatus& status) override {
        if (!create_file_) return error(status, PrivateLeafError::Unsupported, ERROR_NOT_SUPPORTED);
        const auto parent = reinterpret_cast<HANDLE>(parent_value);
        FILE_STANDARD_INFO standard{};
        FILE_ATTRIBUTE_TAG_INFO tag{};
        std::array<wchar_t, 32> filesystem{};
        if (GetFileType(parent) != FILE_TYPE_DISK ||
            !GetFileInformationByHandleEx(parent, FileStandardInfo, &standard, sizeof(standard)) ||
            !GetFileInformationByHandleEx(parent, FileAttributeTagInfo, &tag, sizeof(tag)) ||
            !GetVolumeInformationByHandleW(parent, nullptr, 0, nullptr, nullptr, nullptr,
                filesystem.data(), static_cast<DWORD>(filesystem.size())))
            return error(status, PrivateLeafError::Create);
        if (!standard.Directory || standard.DeletePending ||
            (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            std::wstring_view(filesystem.data()) != L"NTFS")
            return error(status, PrivateLeafError::Create, ERROR_NOT_SUPPORTED);
        // A remote NTFS share must not be mistaken for a local private root.
        std::array<wchar_t, 32768> path{};
        const DWORD length = GetFinalPathNameByHandleW(parent, path.data(), static_cast<DWORD>(path.size()),
            VOLUME_NAME_GUID | FILE_NAME_OPENED);
        if (length == 0 || length >= path.size() || !std::wstring_view(path.data(), length).starts_with(L"\\\\?\\Volume{"))
            return error(status, PrivateLeafError::Create, ERROR_NOT_SUPPORTED);
        std::lock_guard lock(request_mutex);
        if (quarantined_request) {
            status = {PrivateLeafError::CreateQuarantined, ERROR_BUSY, true, ERROR_BUSY};
            return false;
        }
        std::unique_ptr<NativeRequest> storage = std::make_unique<CreateRequest>();
        auto* request = static_cast<CreateRequest*>(storage.get());
        request->name.reserve(name.size());
        for (const auto unit : name) request->name.push_back(static_cast<wchar_t>(unit));
        if (!private_security(*request,status)) return false;
        if (!pin(parent,*request,status,PrivateLeafError::Create)) return false;
        request->unicode.Buffer = request->name.data();
        request->unicode.Length = static_cast<USHORT>(request->name.size() * sizeof(wchar_t));
        request->unicode.MaximumLength = request->unicode.Length;
        request->attributes.Length = static_cast<ULONG>(sizeof(request->attributes));
        request->attributes.RootDirectory = request->pinned;
        request->attributes.ObjectName = &request->unicode;
        request->attributes.Attributes = obj_dont_reparse;
        request->attributes.SecurityDescriptor = &request->security;
        request->io.Status = pending;
        const auto code = create_file_(&request->output, FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES |
            DELETE | SYNCHRONIZE, &request->attributes, &request->io, nullptr, FILE_ATTRIBUTE_TEMPORARY,
            0, file_create, file_synchronous_io_nonalert | file_non_directory |
            file_delete_on_close | file_open_reparse_point, nullptr, 0);
        // Non-success outputs are undefined: do not read, close, or adopt them.
        // All storage passed to the OS, including the parent reference, survives
        // an unexpected pending result. The process-wide mutex bounds quarantine
        // to one request and prevents another creation after uncertain outcome.
        const auto outcome = code == 0
            ? classify_private_leaf_create_result(0, static_cast<std::uint32_t>(request->io.Status),
                request->io.Information, request->output && request->output != INVALID_HANDLE_VALUE)
            : classify_private_leaf_create_result(static_cast<std::uint32_t>(code), 0, 0, false);
        if (outcome == PrivateLeafCreateOutcome::Quarantine) {
            return quarantine(std::move(storage), status, PrivateLeafError::CreateQuarantined,
                              code == 0 ? ERROR_IO_PENDING : static_cast<DWORD>(code));
        }
        if (outcome == PrivateLeafCreateOutcome::TerminalFailure) {
            if (!close_request(storage,status)) return false;
            return error(status, PrivateLeafError::Create, static_cast<DWORD>(code));
        }
        writable_ = request->output;
        request->output = nullptr;
        if (!close_request(storage,status)) return false;
        FILE_STANDARD_INFO child_standard{};
        FILE_ATTRIBUTE_TAG_INFO child_tag{};
        if (!GetFileInformationByHandleEx(writable_, FileStandardInfo, &child_standard, sizeof(child_standard)) ||
            !GetFileInformationByHandleEx(writable_, FileAttributeTagInfo, &child_tag, sizeof(child_tag)))
            return error(status, PrivateLeafError::Create);
        // DeletePending is expected with DELETE_ON_CLOSE and is not source metadata.
        if (child_standard.Directory || child_standard.NumberOfLinks != 1 ||
            child_standard.EndOfFile.QuadPart != 0 || (child_tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return error(status, PrivateLeafError::Create, ERROR_INVALID_DATA);
        return true;
    }
    bool write(std::span<const std::byte> bytes, std::size_t& written, PrivateLeafStatus& status) override {
        if (!writable_ || bytes.size() > 65536) return error(status, PrivateLeafError::Write, ERROR_INVALID_PARAMETER);
        std::lock_guard lock(request_mutex);
        if (quarantined_request) return error(status, PrivateLeafError::IoQuarantined, ERROR_BUSY);
        std::unique_ptr<NativeRequest> storage = std::make_unique<IoRequest>();
        auto* request = static_cast<IoRequest*>(storage.get());
        std::copy(bytes.begin(),bytes.end(),request->bytes.begin());
        if (!pin(writable_,*request,status,PrivateLeafError::Write)) return false;
        const bool succeeded = WriteFile(request->pinned,request->bytes.data(),static_cast<DWORD>(bytes.size()),
                                         &request->count,nullptr) != FALSE;
        const auto native = succeeded ? ERROR_SUCCESS : GetLastError();
        const auto outcome = classify_private_leaf_io_result(succeeded,native,
            succeeded ? request->count : 0,bytes.size());
        if (outcome == PrivateLeafIoOutcome::Quarantine)
            return quarantine(std::move(storage),status,PrivateLeafError::IoQuarantined,native);
        if (!close_request(storage,status)) return false;
        if (outcome != PrivateLeafIoOutcome::Completed)
            return error(status,PrivateLeafError::Write,succeeded ? ERROR_INVALID_DATA : native);
        written = request->count;
        return true;
    }
    bool flush(PrivateLeafStatus& status) override {
        std::lock_guard lock(request_mutex);
        if (quarantined_request) return error(status, PrivateLeafError::IoQuarantined, ERROR_BUSY);
        if (!writable_ || !FlushFileBuffers(writable_)) return error(status, PrivateLeafError::Flush);
        return true;
    }
    bool reduce_to_readonly(PrivateLeafStatus& status) override {
        std::lock_guard lock(request_mutex);
        if (quarantined_request) return error(status, PrivateLeafError::IoQuarantined, ERROR_BUSY);
        if (!writable_ || readonly_) return error(status, PrivateLeafError::ReduceAccess, ERROR_INVALID_HANDLE);
        const auto process = GetCurrentProcess();
        HANDLE duplicate{};
        if (!DuplicateHandle(process, writable_, process, &duplicate, FILE_READ_DATA | FILE_READ_ATTRIBUTES |
            SYNCHRONIZE, FALSE, 0)) return error(status, PrivateLeafError::ReduceAccess);
        // A failed DuplicateHandle output is undefined, not an owned handle.
        // Adopt only after explicit success; failure cleanup retains solely the
        // already owned writer, never guesses that an output slot is closeable.
        if (!duplicate || duplicate == INVALID_HANDLE_VALUE)
            return error(status, PrivateLeafError::ReduceAccess, ERROR_INVALID_HANDLE);
        readonly_ = duplicate;
        // No DUPLICATE_SAME_ACCESS and no CLOSE_SOURCE-on-failure semantics.
        // Until successful CloseHandle, this object never advertises read-only.
        if (!CloseHandle(writable_)) return error(status, PrivateLeafError::ReduceAccess);
        writable_ = nullptr;
        return true;
    }
    bool read_at(std::uint64_t offset, std::span<std::byte> output, std::size_t& count,
        PrivateLeafStatus& status) override {
        if (!readonly_ || writable_ || output.size() > 65536 ||
            offset > static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max()))
            return error(status, PrivateLeafError::Read, ERROR_INVALID_PARAMETER);
        std::lock_guard lock(request_mutex);
        if (quarantined_request) return error(status, PrivateLeafError::IoQuarantined, ERROR_BUSY);
        std::unique_ptr<NativeRequest> storage = std::make_unique<IoRequest>();
        auto* request = static_cast<IoRequest*>(storage.get());
        if (!pin(readonly_,*request,status,PrivateLeafError::Read)) return false;
        LARGE_INTEGER position{};
        position.QuadPart = static_cast<LONGLONG>(offset);
        if (!SetFilePointerEx(request->pinned, position, nullptr, FILE_BEGIN)) {
            const auto native = GetLastError();
            if (!close_request(storage,status)) return false;
            return error(status, PrivateLeafError::Read,native);
        }
        const bool succeeded = ReadFile(request->pinned,request->bytes.data(),static_cast<DWORD>(output.size()),
                                        &request->count,nullptr) != FALSE;
        const auto native = succeeded ? ERROR_SUCCESS : GetLastError();
        const auto outcome = classify_private_leaf_io_result(succeeded,native,
            succeeded ? request->count : 0,output.size());
        if (outcome == PrivateLeafIoOutcome::Quarantine)
            return quarantine(std::move(storage),status,PrivateLeafError::IoQuarantined,native);
        if (!close_request(storage,status)) return false;
        if (outcome != PrivateLeafIoOutcome::Completed)
            return error(status,PrivateLeafError::Read,succeeded ? ERROR_INVALID_DATA : native);
        std::copy_n(request->bytes.begin(),request->count,output.begin());
        count = request->count;
        return true;
    }
    bool close(PrivateLeafStatus& status) noexcept override {
        status = {};
        if (unsettled_) {
            status = unsettled_status_;
            return false;
        }
        for (auto slot : {&writable_, &readonly_}) {
            if (!*slot) continue;
            if (CloseHandle(*slot)) *slot = nullptr;
            else if (status.error == PrivateLeafError::None) status = {PrivateLeafError::Cleanup, GetLastError()};
        }
        return !writable_ && !readonly_;
    }
};
#endif
}
std::unique_ptr<PrivateLeafBackend> make_windows_private_leaf_backend(PrivateLeafStatus& status) {
#if defined(_WIN32)
    status = {}; return std::make_unique<NativeLeaf>();
#else
    status = {PrivateLeafError::Unsupported, 0}; return {};
#endif
}
} // namespace stsync::desktop::snapshot

