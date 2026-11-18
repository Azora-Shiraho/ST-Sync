#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include "helper_capture_channel.hpp"
namespace stsync::desktop::detail { class VssIntentAdmission; }
namespace stsync::desktop {
// Authenticated owned-child transport and duplicated recovery-lock custody.
// Capture accepts only a held lifecycle and never grants publication authority.
// Owning worker thread only, one-shot; no restart, force-kill or PID reopen.
class HelperLifecycleCustody;
class PreparedOwnedHelper final {
public:
    ~PreparedOwnedHelper();
    PreparedOwnedHelper(const PreparedOwnedHelper&) = delete;
    PreparedOwnedHelper& operator=(const PreparedOwnedHelper&) = delete;
private:
    friend class OwnedHelperProcess;
    struct Impl;
    explicit PreparedOwnedHelper(std::unique_ptr<Impl>);
    std::unique_ptr<Impl> impl_;
};
class OwnedHelperProcess final {
public:
    // Read-only admission check; never adjusts privileges or launches UAC.
    static bool capture_permissions_available(std::string& error);
    // Launch only the fixed sibling via UAC before acquiring any source hold.
    // Preparation conveys no source paths, recovery handles or capture grant.
    static std::shared_ptr<PreparedOwnedHelper> prepare_elevated_capture(std::string& error);
    enum class State { Disabled, NotStarted, Running, RevokedUnknown, ExitedUnqualified };
    struct Options {
        bool diagnostic_transport_enabled = false;
        bool diagnostic_recovery_enabled = false;
        bool capture_tree_enabled = false;
        std::filesystem::path executable;
        std::string binding;
        std::chrono::steady_clock::time_point deadline;
        std::shared_ptr<PreparedOwnedHelper> prepared;
    };
    static std::unique_ptr<OwnedHelperProcess> start(const Options&,
        std::function<bool()> current, std::string& error);
    static std::unique_ptr<OwnedHelperProcess> start_recovery_diagnostic(const Options&,
        std::shared_ptr<detail::VssIntentAdmission>, std::function<bool()> current, std::string& error);
    // Uses the exact held-task custody prepared before launch, not a caller guard.
    static std::unique_ptr<OwnedHelperProcess> start_held_recovery_diagnostic(const Options&,
        std::shared_ptr<HelperLifecycleCustody>, std::function<bool()> current, std::string& error);
    static std::unique_ptr<OwnedHelperProcess> start_held_capture(const Options&,
        std::shared_ptr<HelperLifecycleCustody>, const CaptureJob&,
        const snapshot::SourceDirectoryIdentity&, std::function<bool()> current, std::string& error);
    // Actual authenticated capture job and one-block-at-a-time resource import.
    // Success also requires observed exit code zero from this owned child.
    bool pump_captured_tree(const std::function<bool(std::string_view)>& accept,
        const std::function<bool(std::string_view)>& snapshot_point = {}, std::string* error = nullptr);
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
