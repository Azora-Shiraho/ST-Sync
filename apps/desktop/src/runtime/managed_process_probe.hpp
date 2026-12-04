#pragma once

#include <filesystem>
#include "engine/run_state.hpp"

namespace stsync::desktop {

// Read-only observation of one PID and creation generation. Unknown is never
// evidence of exit. ProvenGone includes a different creation generation or an
// exited/zombie process. This does not describe descendants or prevent a new
// launch, and it is not a stable-handle authorization to terminate a process.
enum class ManagedProcessState { MatchingLive, ProvenGone, Unknown };

ManagedProcessState probe_managed_process(const RunRecordIdentity& identity);

struct ExternalTavernProbe {
    bool detected{false};
    std::uint32_t pid{0};
};

// Read-only scan for an external node.exe process running SillyTavern from
// `instance_directory` (excluding `exclude_pid`, ST-Sync's own managed PID).
ExternalTavernProbe probe_external_tavern_in_directory(
    const std::filesystem::path& instance_directory,
    std::uint32_t exclude_pid = 0);

} // namespace stsync::desktop
