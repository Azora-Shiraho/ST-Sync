#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
namespace stsync::desktop::detail { class VssIntentAdmission; }
namespace stsync::desktop {
// Diagnostic transport and duplicated recovery-lock custody only. No source paths, VSS request, or publication API.
// Owner-thread-only, one-shot; no restart, force-kill, PID reopen or GUI scheduler.
class HelperLifecycleCustody;
class OwnedHelperProcess final {
public:
    enum class State { Disabled, NotStarted, Running, RevokedUnknown, ExitedUnqualified };
    struct Options {
        bool diagnostic_transport_enabled = false;
        bool diagnostic_recovery_enabled = false;
        std::filesystem::path executable;
        std::string binding;
        std::chrono::steady_clock::time_point deadline;
    };
    static std::unique_ptr<OwnedHelperProcess> start(const Options&,
        std::function<bool()> current, std::string& error);
    static std::unique_ptr<OwnedHelperProcess> start_recovery_diagnostic(const Options&,
        std::shared_ptr<detail::VssIntentAdmission>, std::function<bool()> current, std::string& error);
    // Uses the exact held-task custody prepared before launch, not a caller guard.
    static std::unique_ptr<OwnedHelperProcess> start_held_recovery_diagnostic(const Options&,
        std::shared_ptr<HelperLifecycleCustody>, std::function<bool()> current, std::string& error);
    // Duplicate to the actual owned child and transmit once. Not a source grant.
    bool serve_recovery_custody();
    ~OwnedHelperProcess();
    OwnedHelperProcess(const OwnedHelperProcess&) = delete;
    OwnedHelperProcess& operator=(const OwnedHelperProcess&) = delete;
    // Serve exactly one diagnostic boundary; can block until the fixed deadline.
    // Caller must NOT call on a GUI event loop. current runs on this owner thread.
    bool serve_check();
    void cancel() noexcept;
    State poll() noexcept;
    // Exit means OS process death only, NEVER snapshot cleanup/source drain.
    bool cleanup_confirmed() const noexcept { return false; }
private:
    static std::unique_ptr<OwnedHelperProcess> start_impl(const Options&,
        std::shared_ptr<detail::VssIntentAdmission>, std::function<bool()>, std::string&,
        std::shared_ptr<HelperLifecycleCustody> = {});
    struct Impl;
    explicit OwnedHelperProcess(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
// Strict canonical decimal/hex and fixed bounded duration parsing for child CLI.
// Boot ticks are from GetTickCount64 on both processes, not independently renewed.
bool helper_parse_unsigned(const std::wstring&, unsigned long long&) noexcept;
bool helper_valid_binding(const std::string&) noexcept;
}
