#pragma once

#include "engine/run_state.hpp"

namespace stsync::desktop {

// Read-only observation of one PID and creation generation. Unknown is never
// evidence of exit. ProvenGone includes a different creation generation or an
// exited/zombie process. This does not describe descendants or prevent a new
// launch, and it is not a stable-handle authorization to terminate a process.
enum class ManagedProcessState { MatchingLive, ProvenGone, Unknown };

ManagedProcessState probe_managed_process(const RunRecordIdentity& identity);

} // namespace stsync::desktop
