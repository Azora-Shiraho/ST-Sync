#include "engine/toolchain.hpp"
#include "runtime/verification_policy.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cctype>
#include <sstream>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

#if defined(_WIN32)

std::string wide_to_utf8(const std::wstring& text) {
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

std::wstring utf8_to_wide(const std::string& text) {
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

#endif  // _WIN32

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        lines.push_back(line);
    }
    return lines;
}

#if defined(_WIN32)

// Quotes one argument the way CommandLineToArgvW parses it back.
std::wstring quote_argument(const std::string& argument) {
    const std::wstring wide = utf8_to_wide(argument);
    if (!wide.empty() && wide.find_first_of(L" \t\"") == std::wstring::npos) {
        return wide;
    }
    std::wstring quoted = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t character : wide) {
        if (character == L'\\') {
            ++backslashes;
            continue;
        }
        if (character == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
            continue;
        }
        quoted.append(backslashes, L'\\');
        backslashes = 0;
        quoted.push_back(character);
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

std::string last_error_text() {
    const DWORD code = GetLastError();
    if (code == 0) {
        return {};
    }
    LPWSTR buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<LPWSTR>(&buffer),
        0, nullptr);
    std::string text;
    if (length != 0 && buffer != nullptr) {
        std::wstring wide(buffer, length);
        while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n' || wide.back() == L' ')) {
            wide.pop_back();
        }
        text = wide_to_utf8(wide);
    }
    if (buffer != nullptr) {
        LocalFree(buffer);
    }
    if (text.empty()) {
        text = "错误码 " + std::to_string(code);
    }
    return text;
}

class EnvironmentBlock {
public:
    EnvironmentBlock() {
        LPWCH current = GetEnvironmentStringsW();
        if (current == nullptr) {
            return;
        }
        for (LPWCH item = current; *item != L'\0';) {
            const std::wstring entry(item);
            item += entry.size() + 1;
            const std::size_t equals = entry.find(L'=');
            if (equals == std::wstring::npos) {
                continue;
            }
            if (equals == 0) {
                // A drive letter entry such as "=C:" must be kept as it is.
                block_.append(entry);
                block_.push_back(L'\0');
                continue;
            }
            const std::wstring name = entry.substr(0, equals);
            if (block_.find(name + L'=') == std::wstring::npos) {
                entries_.emplace_back(name, entry);
            }
        }
        FreeEnvironmentStringsW(current);
    }

    void set(const std::string& name, const std::string& value) {
        const std::wstring wide_name = utf8_to_wide(name);
        const std::wstring entry = wide_name + L'=' + utf8_to_wide(value);
        for (auto& item : entries_) {
            if (_wcsicmp(item.first.c_str(), wide_name.c_str()) == 0) {
                item.second = entry;
                return;
            }
        }
        entries_.emplace_back(wide_name, entry);
    }

    std::vector<wchar_t> build() const {
        std::vector<wchar_t> block;
        for (const auto& item : entries_) {
            block.insert(block.end(), item.second.begin(), item.second.end());
            block.push_back(L'\0');
        }
        block.push_back(L'\0');
        return block;
    }

private:
    std::wstring block_;  // retained for entries without a name
    std::vector<std::pair<std::wstring, std::wstring>> entries_;
};

#endif  // _WIN32

}  // namespace

const char* to_string(ToolKind kind) {
    switch (kind) {
        case ToolKind::kGit:
            return "git";
        case ToolKind::kNode:
            return "node";
        case ToolKind::kNpm:
            return "npm";
        case ToolKind::kCustom:
            return "custom";
    }
    return "unknown";
}

std::optional<ToolKind> parse_tool_kind(std::string_view text) {
    if (text == "git") {
        return ToolKind::kGit;
    }
    if (text == "node") {
        return ToolKind::kNode;
    }
    if (text == "npm") {
        return ToolKind::kNpm;
    }
    if (text == "custom") {
        return ToolKind::kCustom;
    }
    return std::nullopt;
}

const char* to_string(ToolOrigin origin) {
    switch (origin) {
        case ToolOrigin::kExplicit:
            return "explicit";
        case ToolOrigin::kBundled:
            return "bundled";
        case ToolOrigin::kSystemPath:
            return "system_path";
        case ToolOrigin::kKnownLocation:
            return "known_location";
    }
    return "unknown";
}

std::filesystem::path path_from_utf8(const std::string& text) {
#if defined(_WIN32)
    return fs::path(utf8_to_wide(text));
#else
    return fs::path(text);
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
#if defined(_WIN32)
    return wide_to_utf8(path.wstring());
#else
    return path.string();
#endif
}

std::vector<std::string> default_file_names(ToolKind kind) {
#if defined(_WIN32)
    switch (kind) {
        case ToolKind::kGit:
            return {"git.exe", "git.cmd"};
        case ToolKind::kNode:
            return {"node.exe"};
        case ToolKind::kNpm:
            // A script path is only a locator for adjacent npm-cli.js. Resolve
            // it through Node before execution; never hand it to CreateProcess.
            return {"npm.cmd", "npm.exe", "npm"};
        case ToolKind::kCustom:
            return {};
    }
#else
    switch (kind) {
        case ToolKind::kGit:
            return {"git"};
        case ToolKind::kNode:
            return {"node"};
        case ToolKind::kNpm:
            return {"npm"};
        case ToolKind::kCustom:
            return {};
    }
#endif
    return {};
}

std::filesystem::path managed_tool_root() {
#if defined(_WIN32)
    wchar_t local[32768]{};
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", local, 32768);
    if (length == 0 || length >= 32768) return {};
    return fs::path(local) / "ST-Sync" / "components";
#else
    return {};
#endif
}

std::vector<std::filesystem::path> default_known_locations(ToolKind kind) {
    std::vector<fs::path> locations;
#if defined(_WIN32)
    const wchar_t* program_files = _wgetenv(L"ProgramFiles");
    const wchar_t* program_files_x86 = _wgetenv(L"ProgramFiles(x86)");
    const wchar_t* local_app_data = _wgetenv(L"LOCALAPPDATA");
    const wchar_t* app_data = _wgetenv(L"APPDATA");

    if (program_files != nullptr) {
        if (kind == ToolKind::kNode || kind == ToolKind::kNpm) {
            locations.emplace_back(fs::path(program_files) / "nodejs");
        }
        if (kind == ToolKind::kGit) {
            locations.emplace_back(fs::path(program_files) / "Git" / "cmd");
            locations.emplace_back(fs::path(program_files) / "Git" / "bin");
        }
    }
    if (program_files_x86 != nullptr && kind == ToolKind::kGit) {
        locations.emplace_back(fs::path(program_files_x86) / "Git" / "cmd");
    }
    if (local_app_data != nullptr && kind == ToolKind::kNpm) {
        locations.emplace_back(fs::path(local_app_data) / "Programs" / "nodejs");
    }
    if (app_data != nullptr) {
        if (kind == ToolKind::kNpm) {
            locations.emplace_back(fs::path(app_data) / "npm");
        } else if (kind == ToolKind::kGit) {
            locations.emplace_back(fs::path(app_data) / "npm");
        }
    }
    const auto managed = managed_tool_root();
    if (!managed.empty()) {
        if (kind == ToolKind::kGit) locations.push_back(managed / "git-2.56.0.4" / "cmd");
        if (kind == ToolKind::kNode || kind == ToolKind::kNpm)
            locations.push_back(managed / "node-24.22.1" / "node-v24.22.1-win-x64");
    }
#else
    (void)kind;
    locations.emplace_back("/usr/local/bin");
    locations.emplace_back("/usr/bin");
    locations.emplace_back("/opt/homebrew/bin");
#endif
    return locations;
}

CommandResult run_command_capture(const Command& command) {
    CommandResult result;
    if (!verification::process_allowed()) {
        result.failure = "离线自检禁止启动外部命令。";
        return result;
    }
    if (command.executable.empty()) {
        result.failure = "未指定要运行的程序。";
        return result;
    }
    std::error_code directory_error;
    if (!command.working_directory.empty() &&
        !fs::is_directory(command.working_directory, directory_error)) {
        result.failure = "工作目录不存在或无法访问：" + path_to_utf8(command.working_directory) + "。";
        return result;
    }

#if defined(_WIN32)
    std::string extension = path_to_utf8(command.executable.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".cmd" || extension == ".bat" || extension == ".ps1") {
        result.failure = "不能直接启动脚本；请使用完整的 Node.js/npm 安装，不会自动启用命令解释器。";
        return result;
    }
    // The executable path is stored as UTF-8; path::string() would return the
    // active code page and turn a Chinese or emoji directory into bytes that no
    // longer decode as UTF-8.
    std::wstring command_line = quote_argument(path_to_utf8(command.executable));
    for (const std::string& argument : command.arguments) {
        command_line.push_back(L' ');
        command_line += quote_argument(argument);
    }

    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;

    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &security, 0)) {
        result.failure = "无法创建输出管道：" + last_error_text() + "。";
        return result;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION job_limits{};
    job_limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job == nullptr || !SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                                   &job_limits, sizeof(job_limits))) {
        if (job != nullptr) CloseHandle(job);
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        result.failure = "无法建立命令进程树保护。";
        return result;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = write_pipe;
    startup.hStdError = write_pipe;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION process{};
    EnvironmentBlock environment;
    for (const auto& item : command.environment) {
        environment.set(item.first, item.second);
    }
    std::vector<wchar_t> block = environment.build();

    std::wstring working_directory;
    if (!command.working_directory.empty()) {
        working_directory = command.working_directory.wstring();
    }

    const BOOL started = CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
                                        block.empty() ? nullptr : block.data(),
                                        working_directory.empty() ? nullptr : working_directory.c_str(),
                                        &startup, &process);
    CloseHandle(write_pipe);
    if (!started) {
        CloseHandle(job);
        CloseHandle(read_pipe);
        result.failure = "无法启动程序：" + path_to_utf8(command.executable) + "（" +
                         last_error_text() + "）。";
        return result;
    }
    if (!AssignProcessToJobObject(job, process.hProcess) ||
        ResumeThread(process.hThread) == static_cast<DWORD>(-1)) {
        TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        CloseHandle(job);
        CloseHandle(read_pipe);
        result.failure = "无法启动受控命令进程树。";
        return result;
    }
    result.started = true;

    const ULONGLONG deadline = GetTickCount64() + command.timeout_ms;
    std::string output;
    std::array<char, 4096> buffer{};
    while (true) {
        DWORD available = 0;
        while (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
            DWORD read = 0;
            const DWORD request = available < buffer.size() ? available
                                                            : static_cast<DWORD>(buffer.size());
            if (!ReadFile(read_pipe, buffer.data(), request, &read, nullptr) || read == 0) {
                break;
            }
            if (output.size() < command.max_output_bytes) {
                output.append(buffer.data(), read);
            }
        }

        const DWORD wait = WaitForSingleObject(process.hProcess, 20);
        if (wait == WAIT_OBJECT_0) {
            // Descendants or unrelated inherited handles can outlive the root.
            // Drain only bytes already queued; never block waiting for EOF.
            DWORD read = 0;
            DWORD queued = 0;
            while (PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &queued, nullptr) && queued > 0 &&
                   ReadFile(read_pipe, buffer.data(),
                            queued < buffer.size() ? queued : static_cast<DWORD>(buffer.size()),
                            &read, nullptr) &&
                   read > 0) {
                if (output.size() < command.max_output_bytes) {
                    output.append(buffer.data(), read);
                }
                read = 0;
            }
            break;
        }
        if (GetTickCount64() >= deadline) {
            result.timed_out = true;
            TerminateJobObject(job, 1);
            WaitForSingleObject(process.hProcess, 2000);
            break;
        }
        if (command.cancelled && command.cancelled()) {
            // Cancel only the process tree created for this command.
            result.cancelled = true;
            result.failure = "任务已取消。";
            TerminateJobObject(job, 1);
            WaitForSingleObject(process.hProcess, 2000);
            break;
        }
    }

    DWORD exit_code = 0;
    GetExitCodeProcess(process.hProcess, &exit_code);
    result.exit_code = static_cast<int>(exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CloseHandle(job);
    CloseHandle(read_pipe);

    // The output of a tool is decoded as UTF-8. A byte order mark would end up in
    // the version string the interface shows, so it is dropped here.
    constexpr char kUtf8Bom[] = "\xEF\xBB\xBF";
    if (output.rfind(kUtf8Bom, 0) == 0) {
        output.erase(0, 3);
    }
    result.standard_output = output;
    if (result.timed_out) {
        result.failure = "命令超时：" + path_to_utf8(command.executable) + "。";
    }
    return result;
#else
    result.failure = "当前平台尚未实现命令捕获。";
    return result;
#endif
}

ToolInfo locate_tool(const ToolQuery& query) {
    ToolInfo info;
    info.kind = query.kind;

    const std::vector<std::string> names =
        query.file_names.empty() ? default_file_names(query.kind) : query.file_names;
    if (names.empty() && query.explicit_path.empty()) {
        return info;
    }

    std::error_code code;
    const auto try_file = [&info](const fs::path& candidate, ToolOrigin origin) {
        std::error_code exists_code;
        if (candidate.empty()) {
            return false;
        }
        if (!fs::is_regular_file(candidate, exists_code) || exists_code) {
            return false;
        }
        info.executable = candidate;
        info.origin = origin;
        return true;
    };

    if (!query.explicit_path.empty()) {
        if (try_file(path_from_utf8(query.explicit_path), ToolOrigin::kExplicit)) {
            return info;
        }
    }

    for (const fs::path& root : query.bundled_roots) {
        for (const std::string& name : names) {
            if (try_file(root / name, ToolOrigin::kBundled)) {
                return info;
            }
        }
    }

    std::vector<std::string> directories = query.path_directories;
    if (directories.empty()) {
#if defined(_WIN32)
        const wchar_t* wide_path = _wgetenv(L"PATH");
        const std::string utf8_path = wide_path ? wide_to_utf8(wide_path) : std::string();
        const char* path = wide_path ? utf8_path.c_str() : nullptr;
#else
        const char* path = std::getenv("PATH");
#endif
        if (path != nullptr) {
#if defined(_WIN32)
            const char separator = ';';
#else
            const char separator = ':';
#endif
            std::string current;
            for (const char character : std::string(path)) {
                if (character == separator) {
                    if (!current.empty()) {
                        directories.push_back(current);
                    }
                    current.clear();
                    continue;
                }
                current.push_back(character);
            }
            if (!current.empty()) {
                directories.push_back(current);
            }
        }
    }
    for (const std::string& directory : directories) {
        for (const std::string& name : names) {
            if (try_file(path_from_utf8(directory) / path_from_utf8(name),
                         ToolOrigin::kSystemPath)) {
                return info;
            }
        }
    }

    const std::vector<fs::path> locations =
        query.known_locations.empty() ? default_known_locations(query.kind) : query.known_locations;
    for (const fs::path& location : locations) {
        for (const std::string& name : names) {
            if (try_file(location / path_from_utf8(name), ToolOrigin::kKnownLocation)) {
                return info;
            }
        }
    }

    (void)code;
    return info;
}

NpmInvocation resolve_npm_invocation(const ToolInfo& npm, const ToolInfo& node,
                                     bool windows) {
    NpmInvocation invocation;
    if (!npm.ok()) {
        invocation.error = "未找到 npm，请安装完整的 Node.js/npm 后重试。";
        return invocation;
    }
    if (!windows) {
        invocation.executable = npm.executable;
        return invocation;
    }
    const auto native_program = [](const fs::path& path) {
        std::string extension = path_to_utf8(path.extension());
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return extension == ".exe" || extension == ".com";
    };
    std::error_code code;
    const fs::path npm_path = fs::absolute(npm.executable, code);
    if (code) {
        invocation.error = "无法解析 npm 的绝对路径，请检查安装位置与访问权限。";
        return invocation;
    }
    if (native_program(npm_path)) {
        invocation.executable = npm_path;
        return invocation;
    }
    const fs::path cli = npm_path.parent_path() / "node_modules/npm/bin/npm-cli.js";
    if (!node.ok() || !native_program(node.executable) ||
        !fs::is_regular_file(cli, code) || code) {
        invocation.error = "找到 npm 脚本，但无法安全启动：需要可用的 node.exe 和 npm 同目录下的 "
                           "node_modules/npm/bin/npm-cli.js。请修复完整的 Node.js/npm 安装或调整 PATH "
                           "指向完整安装后重试；自定义脚本和版本管理器转发脚本不会通过 cmd.exe 执行，"
                           "现有安装与用户资料不会被覆盖。";
        return invocation;
    }
    invocation.executable = fs::absolute(node.executable, code);
    if (code) {
        invocation.executable.clear();
        invocation.error = "无法解析 Node.js 的绝对路径，请检查安装位置与访问权限。";
        return invocation;
    }
    invocation.prefix_arguments.push_back(path_to_utf8(cli));
    return invocation;
}

ToolInfo probe_version(const ToolInfo& tool) {
    ToolInfo updated = tool;
    if (updated.executable.empty()) {
        updated.version_error = "尚未定位到程序，无法读取版本。";
        return updated;
    }

    Command command;
    command.executable = updated.executable;
    command.arguments = {"--version"};
#if defined(_WIN32)
    if (tool.kind == ToolKind::kNpm) {
        ToolQuery query;
        query.kind = ToolKind::kNode;
        query.bundled_roots = {tool.executable.parent_path()};
        const auto invocation = resolve_npm_invocation(tool, locate_tool(query), true);
        if (!invocation.ok()) {
            updated.version_error = invocation.error;
            return updated;
        }
        command.executable = invocation.executable;
        command.arguments.insert(command.arguments.begin(), invocation.prefix_arguments.begin(),
                                 invocation.prefix_arguments.end());
    }
#endif
    command.timeout_ms = 10000;
    const CommandResult result = run_command_capture(command);
    if (!result.ok()) {
        updated.version_error = result.failure.empty() ? "读取版本失败。" : result.failure;
        return updated;
    }
    for (const std::string& line : split_lines(result.standard_output)) {
        if (!line.empty()) {
            updated.version = line;
            break;
        }
    }
    if (updated.version.empty()) {
        updated.version_error = "程序没有返回版本信息。";
    }
    return updated;
}

std::vector<std::pair<std::string, std::string>> build_tool_environment(
    const std::string& proxy, const std::string& npm_registry, const std::string& git_mirror_prefix) {
    std::vector<std::pair<std::string, std::string>> environment;
    if (!proxy.empty()) {
        environment.emplace_back("HTTP_PROXY", proxy);
        environment.emplace_back("HTTPS_PROXY", proxy);
        environment.emplace_back("http_proxy", proxy);
        environment.emplace_back("https_proxy", proxy);
    }
    if (!npm_registry.empty()) {
        environment.emplace_back("npm_config_registry", npm_registry);
    }
    if (!git_mirror_prefix.empty()) {
        environment.emplace_back("STSYNC_GIT_MIRROR_PREFIX", git_mirror_prefix);
    }
    return environment;
}

}  // namespace stsync::desktop
