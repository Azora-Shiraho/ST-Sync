#pragma once

// Controlled process launching for install tools and the tavern service.
//
// Everything that starts a program goes through this module: the command line is
// built from separate arguments (never a shell line), the working directory and
// environment are explicit, output is size bounded, and the started process
// carries a verifiable identity (identifier plus creation time). Own child
// processes only belong to this program while the stored identity still matches,
// which is what lets a stop request refuse to kill an unrelated process that
// reused an identifier.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "engine/run_state.hpp"
#include "engine/toolchain.hpp"

namespace stsync::desktop {

// Identity of a running child, used to record the receipt.
struct ChildProcess {
    RunRecordIdentity identity;
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::filesystem::path working_directory;
    bool started{false};
};

// A launched process: keeps the platform handle while the child lives.
class ProcessHandle {
public:
    virtual ~ProcessHandle() = default;

    const ChildProcess& child() const { return m_child; }

    // True while the process runs. Re-checks the stored identity instead of
    // trusting a cached state, so a reused identifier cannot look alive.
    virtual bool is_running() = 0;
    // Exit code; only meaningful after is_running() returned false.
    virtual int exit_code() const = 0;
    // Asks the process to stop: closes its main window on Windows and waits.
    virtual bool request_stop(std::uint32_t timeout_ms) = 0;
    // Terminates the process and, on Windows, the process tree it created.
    virtual bool force_stop() = 0;

    // Diagnostic private transport only. Never an application-state receipt.
    virtual bool has_private_channel() const { return false; }
    virtual bool private_send(const std::string&, std::uint32_t, std::string& error) {
        error = "当前进程没有私有命令通道。"; return false;
    }
    virtual bool private_receive(std::string&, std::uint32_t, std::string& error) {
        error = "当前进程没有私有命令通道。"; return false;
    }
    virtual void close_private_channel() {}

    // Wait for an already-started command. An unconfirmed exit leaves code -1;
    // a stop request alone is not proof of exit or process-tree cleanup.
    CommandResult wait_for_completion(std::uint32_t timeout_ms);

protected:
    ChildProcess m_child;
};

struct ProcessStartRequest {
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::filesystem::path working_directory;
    std::vector<std::pair<std::string, std::string>> environment;
    bool detached_console{false};  // a new console is not created; output is captured instead
    std::filesystem::path output_file;  // optional combined log file of the child
    std::uint16_t port{0};              // recorded with the receipt only
    // Bounds used when this request runs to completion: a timeout of zero means
    // the default, and the output limit keeps a chatty tool from filling memory.
    std::uint32_t timeout_ms{30000};
    std::size_t max_output_bytes{65536};
    bool private_windows_channel{false}; // explicit isolated candidate opt-in only
};

struct ProcessStartResult {
    std::shared_ptr<ProcessHandle> handle;
    std::string error;  // Simplified Chinese when the process did not start
    bool ok() const { return handle != nullptr && error.empty(); }
};

// Starts one process with an identity the caller can record.
ProcessStartResult start_process(const ProcessStartRequest& request);

// Command line used for one start request, in the form the operating system
// receives it. Kept separate so the receipt digest covers exactly what ran.
std::string build_command_line(const std::filesystem::path& executable,
                              const std::vector<std::string>& arguments);

// Runs a command to completion with output capture; used for version probes and
// for tool invocations that must not become a managed instance.
CommandResult run_process_capture(const ProcessStartRequest& request);

// Waits until the process behind one identity is gone.
bool wait_for_exit(const RunRecordIdentity& identity, std::uint32_t timeout_ms);

}  // namespace stsync::desktop

