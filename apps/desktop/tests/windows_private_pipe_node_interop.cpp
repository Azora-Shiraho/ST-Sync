#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "runtime/windows_private_pipe.hpp"
#include <iostream>
#include <string>
using stsync::desktop::WindowsPrivatePipe;
struct Child {
    PROCESS_INFORMATION pi{};
    ~Child() {
        if (pi.hProcess) {
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); }
            CloseHandle(pi.hProcess);
        }
        if (pi.hThread) CloseHandle(pi.hThread);
    }
};
int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    const std::wstring node = argv[1], script = argv[2];
    if (node.find(L'"') != std::wstring::npos || script.find(L'"') != std::wstring::npos) return 2;
    std::string error, response;
    auto pipe = WindowsPrivatePipe::create(error);
    if (!pipe) { std::cerr << error; return 1; }
    const std::wstring address(pipe->address().begin(), pipe->address().end());
    std::wstring command = L"\"" + node + L"\" \"" + script + L"\" \"" + address + L"\"";
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); Child child;
    if (!CreateProcessW(node.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child.pi)) return 3;
    FILETIME c{}, e{}, k{}, u{};
    if (!GetProcessTimes(child.pi.hProcess, &c, &e, &k, &u)) return 4;
    const auto born = (static_cast<std::uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
    if (!pipe->accept_owned_child(child.pi.hProcess, born, 5000, error)) { std::cerr << error; return 5; }
    if (!pipe->send_line("{\"kind\":\"native-node-roundtrip\",\"job\":\"interop\"}", 5000, error) ||
        !pipe->receive_line(response, 5000, error) ||
        response != "{\"kind\":\"node-native-roundtrip\",\"current\":false,\"productionEligible\":false}") {
        std::cerr << "roundtrip " << error; return 6;
    }
    pipe->close();
    if (WaitForSingleObject(child.pi.hProcess, 5000) != WAIT_OBJECT_0) return 7;
    DWORD code = 1;
    if (!GetExitCodeProcess(child.pi.hProcess, &code) || code != 0) return 8;
    std::cout << "C++ native pipe <-> Node explicit adapter roundtrip and disconnect passed\n";
}
