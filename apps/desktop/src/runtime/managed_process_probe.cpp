#include "runtime/managed_process_probe.hpp"
#include "engine/macos_process_identity.hpp"

#include <cstdint>
#include <limits>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <winternl.h>
#include <algorithm>
#include <cwctype>
#include <string>
#elif defined(__linux__)
#include <array>
#include <cerrno>
#include <charconv>
#include <fcntl.h>
#include <linux/magic.h>
#include <string>
#include <string_view>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace stsync::desktop {
namespace {
#if defined(__linux__)
struct FileDescriptor {
    int value;
    ~FileDescriptor() { if (value >= 0) close(value); }
};

ManagedProcessState missing_pid(std::uint32_t pid) {
    // A hidden /proc entry can also return ENOENT. Only the independent kernel
    // PID lookup may establish absence; unsupported/denied lookups stay unknown.
#if defined(SYS_pidfd_open)
    const long result = syscall(SYS_pidfd_open, static_cast<int>(pid), 0U);
    if (result >= 0) {
        close(static_cast<int>(result));
        return ManagedProcessState::Unknown;
    }
    if (errno == ESRCH) return ManagedProcessState::ProvenGone;
#else
    (void)pid;
#endif
    return ManagedProcessState::Unknown;
}

ManagedProcessState linux_probe(const RunRecordIdentity& identity) {
    if (identity.pid > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        return ManagedProcessState::Unknown;
    const FileDescriptor proc{open("/proc", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (proc.value < 0) return ManagedProcessState::Unknown;
    struct statfs filesystem{};
    if (fstatfs(proc.value, &filesystem) != 0 || filesystem.f_type != PROC_SUPER_MAGIC)
        return ManagedProcessState::Unknown;
    const std::string name = std::to_string(identity.pid);
    const FileDescriptor directory{openat(proc.value, name.c_str(),
        O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (directory.value < 0)
        return errno == ENOENT ? missing_pid(identity.pid) : ManagedProcessState::Unknown;
    const FileDescriptor stat{openat(directory.value, "stat", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
    if (stat.value < 0)
        return errno == ENOENT ? missing_pid(identity.pid) : ManagedProcessState::Unknown;
    // Fixed-size reads of the kernel-generated proc file: no retry loop, stream
    // extraction from an arbitrary file, or unbounded wait for EOF.
    std::array<char, 8192> buffer{};
    const ssize_t count = read(stat.value, buffer.data(), buffer.size());
    if (count <= 0 || static_cast<std::size_t>(count) == buffer.size()) return ManagedProcessState::Unknown;
    char extra{};
    if (read(stat.value, &extra, 1) != 0) return ManagedProcessState::Unknown;
    const std::string_view text(buffer.data(), static_cast<std::size_t>(count));
    const auto opening = text.find('(');
    const auto closing = text.rfind(')');
    if (opening == std::string_view::npos || closing == std::string_view::npos || closing <= opening)
        return ManagedProcessState::Unknown;
    std::uint32_t observed_pid = 0;
    const auto pid_end = text.find(' ');
    if (pid_end == std::string_view::npos) return ManagedProcessState::Unknown;
    const auto parsed_pid = std::from_chars(text.data(), text.data() + pid_end, observed_pid);
    if (parsed_pid.ec != std::errc{} || parsed_pid.ptr != text.data() + pid_end || observed_pid != identity.pid)
        return ManagedProcessState::Unknown;
    std::string_view remaining = text.substr(closing + 1);
    char state = '\0';
    std::uint64_t creation = 0;
    for (int field = 3; field <= 22; ++field) {
        const auto start = remaining.find_first_not_of(" \t\r\n");
        if (start == std::string_view::npos) return ManagedProcessState::Unknown;
        remaining.remove_prefix(start);
        const auto end = remaining.find_first_of(" \t\r\n");
        const auto token = remaining.substr(0, end);
        if (field == 3) {
            if (token.size() != 1) return ManagedProcessState::Unknown;
            state = token.front();
        }
        if (field == 22) {
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), creation);
            if (parsed.ec != std::errc{} || parsed.ptr != token.data() + token.size() || creation == 0)
                return ManagedProcessState::Unknown;
        }
        if (end == std::string_view::npos && field != 22) return ManagedProcessState::Unknown;
        if (end != std::string_view::npos) remaining.remove_prefix(end);
    }
    if (creation != identity.creation_time_ticks || state == 'Z' || state == 'X' || state == 'x')
        return ManagedProcessState::ProvenGone;
    if (std::string_view("RSDTtWIP").find(state) == std::string_view::npos)
        return ManagedProcessState::Unknown;
    return ManagedProcessState::MatchingLive;
}
#endif
} // namespace

ManagedProcessState probe_managed_process(const RunRecordIdentity& identity) {
    if (identity.pid == 0 || identity.creation_time_ticks == 0) return ManagedProcessState::Unknown;
#if defined(_WIN32)
    if (identity.platform != "windows") return ManagedProcessState::Unknown;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, identity.pid);
    if (process == nullptr) {
        return GetLastError() == ERROR_INVALID_PARAMETER ? ManagedProcessState::ProvenGone
                                                        : ManagedProcessState::Unknown;
    }
    const DWORD wait = WaitForSingleObject(process, 0);
    if (wait != WAIT_TIMEOUT) {
        CloseHandle(process);
        return wait == WAIT_OBJECT_0 ? ManagedProcessState::ProvenGone : ManagedProcessState::Unknown;
    }
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(process, &creation, &exit, &kernel, &user) == 0) {
        CloseHandle(process);
        return ManagedProcessState::Unknown;
    }
    ULARGE_INTEGER ticks{};
    ticks.LowPart = creation.dwLowDateTime;
    ticks.HighPart = creation.dwHighDateTime;
    const DWORD final_wait = WaitForSingleObject(process, 0);
    CloseHandle(process);
    if (final_wait == WAIT_OBJECT_0) return ManagedProcessState::ProvenGone;
    if (final_wait != WAIT_TIMEOUT || ticks.QuadPart == 0) return ManagedProcessState::Unknown;
    return ticks.QuadPart == identity.creation_time_ticks ? ManagedProcessState::MatchingLive
                                                         : ManagedProcessState::ProvenGone;
#elif defined(__linux__)
    if (identity.platform != "linux") return ManagedProcessState::Unknown;
    return linux_probe(identity);
#elif defined(__APPLE__)
    if (identity.platform != "macos") return ManagedProcessState::Unknown;
    const auto observed = observe_macos_process(identity.pid);
    if (observed.kind == MacosObservationKind::kExited) return ManagedProcessState::ProvenGone;
    if (observed.kind != MacosObservationKind::kAlive) return ManagedProcessState::Unknown;
    return observed.creation_time_ticks == identity.creation_time_ticks
        ? ManagedProcessState::MatchingLive : ManagedProcessState::ProvenGone;
#else
    (void)identity;
    return ManagedProcessState::Unknown;
#endif
}

namespace {
#if defined(_WIN32)
std::wstring normalize_win_path_lower(std::wstring text) {
    for (wchar_t& ch : text) {
        if (ch == L'/') ch = L'\\';
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    if (text.rfind(L"\\\\?\\", 0) == 0) {
        text.erase(0, 4);
    }
    while (text.size() > 3 && text.back() == L'\\') {
        text.pop_back();
    }
    return text;
}

bool read_remote_unicode_string(HANDLE process, const UNICODE_STRING& ustr, std::wstring* out) {
    if (ustr.Length == 0 || ustr.Buffer == nullptr || ustr.Length > 32768) {
        return false;
    }
    std::wstring buf(ustr.Length / sizeof(wchar_t), L'\0');
    SIZE_T bytesRead = 0;
    if (!ReadProcessMemory(process, ustr.Buffer, buf.data(), ustr.Length, &bytesRead) ||
        bytesRead != ustr.Length) {
        return false;
    }
    *out = std::move(buf);
    return true;
}

// On 64-bit Windows, RTL_USER_PROCESS_PARAMETERS holds CurrentDirectory.DosPath at offset 0x38
// and CommandLine at offset 0x70 (stable across Windows 7..11 x64).
struct Win64PebPartial {
    BYTE reserved1[0x20];
    PVOID processParameters;
};

struct Win64ProcessParamsPartial {
    BYTE reserved1[0x38];
    UNICODE_STRING currentDirectoryDosPath;
    PVOID currentDirectoryHandle;
    UNICODE_STRING dllPath;
    UNICODE_STRING imagePathName;
    UNICODE_STRING commandLine;
};
#endif
}  // namespace

ExternalTavernProbe probe_external_tavern_in_directory(
    const std::filesystem::path& instance_directory,
    std::uint32_t exclude_pid) {
    ExternalTavernProbe result;
    if (instance_directory.empty()) {
        return result;
    }
#if defined(_WIN32) && defined(_WIN64)
    std::error_code ec;
    const auto canonical = std::filesystem::weakly_canonical(instance_directory, ec);
    const std::wstring targetDir = normalize_win_path_lower(
        (ec ? instance_directory : canonical).wstring());
    if (targetDir.empty()) {
        return result;
    }

    using NtQueryInfoFn = NTSTATUS(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll == nullptr) {
        return result;
    }
    const auto ntQuery =
        reinterpret_cast<NtQueryInfoFn>(GetProcAddress(ntdll, "NtQueryInformationProcess"));
    if (ntQuery == nullptr) {
        return result;
    }

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return result;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ProcessID == 0 || entry.th32ProcessID == exclude_pid) {
                continue;
            }
            if (_wcsicmp(entry.szExeFile, L"node.exe") != 0) {
                continue;
            }
            HANDLE proc = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE,
                                      entry.th32ProcessID);
            if (proc == nullptr) {
                continue;
            }
            PROCESS_BASIC_INFORMATION pbi{};
            ULONG retLen = 0;
            const NTSTATUS st =
                ntQuery(proc, ProcessBasicInformation, &pbi, sizeof(pbi), &retLen);
            if (st == 0 && pbi.PebBaseAddress != nullptr) {
                Win64PebPartial peb{};
                SIZE_T readBytes = 0;
                if (ReadProcessMemory(proc, pbi.PebBaseAddress, &peb, sizeof(peb), &readBytes) &&
                    readBytes == sizeof(peb) && peb.processParameters != nullptr) {
                    Win64ProcessParamsPartial params{};
                    if (ReadProcessMemory(proc, peb.processParameters, &params, sizeof(params),
                                          &readBytes) &&
                        readBytes == sizeof(params)) {
                        std::wstring cwd;
                        std::wstring cmd;
                        read_remote_unicode_string(proc, params.currentDirectoryDosPath, &cwd);
                        read_remote_unicode_string(proc, params.commandLine, &cmd);
                        const std::wstring cwdNorm = normalize_win_path_lower(cwd);
                        const std::wstring cmdNorm = normalize_win_path_lower(cmd);
                        const bool isServerJs = cmdNorm.find(L"server.js") != std::wstring::npos;
                        const bool dirMatches =
                            (!cwdNorm.empty() && cwdNorm == targetDir) ||
                            (!cmdNorm.empty() && cmdNorm.find(targetDir) != std::wstring::npos);
                        if (isServerJs && dirMatches) {
                            CloseHandle(proc);
                            CloseHandle(snapshot);
                            result.detected = true;
                            result.pid = static_cast<std::uint32_t>(entry.th32ProcessID);
                            return result;
                        }
                    }
                }
            }
            CloseHandle(proc);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
#else
    (void)exclude_pid;
    return result;
#endif
}

} // namespace stsync::desktop
