#include "runtime/windows_private_pipe.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#include <bcrypt.h>
#include <array>
#include <utility>
#include <vector>

namespace stsync::desktop {
namespace {
constexpr DWORD kMaxLine = 64 * 1024;
constexpr DWORD kMaxWait = 30000;
struct Handle {
    HANDLE value = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};
std::uint64_t creation(HANDLE process) {
    FILETIME c{}, e{}, k{}, u{};
    if (!GetProcessTimes(process, &c, &e, &k, &u)) return 0;
    return (static_cast<std::uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
}
bool fail(std::string& error, const char* operation, DWORD code = GetLastError()) {
    error = std::string(operation) + ": " + std::to_string(code);
    return false;
}
bool same_token_user_and_session(HANDLE a, HANDLE b) {
    const auto user = [](HANDLE token, std::vector<unsigned char>& bytes) {
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        if (!size || size > 65536) return false;
        bytes.resize(size);
        return GetTokenInformation(token, TokenUser, bytes.data(), size, &size) != FALSE;
    };
    std::vector<unsigned char> first, second;
    DWORD session_a{}, session_b{}, size{};
    return user(a, first) && user(b, second) &&
        EqualSid(reinterpret_cast<TOKEN_USER*>(first.data())->User.Sid,
                 reinterpret_cast<TOKEN_USER*>(second.data())->User.Sid) &&
        GetTokenInformation(a, TokenSessionId, &session_a, sizeof(session_a), &size) &&
        GetTokenInformation(b, TokenSessionId, &session_b, sizeof(session_b), &size) &&
        session_a == session_b;
}
bool same_authentication(HANDLE a, HANDLE b) {
    TOKEN_STATISTICS first{}, second{}; DWORD size{};
    return GetTokenInformation(a, TokenStatistics, &first, sizeof(first), &size) &&
        GetTokenInformation(b, TokenStatistics, &second, sizeof(second), &size) &&
        first.AuthenticationId.LowPart == second.AuthenticationId.LowPart &&
        first.AuthenticationId.HighPart == second.AuthenticationId.HighPart;
}
bool permitted_parent_token(HANDLE parent) {
    Handle source, self;
    if (!OpenProcessToken(parent, TOKEN_QUERY, &source.value) ||
        !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &self.value) ||
        !same_token_user_and_session(source.value, self.value)) return false;
    if (same_authentication(source.value, self.value)) return true;
    // UAC split tokens have distinct authentication LUIDs. Accept only the
    // OS-linked token, never merely another login by the same account.
    TOKEN_LINKED_TOKEN linked{}; DWORD size{};
    if (!GetTokenInformation(self.value, TokenLinkedToken, &linked, sizeof(linked), &size)) return false;
    Handle linked_token(linked.LinkedToken);
    return same_token_user_and_session(source.value, linked_token.value) &&
        same_authentication(source.value, linked_token.value);
}
// Never release OVERLAPPED/event/storage until the kernel has completed it,
// including on timeout. An abandoned request must not write into freed memory.
bool finish(HANDLE pipe, OVERLAPPED& ov, DWORD timeout, DWORD& count, std::string& error) {
    const DWORD wait = WaitForSingleObject(ov.hEvent, timeout);
    if (wait == WAIT_OBJECT_0) {
        if (GetOverlappedResult(pipe, &ov, &count, FALSE)) return true;
        return fail(error, "pipe-completion");
    }
    const DWORD reason = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : GetLastError();
    CancelIoEx(pipe, &ov);
    DWORD discarded = 0;
    GetOverlappedResult(pipe, &ov, &discarded, TRUE);
    return fail(error, "pipe-wait", reason);
}
}
struct WindowsPrivatePipe::Impl {
    Handle pipe;
    Handle child;
    std::string name;
    bool connected = false;
    bool attempted = false;
    bool permit_handle_pull = false;
    bool preparation_read = false;
    std::string input;
    std::uint64_t born = 0;
    bool live() const {
        return connected && child.value != INVALID_HANDLE_VALUE &&
            WaitForSingleObject(child.value, 0) == WAIT_TIMEOUT &&
            born != 0 && creation(child.value) == born;
    }
};
WindowsPrivatePipe::WindowsPrivatePipe(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
WindowsPrivatePipe::~WindowsPrivatePipe() = default;
std::unique_ptr<WindowsPrivatePipe> WindowsPrivatePipe::create(std::string& error) {
    error.clear();
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) {
        fail(error, "pipe-token"); return {};
    }
    DWORD size = 0;
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
    if (!size || size > 65536) { fail(error, "pipe-token-size"); return {}; }
    std::vector<unsigned char> storage(size);
    if (!GetTokenInformation(token.value, TokenUser, storage.data(), size, &size)) {
        fail(error, "pipe-token-user"); return {};
    }
    auto* user = reinterpret_cast<TOKEN_USER*>(storage.data());
    EXPLICIT_ACCESSW access{};
    // libuv opens clients with GENERIC_READ | GENERIC_WRITE. The single
    // server instance remains held until terminal close; no reconnect is allowed.
    access.grfAccessPermissions = FILE_GENERIC_READ | FILE_GENERIC_WRITE;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user->User.Sid);
    PACL acl = nullptr;
    DWORD status = SetEntriesInAclW(1, &access, nullptr, &acl);
    if (status != ERROR_SUCCESS) { fail(error, "pipe-acl", status); return {}; }
    SECURITY_DESCRIPTOR descriptor{};
    const BOOL security_ok = InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) &&
        SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) &&
        SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED);
    if (!security_ok) { const DWORD code = GetLastError(); LocalFree(acl); fail(error, "pipe-security", code); return {}; }
    std::array<unsigned char, 32> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LocalFree(acl); fail(error, "pipe-random", ERROR_GEN_FAILURE); return {};
    }
    std::string name = "\\\\.\\pipe\\STSync-private-";
    constexpr char hex[] = "0123456789abcdef";
    for (const auto byte : random) { name += hex[byte >> 4]; name += hex[byte & 15]; }
    const std::wstring wide(name.begin(), name.end());
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), &descriptor, FALSE};
    auto impl = std::make_unique<Impl>();
    impl->pipe.value = CreateNamedPipeW(wide.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, kMaxLine + 1, kMaxLine + 1, 0, &attributes);
    const DWORD code = GetLastError();
    LocalFree(acl);
    if (impl->pipe.value == INVALID_HANDLE_VALUE) { fail(error, "pipe-create", code); return {}; }
    impl->name = std::move(name);
    return std::unique_ptr<WindowsPrivatePipe>(new WindowsPrivatePipe(std::move(impl)));
}
std::unique_ptr<WindowsPrivatePipe> WindowsPrivatePipe::connect_parent(
    const std::string& address, std::uint32_t parent_pid, std::uint64_t ticks, std::string& error,
    bool permit_handle_pull) {
    error.clear();
    constexpr std::string_view prefix = "\\\\.\\pipe\\STSync-private-";
    if (!parent_pid || parent_pid == GetCurrentProcessId() || !ticks ||
        address.size() != prefix.size() + 64 || !address.starts_with(prefix) ||
        address.find_first_not_of("0123456789abcdef", prefix.size()) != std::string::npos) {
        fail(error, "pipe-parent-input", ERROR_INVALID_PARAMETER); return {};
    }
    auto impl = std::make_unique<Impl>();
    // Reopen only to verify an expected parent identity, never for process
    // termination. Retention plus creation time prevents PID-reuse acceptance.
    impl->child.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE |
        (permit_handle_pull ? PROCESS_DUP_HANDLE : 0), FALSE, parent_pid);
    impl->permit_handle_pull = permit_handle_pull;
    impl->born = ticks;
    impl->attempted = true;
    if (!impl->child.value || creation(impl->child.value) != ticks ||
        WaitForSingleObject(impl->child.value, 0) != WAIT_TIMEOUT) {
        fail(error, "pipe-parent-identity", ERROR_ACCESS_DENIED); return {};
    }
    if (permit_handle_pull && !permitted_parent_token(impl->child.value)) {
        fail(error, "pipe-parent-token", ERROR_ACCESS_DENIED); return {};
    }
    const std::wstring wide(address.begin(), address.end());
    impl->pipe.value = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (impl->pipe.value == INVALID_HANDLE_VALUE) { fail(error, "pipe-parent-connect"); return {}; }
    ULONG actual_pid = 0;
    if (!GetNamedPipeServerProcessId(impl->pipe.value, &actual_pid) || actual_pid != parent_pid ||
        creation(impl->child.value) != ticks || WaitForSingleObject(impl->child.value, 0) != WAIT_TIMEOUT) {
        fail(error, "pipe-server-identity", ERROR_ACCESS_DENIED); return {};
    }
    impl->name = address;
    impl->connected = true;
    return std::unique_ptr<WindowsPrivatePipe>(new WindowsPrivatePipe(std::move(impl)));
}
const std::string& WindowsPrivatePipe::address() const { return impl_->name; }
std::uint64_t WindowsPrivatePipe::duplicate_peer_handle(std::uint64_t handle, std::string& error) {
    error.clear();
    const auto value = static_cast<std::uintptr_t>(handle);
    // Reject null, truncation, and all pseudo-handle encodings.
    if (!impl_->permit_handle_pull || !impl_->live() || !value ||
        static_cast<std::uint64_t>(value) != handle || value >= static_cast<std::uintptr_t>(-16)) {
        fail(error, "pipe-handle-pull-state", ERROR_INVALID_PARAMETER); return 0;
    }
    HANDLE local{};
    if (!DuplicateHandle(impl_->child.value, reinterpret_cast<HANDLE>(value),
            GetCurrentProcess(), &local, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        fail(error, "pipe-handle-pull"); return 0;
    }
    if (!impl_->live()) {
        CloseHandle(local);
        fail(error, "pipe-handle-pull-peer-gone", ERROR_BROKEN_PIPE); return 0;
    }
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(local));
}
void WindowsPrivatePipe::close() {
    impl_->connected = false;
    impl_->attempted = true;
    impl_->input.clear();
    if (impl_->pipe.value != INVALID_HANDLE_VALUE) { CloseHandle(impl_->pipe.value); impl_->pipe.value = INVALID_HANDLE_VALUE; }
    if (impl_->child.value != INVALID_HANDLE_VALUE) { CloseHandle(impl_->child.value); impl_->child.value = INVALID_HANDLE_VALUE; }
}
bool WindowsPrivatePipe::accept_owned_child(void* owned_process, std::uint64_t ticks,
                                           std::uint32_t timeout, std::string& error) {
    error.clear();
    if (impl_->attempted || !owned_process || !ticks || timeout == 0 || timeout > kMaxWait) {
        close(); return fail(error, "pipe-accept-state", ERROR_INVALID_PARAMETER);
    }
    impl_->attempted = true;
    if (!DuplicateHandle(GetCurrentProcess(), owned_process, GetCurrentProcess(), &impl_->child.value,
                         0, FALSE, DUPLICATE_SAME_ACCESS)) {
        const DWORD code = GetLastError(); close(); return fail(error, "pipe-child-handle", code);
    }
    impl_->born = ticks;
    const DWORD expected_pid = GetProcessId(impl_->child.value);
    if (!expected_pid || creation(impl_->child.value) != ticks || WaitForSingleObject(impl_->child.value, 0) != WAIT_TIMEOUT) {
        close(); return fail(error, "pipe-child-identity", ERROR_ACCESS_DENIED);
    }
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event.value) { const DWORD code = GetLastError(); close(); return fail(error, "pipe-event", code); }
    OVERLAPPED ov{}; ov.hEvent = event.value;
    if (!ConnectNamedPipe(impl_->pipe.value, &ov)) {
        const DWORD code = GetLastError();
        DWORD count = 0;
        if (code != ERROR_PIPE_CONNECTED && (code != ERROR_IO_PENDING || !finish(impl_->pipe.value, ov, timeout, count, error))) {
            if (error.empty()) fail(error, "pipe-connect", code);
            close(); return false;
        }
    }
    ULONG peer = 0;
    if (!GetNamedPipeClientProcessId(impl_->pipe.value, &peer) || peer != expected_pid ||
        creation(impl_->child.value) != ticks || WaitForSingleObject(impl_->child.value, 0) != WAIT_TIMEOUT) {
        close(); return fail(error, "pipe-peer-identity", ERROR_ACCESS_DENIED);
    }
    impl_->connected = true;
    return true;
}
bool WindowsPrivatePipe::send_line(std::string_view json, std::uint32_t timeout, std::string& error) {
    error.clear();
    if (!impl_->live() || json.empty() || json.size() > kMaxLine || json.find_first_of("\r\n\0", 0, 3) != std::string_view::npos ||
        timeout == 0 || timeout > kMaxWait) {
        close(); return fail(error, "pipe-send-state", ERROR_INVALID_PARAMETER);
    }
    const std::string frame = std::string(json) + '\n';
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event.value) { const DWORD code = GetLastError(); close(); return fail(error, "pipe-event", code); }
    OVERLAPPED ov{}; ov.hEvent = event.value;
    DWORD count = 0;
    if (!WriteFile(impl_->pipe.value, frame.data(), static_cast<DWORD>(frame.size()), &count, &ov)) {
        const DWORD code = GetLastError();
        if (code != ERROR_IO_PENDING || !finish(impl_->pipe.value, ov, timeout, count, error)) {
            if (error.empty()) fail(error, "pipe-write", code);
            close(); return false;
        }
    }
    if (count != frame.size() || !impl_->live()) { close(); return fail(error, "pipe-write-short-or-child-gone", ERROR_BROKEN_PIPE); }
    return true;
}
bool WindowsPrivatePipe::receive_line(std::string& json, std::uint32_t timeout, std::string& error) {
    error.clear(); json.clear();
    if (!impl_->live() || timeout == 0 || timeout > kMaxWait) { close(); return fail(error, "pipe-read-state", ERROR_INVALID_PARAMETER); }
    const ULONGLONG deadline = GetTickCount64() + timeout;
    return receive_until(json, deadline, error);
}
bool WindowsPrivatePipe::receive_prepared_arm(std::string& json, std::uint64_t expiry, std::string& error) {
    error.clear(); json.clear();
    const auto now=GetTickCount64();
    if(!impl_->live() || !impl_->permit_handle_pull || impl_->preparation_read ||
       expiry<=now || expiry-now>300000) {
        close(); return fail(error,"pipe-preparation-state",ERROR_INVALID_PARAMETER);
    }
    impl_->preparation_read=true;
    return receive_until(json,expiry,error);
}
bool WindowsPrivatePipe::receive_until(std::string& json, std::uint64_t deadline, std::string& error) {
    for (;;) {
        const auto newline = impl_->input.find('\n');
        if (newline != std::string::npos) {
            if (!newline || newline > kMaxLine || !impl_->live() || GetTickCount64() >= deadline) {
                close(); return fail(error, "pipe-read-frame", ERROR_INVALID_DATA);
            }
            json = impl_->input.substr(0, newline);
            impl_->input.erase(0, newline + 1);
            if (json.find_first_of("\r\0", 0, 2) != std::string::npos) { json.clear(); close(); return fail(error, "pipe-read-frame", ERROR_INVALID_DATA); }
            return true;
        }
        const auto now = GetTickCount64();
        if (impl_->input.size() > kMaxLine || now >= deadline) { close(); return fail(error, "pipe-read-limit", ERROR_TIMEOUT); }
        std::array<char, 4096> bytes{};
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event.value) { const DWORD code = GetLastError(); close(); return fail(error, "pipe-event", code); }
        OVERLAPPED ov{}; ov.hEvent = event.value;
        DWORD count = 0;
        if (!ReadFile(impl_->pipe.value, bytes.data(), static_cast<DWORD>(bytes.size()), &count, &ov)) {
            const DWORD code = GetLastError();
            if (code != ERROR_IO_PENDING || !finish(impl_->pipe.value, ov, static_cast<DWORD>(deadline - now), count, error)) {
                if (error.empty()) fail(error, "pipe-read", code);
                close(); return false;
            }
        }
        if (!count || !impl_->live()) { close(); return fail(error, "pipe-read-closed", ERROR_BROKEN_PIPE); }
        impl_->input.append(bytes.data(), count);
    }
}
}
#endif
#if !defined(_WIN32)
namespace stsync::desktop {
struct WindowsPrivatePipe::Impl {};
WindowsPrivatePipe::WindowsPrivatePipe(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
WindowsPrivatePipe::~WindowsPrivatePipe() = default;
namespace {
bool unsupported_private_pipe(std::string& error) {
    error = "Windows private pipe is unavailable on this platform";
    return false;
}
}
std::unique_ptr<WindowsPrivatePipe> WindowsPrivatePipe::create(std::string& error) {
    unsupported_private_pipe(error); return {};
}
std::unique_ptr<WindowsPrivatePipe> WindowsPrivatePipe::connect_parent(const std::string&,
        std::uint32_t, std::uint64_t, std::string& error, bool) {
    unsupported_private_pipe(error); return {};
}
const std::string& WindowsPrivatePipe::address() const { static const std::string empty; return empty; }
bool WindowsPrivatePipe::accept_owned_child(void*, std::uint64_t, std::uint32_t, std::string& error) {
    return unsupported_private_pipe(error);
}
bool WindowsPrivatePipe::send_line(std::string_view, std::uint32_t, std::string& error) {
    return unsupported_private_pipe(error);
}
bool WindowsPrivatePipe::receive_line(std::string& output, std::uint32_t, std::string& error) {
    output.clear(); return unsupported_private_pipe(error);
}
bool WindowsPrivatePipe::receive_prepared_arm(std::string& output, std::uint64_t, std::string& error) {
    output.clear(); return unsupported_private_pipe(error);
}
std::uint64_t WindowsPrivatePipe::duplicate_peer_handle(std::uint64_t, std::string& error) {
    unsupported_private_pipe(error); return 0;
}
void WindowsPrivatePipe::close() {}
}
#endif
