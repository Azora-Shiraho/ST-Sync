// Controlled process launching for install tools and the tavern service.
//
// Nothing here goes through a shell: the executable is passed as the program
// path and every argument as a separate element that is quoted for the
// operating system without being interpreted. A started child is recorded with
// its identifier and its creation time, so a stop request can prove it is still
// addressing the same process before it ends anything.

#include "runtime/process_handle.hpp"
#include "runtime/verification_policy.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "engine/toolchain.hpp"
#include "stsync/core/sha256.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <tlhelp32.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace stsync::desktop {

namespace {

namespace fs = std::filesystem;

constexpr std::size_t kCommandLineDigestChars = 16;
constexpr std::size_t kMaxCapturedOutputBytes = 65536;
constexpr std::uint32_t kCaptureTimeoutMs = 30000;
constexpr std::uint32_t kForceStopTimeoutMs = 10000;
constexpr std::uint32_t kOutputPollMs = 20;

std::string digest_of_command_line(std::string_view command_line) {
    if (command_line.empty()) {
        return {};
    }
    const std::string hex = core::sha256_hex(command_line);
    return hex.size() > kCommandLineDigestChars ? hex.substr(0, kCommandLineDigestChars) : hex;
}

#if defined(_WIN32)

std::string failure_text(const std::string& what, unsigned long code) {
    return what + "（错误码 " + std::to_string(code) + "）。";
}

std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0);
    if (size <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}

std::string wide_to_utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::uint64_t filetime_ticks(const FILETIME& time) {
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return static_cast<std::uint64_t>(value.QuadPart);
}

// Quoting for the command line format the C runtime parses. A backslash only
// escapes the quote that follows it, so runs of backslashes are doubled before
// a quote and at the end of a quoted argument.
std::string quote_argument(std::string_view argument) {
    const bool needs_quotes =
        argument.empty() || argument.find_first_of(" \t\n\v\"") != std::string_view::npos;
    if (!needs_quotes) {
        return std::string(argument);
    }
    std::string result;
    result.push_back('"');
    std::size_t backslashes = 0;
    for (const char character : argument) {
        if (character == '\\') {
            ++backslashes;
            continue;
        }
        if (character == '"') {
            result.append(backslashes * 2 + 1, '\\');
            result.push_back('"');
            backslashes = 0;
            continue;
        }
        result.append(backslashes, '\\');
        backslashes = 0;
        result.push_back(character);
    }
    result.append(backslashes * 2, '\\');
    result.push_back('"');
    return result;
}

struct CaseInsensitiveLess {
    bool operator()(const std::wstring& left, const std::wstring& right) const {
        return _wcsicmp(left.c_str(), right.c_str()) < 0;
    }
};

// The child sees the parent environment plus the requested variables. An empty
// override list inherits the parent block untouched.
std::vector<wchar_t> build_environment_block(
    const std::vector<std::pair<std::string, std::string>>& overrides) {
    std::map<std::wstring, std::wstring, CaseInsensitiveLess> entries;
    if (LPWCH current = GetEnvironmentStringsW(); current != nullptr) {
        for (const wchar_t* item = current; *item != L'\0'; item += wcslen(item) + 1) {
            const wchar_t* equals = wcschr(item, L'=');
            if (equals == nullptr || equals == item) {
                continue;  // skip the "=C:=..." entries that are not variables
            }
            entries.emplace(std::wstring(item, static_cast<std::size_t>(equals - item)),
                            std::wstring(equals + 1));
        }
        FreeEnvironmentStringsW(current);
    }
    for (const std::pair<std::string, std::string>& item : overrides) {
        entries[utf8_to_wide(item.first)] = utf8_to_wide(item.second);
    }

    std::vector<wchar_t> block;
    block.reserve(entries.size() * 32);
    for (const auto& entry : entries) {
        block.insert(block.end(), entry.first.begin(), entry.first.end());
        block.push_back(L'=');
        block.insert(block.end(), entry.second.begin(), entry.second.end());
        block.push_back(L'\0');
    }
    block.push_back(L'\0');
    return block;
}

BOOL CALLBACK close_windows_of_process(HWND window, LPARAM parameter) {
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    if (owner == static_cast<DWORD>(parameter)) {
        PostMessageW(window, WM_CLOSE, 0, 0);
    }
    return TRUE;
}

// Terminates one process. Used both directly and while walking a process tree.
void terminate_process_id(std::uint32_t pid) {
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (process != nullptr) {
        TerminateProcess(process, 1);
        CloseHandle(process);
    }
}

struct ProcessNode {
    std::uint32_t pid{0};
    std::uint32_t parent{0};
};

std::vector<ProcessNode> snapshot_processes() {
    std::vector<ProcessNode> nodes;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return nodes;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry) != 0) {
        do {
            nodes.push_back(ProcessNode{entry.th32ProcessID, entry.th32ParentProcessID});
        } while (Process32NextW(snapshot, &entry) != 0);
    }
    CloseHandle(snapshot);
    return nodes;
}

// Fallback for the case where the child could not be placed in a job object:
// children are collected from a process snapshot and ended from the leaves up,
// so a descendant cannot survive by outliving its parent.
void terminate_process_tree(std::uint32_t root_pid) {
    const std::vector<ProcessNode> nodes = snapshot_processes();
    std::vector<std::uint32_t> ordered;
    std::vector<std::uint32_t> frontier{root_pid};
    while (!frontier.empty()) {
        const std::uint32_t current = frontier.back();
        frontier.pop_back();
        ordered.push_back(current);
        for (const ProcessNode& node : nodes) {
            if (node.parent == current && node.pid != current) {
                frontier.push_back(node.pid);
            }
        }
    }
    for (auto item = ordered.rbegin(); item != ordered.rend(); ++item) {
        terminate_process_id(*item);
    }
}

HANDLE create_job_object() {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job == nullptr) {
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits,
                                sizeof(limits)) == 0) {
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

// What the operating system is actually asked to start. A batch file is not an
// executable image and needs the command interpreter, so the interpreter is
// started with the script as its first argument. An argument that the
// interpreter would treat as syntax is refused instead of being passed through,
// which keeps the launch free of an injection surface.
struct LaunchTarget {
    fs::path application;
    std::vector<std::string> arguments;
};

bool is_batch_file(const fs::path& executable) {
    std::string extension = path_to_utf8(executable.extension());
    for (char& character : extension) {
        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }
    }
    return extension == ".cmd" || extension == ".bat";
}

std::string resolve_launch_target(const ProcessStartRequest& request, LaunchTarget* target) {
    target->application = request.executable;
    target->arguments = request.arguments;
    if (!is_batch_file(request.executable)) {
        return {};
    }
    for (const std::string& argument : request.arguments) {
        if (argument.find_first_of("&|<>^%\r\n\"") != std::string::npos) {
            return "批处理程序参数包含命令行特殊字符，无法安全启动。";
        }
    }
    std::wstring interpreter(32768, L'\0');
    const DWORD size = GetEnvironmentVariableW(L"ComSpec", interpreter.data(),
                                               static_cast<DWORD>(interpreter.size()));
    if (size == 0 || size >= interpreter.size()) {
        target->application = fs::path(L"cmd.exe");
    } else {
        interpreter.resize(size);
        target->application = fs::path(interpreter);
    }
    target->arguments.clear();
    target->arguments.push_back("/c");
    target->arguments.push_back(path_to_utf8(request.executable));
    for (const std::string& argument : request.arguments) {
        target->arguments.push_back(argument);
    }
    return {};
}

class WindowsProcessHandle final : public ProcessHandle {
public:
    WindowsProcessHandle(HANDLE process, HANDLE job) : m_process(process), m_job(job) {}

    ~WindowsProcessHandle() override {
        if (m_job != nullptr) {
            CloseHandle(m_job);
        }
        if (m_process != nullptr) {
            CloseHandle(m_process);
        }
    }

    WindowsProcessHandle(const WindowsProcessHandle&) = delete;
    WindowsProcessHandle& operator=(const WindowsProcessHandle&) = delete;

    void adopt_child(ChildProcess child) { m_child = std::move(child); }

    bool is_running() override {
        if (m_process == nullptr) {
            return false;
        }
        if (WaitForSingleObject(m_process, 0) == WAIT_OBJECT_0) {
            m_exited = true;
            return false;
        }
        // The stored identity decides, not a cached flag: an identifier that was
        // reused by another process must not look like our child.
        return process_identity_live(m_child.identity);
    }

    int exit_code() const override {
        if (m_process == nullptr) {
            return -1;
        }
        DWORD code = 0;
        if (GetExitCodeProcess(m_process, &code) == 0) {
            return -1;
        }
        if (code == STILL_ACTIVE) {
            return -1;
        }
        m_exited = true;
        m_exit_code = static_cast<int>(code);
        return m_exit_code;
    }

    bool request_stop(std::uint32_t timeout_ms) override {
        if (!is_running()) {
            return false;
        }
        EnumWindows(&close_windows_of_process,
                    static_cast<LPARAM>(static_cast<INT_PTR>(m_child.identity.pid)));
        return WaitForSingleObject(m_process, timeout_ms) == WAIT_OBJECT_0;
    }

    bool force_stop() override {
        if (!is_running()) {
            // Either the process is gone or the identifier now belongs to a
            // different process; neither may be terminated.
            return false;
        }
        bool requested = false;
        if (m_job != nullptr) {
            requested = TerminateJobObject(m_job, 1) != 0;
        }
        if (!requested && m_process != nullptr) {
            requested = TerminateProcess(m_process, 1) != 0;
        }
        if (!requested) {
            terminate_process_tree(m_child.identity.pid);
        }
        const bool exited = WaitForSingleObject(m_process, kForceStopTimeoutMs) == WAIT_OBJECT_0;
        if (!exited) {
            // The job object can fail to cover a descendant that broke away; the
            // snapshot walk still ends the tree that started at our child.
            terminate_process_tree(m_child.identity.pid);
            WaitForSingleObject(m_process, 1000);
        }
        return WaitForSingleObject(m_process, 0) == WAIT_OBJECT_0;
    }

private:
    HANDLE m_process{nullptr};
    HANDLE m_job{nullptr};
    mutable bool m_exited{false};
    mutable int m_exit_code{-1};
};

#endif  // _WIN32

#if !defined(_WIN32)

std::string quote_argument(std::string_view argument) {
    std::string result;
    result.push_back('\'');
    for (const char character : argument) {
        if (character == '\'') {
            result += "'\\''";
        } else {
            result.push_back(character);
        }
    }
    result.push_back('\'');
    return result;
}

struct SimpleProcessHandle final : ProcessHandle {
    std::uint32_t pid{0};

    void adopt_child(ChildProcess child) { m_child = std::move(child); }

    bool is_running() override { return process_identity_live(m_child.identity); }

    int exit_code() const override { return m_exit_code; }

    bool request_stop(std::uint32_t timeout_ms) override {
        if (!is_running()) {
            return false;
        }
        if (kill(static_cast<pid_t>(pid), SIGTERM) != 0) {
            return false;
        }
        return wait_for_exit(m_child.identity, timeout_ms);
    }

    bool force_stop() override {
        if (!is_running()) {
            return false;
        }
        // The child leads its own process group, so the whole tree is signalled.
        if (kill(-static_cast<pid_t>(pid), SIGKILL) != 0) {
            kill(static_cast<pid_t>(pid), SIGKILL);
        }
        return wait_for_exit(m_child.identity, kForceStopTimeoutMs);
    }

    mutable int m_exit_code{-1};
};

#endif  // !_WIN32

}  // namespace

std::string build_command_line(const std::filesystem::path& executable,
                               const std::vector<std::string>& arguments) {
    std::string line = quote_argument(path_to_utf8(executable));
    for (const std::string& argument : arguments) {
        line.push_back(' ');
        line += quote_argument(argument);
    }
    return line;
}

#if defined(_WIN32)

ProcessStartResult start_process(const ProcessStartRequest& request) {
    ProcessStartResult result;
    if (!verification::process_allowed()) {
        result.error = "离线自检禁止启动外部进程。";
        return result;
    }
    if (request.executable.empty()) {
        result.error = "没有指定要启动的程序。";
        return result;
    }

    std::error_code code;
    if (!fs::exists(request.executable, code)) {
        result.error = "找不到要启动的程序：" + path_to_utf8(request.executable) + "。";
        return result;
    }

    LaunchTarget target;
    const std::string target_error = resolve_launch_target(request, &target);
    if (!target_error.empty()) {
        result.error = target_error;
        return result;
    }

    const std::string command_line = build_command_line(target.application, target.arguments);

    std::wstring application = utf8_to_wide(path_to_utf8(target.application));
    application.push_back(L'\0');
    std::wstring command = utf8_to_wide(command_line);
    command.push_back(L'\0');

    const fs::path directory =
        request.working_directory.empty() ? request.executable.parent_path()
                                         : request.working_directory;
    std::wstring working = utf8_to_wide(path_to_utf8(directory));
    working.push_back(L'\0');

    std::vector<wchar_t> environment;
    if (!request.environment.empty()) {
        environment = build_environment_block(request.environment);
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    HANDLE output = nullptr;
    bool inherit_handles = false;
    if (request.detached_console) {
        flags |= CREATE_NEW_CONSOLE;
    } else {
        flags |= CREATE_NO_WINDOW;
        if (!request.output_file.empty()) {
            SECURITY_ATTRIBUTES attributes{};
            attributes.nLength = sizeof(attributes);
            attributes.bInheritHandle = TRUE;
            output = CreateFileW(request.output_file.c_str(), FILE_APPEND_DATA,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
            if (output != INVALID_HANDLE_VALUE) {
                startup.dwFlags |= STARTF_USESTDHANDLES;
                startup.hStdOutput = output;
                startup.hStdError = output;
                startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
                inherit_handles = true;
            } else {
                output = nullptr;
            }
        }
    }

    PROCESS_INFORMATION information{};
    const BOOL created = CreateProcessW(
        application.data(), command.data(), nullptr, nullptr, inherit_handles ? TRUE : FALSE, flags,
        environment.empty() ? nullptr : environment.data(), working.data(), &startup,
        &information);
    const DWORD create_error = created == 0 ? GetLastError() : 0;
    if (output != nullptr) {
        CloseHandle(output);
    }
    if (created == 0) {
        result.error = failure_text("无法启动程序：" + path_to_utf8(request.executable),
                                    static_cast<unsigned long>(create_error));
        return result;
    }

    CloseHandle(information.hThread);

    HANDLE job = create_job_object();
    if (job != nullptr && AssignProcessToJobObject(job, information.hProcess) == 0) {
        // Nested jobs are unavailable: keep no job handle and fall back to the
        // snapshot walk when the tree has to be ended.
        CloseHandle(job);
        job = nullptr;
    }

    FILETIME creation{};
    FILETIME exit{};
    FILETIME kernel{};
    FILETIME user{};
    ChildProcess child;
    child.identity.pid = static_cast<std::uint32_t>(information.dwProcessId);
    if (GetProcessTimes(information.hProcess, &creation, &exit, &kernel, &user) != 0) {
        child.identity.creation_time_ticks = filetime_ticks(creation);
    }
    child.identity.platform = "windows";
    child.identity.command_line_digest = digest_of_command_line(command_line);
    child.identity.executable = path_to_utf8(target.application);
    child.executable = request.executable;
    child.arguments = request.arguments;
    child.working_directory = directory;
    child.started = true;

    auto handle = std::make_shared<WindowsProcessHandle>(information.hProcess, job);
    handle->adopt_child(std::move(child));
    result.handle = handle;
    return result;
}

CommandResult run_process_capture(const ProcessStartRequest& request) {
    CommandResult result;
    if (!verification::process_allowed()) {
        result.failure = "离线自检禁止启动外部进程。";
        return result;
    }
    if (request.executable.empty()) {
        result.failure = "没有指定要运行的程序。";
        return result;
    }
    std::error_code code;
    if (!fs::exists(request.executable, code)) {
        result.failure = "找不到要运行的程序：" + path_to_utf8(request.executable) + "。";
        return result;
    }

    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.bInheritHandle = TRUE;
    HANDLE read_end = nullptr;
    HANDLE write_end = nullptr;
    if (CreatePipe(&read_end, &write_end, &attributes, 0) == 0) {
        result.failure = failure_text("无法创建输出管道：", static_cast<unsigned long>(GetLastError()));
        return result;
    }
    SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

    LaunchTarget target;
    const std::string target_error = resolve_launch_target(request, &target);
    if (!target_error.empty()) {
        CloseHandle(read_end);
        CloseHandle(write_end);
        result.failure = target_error;
        return result;
    }

    const std::string command_line = build_command_line(target.application, target.arguments);
    std::wstring application = utf8_to_wide(path_to_utf8(target.application));
    application.push_back(L'\0');
    std::wstring command = utf8_to_wide(command_line);
    command.push_back(L'\0');
    const fs::path directory = request.working_directory.empty() ? request.executable.parent_path()
                                                                : request.working_directory;
    std::wstring working = utf8_to_wide(path_to_utf8(directory));
    working.push_back(L'\0');
    std::vector<wchar_t> environment;
    if (!request.environment.empty()) {
        environment = build_environment_block(request.environment);
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = write_end;
    startup.hStdError = write_end;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION information{};
    const BOOL created = CreateProcessW(application.data(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW,
                                        environment.empty() ? nullptr : environment.data(),
                                        working.data(), &startup, &information);
    const DWORD create_error = created == 0 ? GetLastError() : 0;
    CloseHandle(write_end);
    if (created == 0) {
        CloseHandle(read_end);
        result.failure =
            failure_text("无法运行程序：" + path_to_utf8(request.executable), create_error);
        return result;
    }
    CloseHandle(information.hThread);
    result.started = true;

    const std::size_t limit =
        request.max_output_bytes == 0 ? kMaxCapturedOutputBytes : request.max_output_bytes;
    const std::uint32_t timeout_ms =
        request.timeout_ms == 0 ? kCaptureTimeoutMs : request.timeout_ms;
    const auto started_at = std::chrono::steady_clock::now();
    bool timed_out = false;
    bool process_exited = false;
    std::size_t dropped = 0;

    // Read what the pipe holds, then look at the process. A command that writes
    // more than the bound keeps running because its output is drained and
    // discarded instead of blocking on a full pipe.
    for (;;) {
        bool drained = false;
        for (;;) {
            DWORD available = 0;
            if (PeekNamedPipe(read_end, nullptr, 0, nullptr, &available, nullptr) == 0 ||
                available == 0) {
                break;
            }
            char buffer[4096];
            const DWORD wanted =
                available < sizeof(buffer) ? available : static_cast<DWORD>(sizeof(buffer));
            DWORD read = 0;
            if (ReadFile(read_end, buffer, wanted, &read, nullptr) == 0 || read == 0) {
                break;
            }
            const std::size_t room = limit > result.standard_output.size()
                                         ? limit - result.standard_output.size()
                                         : 0;
            const std::size_t keep = read < room ? read : room;
            result.standard_output.append(buffer, keep);
            dropped += read - keep;
            drained = true;
        }

        if (!process_exited &&
            WaitForSingleObject(information.hProcess, 0) == WAIT_OBJECT_0) {
            process_exited = true;
        }
        if (process_exited && !drained) {
            break;
        }
        if (!process_exited && timeout_ms > 0 &&
            std::chrono::steady_clock::now() - started_at >=
                std::chrono::milliseconds(timeout_ms)) {
            timed_out = true;
            TerminateProcess(information.hProcess, 1);
            terminate_process_tree(static_cast<std::uint32_t>(information.dwProcessId));
            WaitForSingleObject(information.hProcess, 5000);
            process_exited = true;
            continue;
        }
        if (!drained) {
            WaitForSingleObject(information.hProcess, kOutputPollMs);
        }
    }
    CloseHandle(read_end);

    DWORD exit_code = 0;
    GetExitCodeProcess(information.hProcess, &exit_code);
    result.exit_code = static_cast<int>(exit_code);
    CloseHandle(information.hProcess);

    if (timed_out) {
        result.failure = "命令执行超时，已结束该进程。";
    } else if (dropped > 0) {
        result.standard_error += "输出已截断。";
    }
    return result;
}

#else  // !_WIN32

ProcessStartResult start_process(const ProcessStartRequest& request) {
    ProcessStartResult result;
    if (!verification::process_allowed()) {
        result.error = "离线自检禁止启动外部进程。";
        return result;
    }
    if (request.executable.empty()) {
        result.error = "没有指定要启动的程序。";
        return result;
    }
    std::error_code code;
    if (!fs::exists(request.executable, code)) {
        result.error = "找不到要启动的程序：" + path_to_utf8(request.executable) + "。";
        return result;
    }

    const fs::path directory = request.working_directory.empty() ? request.executable.parent_path()
                                                                : request.working_directory;
    std::vector<std::string> arguments;
    arguments.push_back(path_to_utf8(request.executable));
    for (const std::string& argument : request.arguments) {
        arguments.push_back(argument);
    }
    std::vector<char*> argv;
    for (std::string& argument : arguments) {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = fork();
    if (pid < 0) {
        result.error = "无法启动程序：" + path_to_utf8(request.executable) + "。";
        return result;
    }
    if (pid == 0) {
        setsid();
        if (!directory.empty()) {
            (void)chdir(path_to_utf8(directory).c_str());
        }
        for (const std::pair<std::string, std::string>& item : request.environment) {
            (void)setenv(item.first.c_str(), item.second.c_str(), 1);
        }
        if (!request.output_file.empty()) {
            const int output = open(request.output_file.c_str(), O_CREAT | O_WRONLY | O_APPEND,
                                    0644);
            if (output >= 0) {
                (void)dup2(output, STDOUT_FILENO);
                (void)dup2(output, STDERR_FILENO);
                if (output > STDERR_FILENO) {
                    (void)close(output);
                }
            }
        }
        execv(path_to_utf8(request.executable).c_str(), argv.data());
        _exit(127);
    }

    const RunRecordIdentity identity = process_identity_of(static_cast<std::uint32_t>(pid));
    if (!identity.present()) {
        result.error = "启动后的进程立即退出，无法记录身份。";
        return result;
    }

    ChildProcess child;
    child.identity = identity;
    child.identity.command_line_digest =
        digest_of_command_line(build_command_line(request.executable, request.arguments));
    child.executable = request.executable;
    child.arguments = request.arguments;
    child.working_directory = directory;
    child.started = true;

    auto handle = std::make_shared<SimpleProcessHandle>();
    handle->pid = static_cast<std::uint32_t>(pid);
    handle->adopt_child(std::move(child));
    result.handle = handle;
    return result;
}

CommandResult run_process_capture(const ProcessStartRequest& request) {
    CommandResult result;
    const ProcessStartResult started = start_process(request);
    if (!started.ok()) {
        result.failure = started.error;
        return result;
    }
    result.started = true;
    if (!wait_for_exit(started.handle->child().identity, kCaptureTimeoutMs)) {
        result.timed_out = true;
        result.failure = "命令执行超时，已结束该进程。";
        started.handle->force_stop();
    }
    result.exit_code = started.handle->exit_code();
    return result;
}

#endif  // _WIN32

bool wait_for_exit(const RunRecordIdentity& identity, std::uint32_t timeout_ms) {
    if (!identity.present()) {
        return true;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (process_identity_live(identity)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kOutputPollMs));
    }
    return true;
}

}  // namespace stsync::desktop
