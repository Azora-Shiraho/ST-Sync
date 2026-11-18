#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace stsync::desktop {
// A single-use, owned-child transport. Not a source receipt or publication grant.
// One owner thread only; no operations may overlap. No peer replacement/reconnect.
class WindowsPrivatePipe final {
public:
    static std::unique_ptr<WindowsPrivatePipe> create(std::string& error);
    // Native helper endpoint. Verifies the actual named-pipe server PID and
    // the retained server process creation time; this is transport identity,
    // never a source/publication grant. No network paths or reconnects.
    static std::unique_ptr<WindowsPrivatePipe> connect_parent(const std::string& address,
        std::uint32_t parent_pid, std::uint64_t parent_creation_ticks, std::string& error,
        bool permit_handle_pull = false);
    ~WindowsPrivatePipe();
    WindowsPrivatePipe(const WindowsPrivatePipe&) = delete;
    WindowsPrivatePipe& operator=(const WindowsPrivatePipe&) = delete;
    const std::string& address() const;
    // owned_process must be the retained handle returned by CreateProcess or
    // ShellExecuteEx with SEE_MASK_NOCLOSEPROCESS, not
    // a handle reopened using an untrusted PID. This method duplicates it.
    bool accept_owned_child(void* owned_process, std::uint64_t creation_ticks,
                            std::uint32_t timeout_ms, std::string& error);
    bool send_line(std::string_view json, std::uint32_t timeout_ms, std::string& error);
    bool receive_line(std::string& json, std::uint32_t timeout_ms, std::string& error);
    // One helper-only idle wait before arm. Uses the original boot-clock
    // preparation cutoff, not a renewed capture/source-hold deadline.
    bool receive_prepared_arm(std::string& line, std::uint64_t boot_expiry, std::string& error);
    // Helper-only opt-in: copy a handle from the retained authenticated parent.
    // The returned value is locally owned; no PID reopen or remote handle close.
    std::uint64_t duplicate_peer_handle(std::uint64_t handle, std::string& error);
    void close();
private:
    struct Impl;
    explicit WindowsPrivatePipe(std::unique_ptr<Impl> impl);
    bool receive_until(std::string& line, std::uint64_t boot_expiry, std::string& error);
    std::unique_ptr<Impl> impl_;
};
}
