// Transport/custody diagnostic executable. Deliberately has NO VSS command, source path,
// output directory, snapshot ID, journal or publication mode.
#include "runtime/owned_helper_process.hpp"
#include "runtime/helper_capture_channel.hpp"
#include <limits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
int wmain(int argc, wchar_t** argv) {
    using namespace stsync::desktop;
    if(argc!=7)return 64;
    const bool recovery=std::wstring(argv[1])==L"--recovery-diagnostic";
    if(!recovery&&std::wstring(argv[1])!=L"--transport-diagnostic")return 64;
    unsigned long long pid{}, born{}, expiry{};
    if (!helper_parse_unsigned(argv[3], pid) || pid == 0 || pid > std::numeric_limits<std::uint32_t>::max() ||
        !helper_parse_unsigned(argv[4], born) || born == 0 || !helper_parse_unsigned(argv[5], expiry)) return 64;
    const auto now = GetTickCount64();
    if (expiry <= now || expiry - now > 30000) return 65;
    std::string address, binding;
    for (const auto c : std::wstring(argv[2])) { if (c > 127) return 64; address += static_cast<char>(c); }
    for (const auto c : std::wstring(argv[6])) { if (c > 127) return 64; binding += static_cast<char>(c); }
    if (!helper_valid_binding(binding)) return 64;
    // Establish local monotonic cutoff BEFORE connect; never renew after I/O.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(expiry - now);
    std::string error;
    auto pipe = WindowsPrivatePipe::connect_parent(address, static_cast<std::uint32_t>(pid), born, error);
    if (!pipe) return 66;
    HelperCaptureChannel channel(std::move(pipe), HelperCaptureChannel::Side::Helper, binding, deadline);
    std::unique_ptr<ReceivedRecoveryCustody> custody;
    if(recovery){custody=channel.request_recovery_custody();if(!custody||!custody->current())return 70;}
    // One request, then await revocation/deadline. No completion receipt exists.
    if (!channel.check()||(custody&&!custody->current())) return 67;
    return channel.check() ? 68 : 0;
}
#else
int main() { return 69; }
#endif
