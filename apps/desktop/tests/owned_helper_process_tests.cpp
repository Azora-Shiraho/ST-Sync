#include "runtime/owned_helper_process.hpp"
#include <cassert>
#include <iostream>
#include <stdexcept>
using namespace stsync::desktop;
int main() {
    unsigned long long n{}; int count = 0;
    for (const auto* value : {L"", L"01", L"+1", L"-1", L" 1", L"1 ", L"1x", L"18446744073709551616"}) {
        assert(!helper_parse_unsigned(value, n)); ++count;
    }
    assert(helper_parse_unsigned(L"18446744073709551615", n) && n == ~0ULL); ++count;
    assert(helper_parse_unsigned(L"0", n) && n == 0); ++count;
    assert(helper_valid_binding(std::string(64, 'a'))); ++count;
    for (const auto& s : {std::string(), std::string(63, 'a'), std::string(64, 'A'), std::string(64, 'g')}) {
        assert(!helper_valid_binding(s)); ++count;
    }
    OwnedHelperProcess::Options o; std::string error; int calls = 0;
    assert(!OwnedHelperProcess::start(o, [&] { ++calls; return true; }, error) && calls == 0); ++count;
    o.diagnostic_transport_enabled = true; o.executable = "/not-executed/helper.exe";
    o.binding = std::string(64, 'a'); o.deadline = std::chrono::steady_clock::now();
    assert(!OwnedHelperProcess::start(o, [&] { ++calls; return true; }, error) && calls == 0); ++count;
    o.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    assert(!OwnedHelperProcess::start(o, [&] { ++calls; return true; }, error) && calls == 0); ++count;
    o.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    assert(!OwnedHelperProcess::start(o, [] { return false; }, error)); ++count;
    assert(!OwnedHelperProcess::start(o, []()->bool { throw std::runtime_error("deny"); }, error)); ++count;
#ifndef _WIN32
    assert(!OwnedHelperProcess::start(o, [] { return true; }, error) && error == "Windows helper unavailable"); ++count;
#endif
    o.diagnostic_recovery_enabled=false;
    assert(!OwnedHelperProcess::start_recovery_diagnostic(o,{},[]{return true;},error));++count;
    o.diagnostic_recovery_enabled=true;
    assert(!OwnedHelperProcess::start_recovery_diagnostic(o,{},[]{return true;},error));++count;
    assert(!OwnedHelperProcess::start_held_recovery_diagnostic(o,{},[]{return true;},error));++count;
    std::cout << count << " helper lifecycle admission checks passed\n";
}
