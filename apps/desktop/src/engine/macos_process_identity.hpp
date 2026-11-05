#pragma once

#include <cstdint>

namespace stsync::desktop {

// Native evidence is reduced without OS calls so every failure boundary can be
// tested on all hosts. An unknown query never establishes process exit.
enum class MacosProcessState { kUnknown, kStarting, kRunning, kSleeping, kStopped, kZombie };
struct MacosProcessEvidence {
    bool complete_snapshot{false};
    bool absence_confirmed{false};
    std::uint32_t pid{0};
    std::uint64_t start_seconds{0};
    std::uint64_t start_microseconds{0};
    MacosProcessState state{MacosProcessState::kUnknown};
};

enum class MacosObservationKind { kUnknown, kAlive, kExited };
struct MacosProcessObservation {
    MacosObservationKind kind{MacosObservationKind::kUnknown};
    std::uint64_t creation_time_ticks{0};
};

enum class MacosQueryClass { kUnknown, kSnapshot, kNeedsAbsenceCheck };
MacosQueryClass classify_macos_query_result(int returned_bytes, int expected_bytes, int query_error);
bool macos_absence_confirmed(int existence_result, int existence_error);

MacosProcessObservation reduce_macos_process_evidence(std::uint32_t requested_pid,
                                                      const MacosProcessEvidence& evidence);
MacosProcessObservation observe_macos_process(std::uint32_t pid);

}  // namespace stsync::desktop
