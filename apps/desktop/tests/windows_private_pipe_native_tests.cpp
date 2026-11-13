#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "runtime/windows_private_pipe.hpp"
#include "runtime/helper_capture_channel.hpp"
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
using stsync::desktop::WindowsPrivatePipe;
using stsync::desktop::HelperCaptureChannel;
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
    Child(const std::wstring& exe, const std::string& address, const std::wstring& extra = L"") {
        std::wstring cmd = L"\"" + exe + L"\" --client \"" + std::wstring(address.begin(), address.end()) + L"\"" + extra;
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        check(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, nullptr, &startup, &pi) != 0, "child-start");
        CloseHandle(pi.hThread);
    }
    ~Child() { TerminateProcess(pi.hProcess, 0); WaitForSingleObject(pi.hProcess, 5000); CloseHandle(pi.hProcess); }
};
}
int wmain(int argc, wchar_t** argv) {
    if (argc == 6 && std::wstring(argv[1]) == L"--client") {
        const std::wstring wide(argv[2]);
        std::string address;
        address.reserve(wide.size());
        for (const wchar_t value : wide) {
            if (static_cast<std::uint32_t>(value) > 0x7fU) return 2;
            address.push_back(static_cast<char>(value));
        }
        std::string error, frame;
        const auto pid = static_cast<std::uint32_t>(std::stoul(argv[3]));
        const auto ticks = std::stoull(argv[4]);
        auto pipe = WindowsPrivatePipe::connect_parent(address, pid, ticks, error);
        if (std::wstring(argv[5]) == L"reject") return !pipe && !error.empty() ? 0 : 3;
        const std::wstring mode(argv[5]);
        if (mode == L"capture" || mode == L"capture-wrong-binding") {
            if (!pipe) return 10;
            HelperCaptureChannel channel(std::move(pipe), HelperCaptureChannel::Side::Helper,
                std::string(64, mode == L"capture" ? 'a' : 'b'),
                std::chrono::steady_clock::now() + std::chrono::seconds(5));
            if (mode == L"capture-wrong-binding")
                return !channel.check() && !channel.check() ? 0 : 11;
            const auto identity = channel.request_source_identity();
            if (!identity || identity->volume_serial != 123 || identity->file_id[0] != 42) return 14;
            if (!channel.check() || !channel.check()) return 12;
            return !channel.check() && !channel.check() ? 0 : 13;
        }
        if (!pipe || !pipe->receive_line(frame, 5000, error) ||
            !pipe->send_line(frame, 5000, error)) return 4;
        // Keep the actual client alive until the server has consumed its reply.
        if (!pipe->receive_line(frame, 5000, error) || frame != "done") return 5;
        return !pipe->receive_line(frame, 5000, error) ? 0 : 6;
    }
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
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-native-helper");
        const auto args = L" " + std::to_wstring(GetCurrentProcessId()) + L" " +
            std::to_wstring(born(GetCurrentProcess())) + L" echo";
        Child child(executable, pipe->address(), args);
        check(pipe->accept_owned_child(child.pi.hProcess, born(child.pi.hProcess), 5000, error), "mutual-owned-identities");
        check(pipe->send_line("native-helper-frame", 5000, error), "helper-native-send");
        check(pipe->receive_line(response, 5000, error) && response == "native-helper-frame", "helper-native-roundtrip");
        check(pipe->send_line("done", 5000, error), "helper-native-terminal");
        pipe->close();
        check(WaitForSingleObject(child.pi.hProcess, 5000) == WAIT_OBJECT_0, "helper-native-exited");
        DWORD exit = 99; check(GetExitCodeProcess(child.pi.hProcess, &exit) && exit == 0, "helper-native-success");
    }
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-wrong-parent-birth");
        const auto args = L" " + std::to_wstring(GetCurrentProcessId()) + L" " +
            std::to_wstring(born(GetCurrentProcess()) + 1) + L" reject";
        Child child(executable, pipe->address(), args);
        check(WaitForSingleObject(child.pi.hProcess, 5000) == WAIT_OBJECT_0, "wrong-parent-birth-exited");
        DWORD exit = 99; check(GetExitCodeProcess(child.pi.hProcess, &exit) && exit == 0, "wrong-parent-birth-rejected");
    }
    {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "create-wrong-parent-pid");
        // The expected process is alive with a correct birth, but did not create
        // this pipe. The client must verify the kernel's actual server PID too.
        Child other(executable, pipe->address());
        const auto args = L" " + std::to_wstring(other.pi.dwProcessId) + L" " +
            std::to_wstring(born(other.pi.hProcess)) + L" reject";
        // Use a different unconnected pipe: the first child already took its pipe.
        auto target = WindowsPrivatePipe::create(error); check(target != nullptr, "create-wrong-server");
        Child child(executable, target->address(), args);
        check(WaitForSingleObject(child.pi.hProcess, 5000) == WAIT_OBJECT_0, "wrong-server-exited");
        DWORD exit = 99; check(GetExitCodeProcess(child.pi.hProcess, &exit) && exit == 0, "wrong-server-pid-rejected");
    }
    for (const bool wrong_binding : {false, true}) {
        auto pipe = WindowsPrivatePipe::create(error); check(pipe != nullptr, "capture-channel-create");
        const auto args = L" " + std::to_wstring(GetCurrentProcessId()) + L" " +
            std::to_wstring(born(GetCurrentProcess())) +
            (wrong_binding ? L" capture-wrong-binding" : L" capture");
        Child child(executable, pipe->address(), args);
        check(pipe->accept_owned_child(child.pi.hProcess, born(child.pi.hProcess), 5000, error), "capture-owned-peer");
        HelperCaptureChannel channel(std::move(pipe), HelperCaptureChannel::Side::Controller,
            std::string(64, 'a'), std::chrono::steady_clock::now() + std::chrono::seconds(5));
        int checks_current = 0;
        const auto current = [&] { ++checks_current; return true; };
        if (wrong_binding) {
            check(!channel.serve_check(current), "capture-binding-mismatch");
            check(checks_current == 1, "capture-no-check-after-wrong-frame");
        } else {
            stsync::desktop::snapshot::SourceDirectoryIdentity identity;
            identity.volume_guid_root = L"\\\\?\\Volume{01234567-89ab-cdef-0123-456789abcdef}\\";
            identity.volume_serial = 123; identity.file_id[0] = 42;
            check(channel.serve_source_identity(identity, current), "capture-bound-source-identity");
            check(channel.serve_check(current), "capture-first-bound-check");
            check(channel.serve_check(current), "capture-second-bound-check");
            check(checks_current == 9, "capture-three-real-checks-per-boundary");
            // Read the third request before revoking: this proves the client
            // consumed reply two, rather than racing DisconnectNamedPipe.
            int deny_calls = 0;
            check(!channel.serve_check([&] { return ++deny_calls < 2; }), "capture-revoked-holder");
        }
        check(!channel.serve_check(current), "capture-never-revive");
        check(WaitForSingleObject(child.pi.hProcess, 5000) == WAIT_OBJECT_0, "capture-child-exited");
        DWORD exit = 99; check(GetExitCodeProcess(child.pi.hProcess, &exit) && exit == 0, "capture-child-result");
    }
    check(!WindowsPrivatePipe::connect_parent("\\\\remote\\pipe\\x", GetCurrentProcessId(), born(GetCurrentProcess()), error), "client-remote-path-rejected");
    std::cout << checks << " Windows native pipe checks passed\n";
}
