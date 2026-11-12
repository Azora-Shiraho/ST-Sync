#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "runtime/windows_private_pipe.hpp"
#include <iostream>
#include <string>
#include <thread>
#include <vector>
using stsync::desktop::WindowsPrivatePipe;
namespace {
int checks = 0;
void check(bool value, const char* what) {
    if (!value) { std::cerr << "FAIL " << what << '\n'; ExitProcess(1); }
    ++checks;
}
std::uint64_t born(HANDLE handle) {
    FILETIME c{}, e{}, k{}, u{};
    check(GetProcessTimes(handle, &c, &e, &k, &u) != 0, "creation-time");
    return (static_cast<std::uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
}
struct Child {
    PROCESS_INFORMATION pi{};
    Child(const std::wstring& exe, const std::string& address) {
        std::wstring cmd = L"\"" + exe + L"\" --client \"" + std::wstring(address.begin(), address.end()) + L"\"";
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        check(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &startup, &pi) != 0, "child-start");
        CloseHandle(pi.hThread);
    }
    ~Child() { TerminateProcess(pi.hProcess, 0); WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hProcess); }
};
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 3 && std::wstring(argv[1]) == L"--client") {
        HANDLE pipe = CreateFileW(argv[2], GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) return 2;
        char data[4096]; DWORD count = 0, written = 0;
        while (ReadFile(pipe, data, sizeof(data), &count, nullptr) && count) {
            if (!WriteFile(pipe, data, count, &written, nullptr) || written != count) break;
        }
        CloseHandle(pipe); return 0;
    }
    wchar_t executable[32768]{};
    check(GetModuleFileNameW(nullptr, executable, 32768) != 0, "exe-path");
    std::string error, response;
    {
        auto pipe = WindowsPrivatePipe::create(error);
        check(pipe != nullptr, "create-private-pipe");
        const std::wstring name(pipe->address().begin(), pipe->address().end());
        HANDLE collision = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, nullptr);
        check(collision == INVALID_HANDLE_VALUE, "single-instance-collision");
        Child child(executable, pipe->address());
        check(pipe->accept_owned_child(child.pi.hProcess, born(child.pi.hProcess), 5000, error), "accept-owned-child");
        check(pipe->send_line("{\"kind\":\"probe\"}", 5000, error), "send-json-frame");
        check(pipe->receive_line(response, 5000, error) && response == "{\"kind\":\"probe\"}", "receive-echo");
        check(!pipe->send_line("bad\nframe", 5000, error), "newline-injection-terminal");
        check(!pipe->send_line("{}", 5000, error), "no-use-after-terminal");
    }
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-identity-case");
        Child child(executable, pipe->address());
        check(!pipe->accept_owned_child(child.pi.hProcess, born(child.pi.hProcess) + 1, 5000, error), "wrong-creation-rejected");
    }
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-pid-case");
        Child child(executable, pipe->address());
        // A valid live process handle and creation time are insufficient when
        // the connecting process is a different child.
        check(!pipe->accept_owned_child(GetCurrentProcess(), born(GetCurrentProcess()), 5000, error), "wrong-peer-pid-rejected");
    }
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-timeout-case");
        check(!pipe->accept_owned_child(GetCurrentProcess(), born(GetCurrentProcess()), 10, error), "connect-timeout-drained");
        check(!pipe->accept_owned_child(GetCurrentProcess(), born(GetCurrentProcess()), 10, error), "connect-one-shot");
    }
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-read-timeout");
        Child child(executable, pipe->address());
        check(pipe->accept_owned_child(child.pi.hProcess, born(child.pi.hProcess), 5000, error), "accept-read-timeout");
        check(!pipe->receive_line(response, 10, error) && response.empty(), "read-timeout-drained");
    }
    std::cout << checks << " Windows native pipe checks passed\n";
}
