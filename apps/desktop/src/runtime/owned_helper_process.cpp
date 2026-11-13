#include "runtime/owned_helper_process.hpp"
#include "runtime/helper_capture_channel.hpp"
#include <algorithm>
#include <limits>
#include <thread>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
namespace stsync::desktop {
bool helper_valid_binding(const std::string& value) noexcept {
    return value.size() == 64 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}
bool helper_parse_unsigned(const std::wstring& value, unsigned long long& result) noexcept {
    result = 0;
    if (value.empty() || value.size() > 20 || (value.size() > 1 && value.front() == L'0')) return false;
    for (auto c : value) {
        if (c < L'0' || c > L'9') return false;
        const auto digit = static_cast<unsigned>(c - L'0');
        if (result > (std::numeric_limits<unsigned long long>::max() - digit) / 10) return false;
        result = result * 10 + digit;
    }
    return true;
}
struct OwnedHelperProcess::Impl {
    State state = State::NotStarted;
    std::unique_ptr<HelperCaptureChannel> channel;
    std::function<bool()> current;
    std::chrono::steady_clock::time_point deadline;
    const std::thread::id owner = std::this_thread::get_id();
#ifdef _WIN32
    HANDLE process = nullptr;
    ~Impl() { if (process) CloseHandle(process); }
#endif
    bool live_policy() noexcept {
        if (std::this_thread::get_id() != owner || state != State::Running ||
            std::chrono::steady_clock::now() >= deadline) return false;
        try { return current && current(); } catch (...) { return false; }
    }
};
OwnedHelperProcess::OwnedHelperProcess(std::unique_ptr<Impl> p) : impl_(std::move(p)) {}
OwnedHelperProcess::~OwnedHelperProcess() {
    cancel();
    // Do not kill an unknown worker. This diagnostic never owns VSS/resources.
    // A future resource mode must retain the actual held-job custodian as well;
    // it cannot reuse this diagnostic destructor as drain evidence.
}
#ifdef _WIN32
namespace {
std::uint64_t born(HANDLE h) {
    FILETIME c{}, e{}, k{}, u{};
    return GetProcessTimes(h, &c, &e, &k, &u) ?
        (static_cast<std::uint64_t>(c.dwHighDateTime) << 32) | c.dwLowDateTime : 0;
}
}
#endif
std::unique_ptr<OwnedHelperProcess> OwnedHelperProcess::start(const Options& o,
        std::function<bool()> current, std::string& error) {
    error.clear();
    if (!o.diagnostic_transport_enabled) { error = "helper disabled"; return {}; }
    const auto now = std::chrono::steady_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(o.deadline - now).count();
    if (!helper_valid_binding(o.binding) || ms <= 0 || ms > 30000 || !current ||
        !o.executable.is_absolute()) { error = "invalid helper request"; return {}; }
    try { if (!current()) { error = "holder revoked"; return {}; } }
    catch (...) { error = "holder check failed"; return {}; }
#ifndef _WIN32
    error = "Windows helper unavailable"; return {};
#else
    const auto boot_expiry = GetTickCount64() + static_cast<ULONGLONG>(ms);
    auto p = std::make_unique<Impl>();
    p->current = std::move(current); p->deadline = o.deadline;
    auto pipe = WindowsPrivatePipe::create(error);
    if (!pipe) return {};
    const auto exe = o.executable.wstring();
    // Explicit lpApplicationName, no shell/PATH resolution and no inherited handles.
    if (exe.find(L'"') != std::wstring::npos) { error = "invalid executable"; return {}; }
    const auto ticks = born(GetCurrentProcess());
    if (!ticks) { error = "parent identity unavailable"; return {}; }
    const auto address = pipe->address();
    std::wstring cmd = L"\"" + exe + L"\" --transport-diagnostic " +
        std::wstring(address.begin(), address.end()) + L" " + std::to_wstring(GetCurrentProcessId()) +
        L" " + std::to_wstring(ticks) + L" " + std::to_wstring(boot_expiry) +
        L" " + std::wstring(o.binding.begin(), o.binding.end());
    STARTUPINFOW si{}; si.cb = sizeof(si); PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
            nullptr, o.executable.parent_path().c_str(), &si, &pi)) {
        error = "helper CreateProcess failed: " + std::to_string(GetLastError()); return {};
    }
    p->process = pi.hProcess; CloseHandle(pi.hThread);
    p->state = State::Running;
    auto result = std::unique_ptr<OwnedHelperProcess>(new OwnedHelperProcess(std::move(p)));
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(o.deadline - std::chrono::steady_clock::now()).count();
    const auto child_born = born(pi.hProcess);
    if (!child_born || remaining <= 0 || !result->impl_->live_policy() ||
        !pipe->accept_owned_child(pi.hProcess, child_born, static_cast<std::uint32_t>(std::min<std::int64_t>(remaining, 30000)), error)) {
        pipe->close(); result->cancel();
        if (error.empty()) error = "helper startup revoked";
        // Return custody even on partial launch; caller must poll, not retry.
        return result;
    }
    result->impl_->channel = std::make_unique<HelperCaptureChannel>(std::move(pipe),
        HelperCaptureChannel::Side::Controller, o.binding, o.deadline);
    return result;
#endif
}
bool OwnedHelperProcess::serve_check() {
    if (!impl_->live_policy() || !impl_->channel) { cancel(); return false; }
    if (!impl_->channel->serve_check([this] { return impl_->live_policy(); })) { cancel(); return false; }
    return true;
}
void OwnedHelperProcess::cancel() noexcept {
    if (impl_->state == State::Running) impl_->state = State::RevokedUnknown;
    if (impl_->channel) impl_->channel->revoke();
}
OwnedHelperProcess::State OwnedHelperProcess::poll() noexcept {
#ifdef _WIN32
    if (impl_->process) {
        const auto wait = WaitForSingleObject(impl_->process, 0);
        if (wait == WAIT_OBJECT_0) { cancel(); impl_->state = State::ExitedUnqualified; }
        else if (wait != WAIT_TIMEOUT) cancel();
    }
#endif
    if (impl_->state == State::Running && !impl_->live_policy()) cancel();
    return impl_->state;
}
}
