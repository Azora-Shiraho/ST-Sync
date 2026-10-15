#pragma once

// Local run verification: the DG2 check against a real tavern directory.
//
// It runs the real chain end to end on one instance and writes a report: the
// directory is detected by content, the profile is stored and read back, a
// foreign process on the port is reported instead of being taken over, the
// instance is started through the process layer, the service is probed, it is
// stopped after the recorded identity is verified, and the stored run intent
// decides what the next session does.
//
// The check never writes to the instance directory: the user data directory of
// the run is passed to the entry as a separate argument, so a verification of an
// installation the user already has leaves that installation untouched.

#include <QString>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

namespace stsync::desktop {

class MainWindow;

struct RunVerificationOptions {
    std::filesystem::path instance_directory;  // the real tavern directory
    std::filesystem::path data_directory;      // user data the run may write to
    std::filesystem::path profile_file;        // profile used during the check
    // Combined output of the started instance, which makes a start that never
    // answers diagnosable. Empty means the output is not kept.
    std::filesystem::path instance_log_file;
    std::uint16_t port{0};                     // 0 selects a free port
    // How long the service may take to answer. A tavern on a fresh data
    // directory seeds its content and compiles the frontend first, which takes
    // noticeably longer than a warm start.
    std::uint32_t service_timeout_ms{30000};
    // Also verifies that a foreign process on the port is reported instead of
    // being taken over or ended.
    bool check_foreign_port_holder{true};
};

struct RunVerificationReport {
    std::vector<QString> lines;
    int passed{0};
    int failed{0};
    // True when every required item passed.
    bool ok() const { return failed == 0; }
    QString toText() const;
};

// Runs the verification. `window` supplies the profile store, the runner and the
// task controller, so the check exercises the same objects the interface uses.
RunVerificationReport runRunVerification(MainWindow& window,
                                         const RunVerificationOptions& options);

// First free port at or above `from`, so a check never fights the user's own
// service for a port.
std::uint16_t find_free_port(std::uint16_t from, std::uint16_t to);

}  // namespace stsync::desktop
