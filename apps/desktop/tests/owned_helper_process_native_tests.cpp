#include "runtime/owned_helper_process.hpp"
#include <iostream>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    using namespace stsync::desktop;
    if (argc != 2) return 64;
    int checks = 0;
    const auto check = [&](bool value) { if (!value) throw std::runtime_error("native lifecycle check failed"); ++checks; };
    for (const bool revoke : {false, true}) {
        OwnedHelperProcess::Options o;
        o.diagnostic_transport_enabled = true; o.executable = argv[1];
        o.binding = std::string(64, 'a');
        o.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool current = true; std::string error;
        auto helper = OwnedHelperProcess::start(o, [&] { return current; }, error);
        check(helper && error.empty()); check(helper->poll() == OwnedHelperProcess::State::Running);
        check(!helper->cleanup_confirmed());
        if (revoke) { current = false; check(!helper->serve_check()); }
        else { check(helper->serve_check()); helper->cancel(); }
        check(!helper->serve_check());
        const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(6);
        while (helper->poll() != OwnedHelperProcess::State::ExitedUnqualified && std::chrono::steady_clock::now() < limit)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        check(helper->poll() == OwnedHelperProcess::State::ExitedUnqualified);
        check(!helper->cleanup_confirmed());
    }
    std::cout << checks << " owned helper native lifecycle checks passed\n";
}
#else
int main() { return 69; }
#endif
