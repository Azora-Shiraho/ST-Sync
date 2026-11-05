#include "engine/macos_process_identity.hpp"

#include <cerrno>
#include <cstddef>
#include <limits>

#if defined(__APPLE__)
#include <libproc.h>
#include <signal.h>
#include <sys/proc.h>
#endif

namespace stsync::desktop {

MacosQueryClass classify_macos_query_result(int returned_bytes, int expected_bytes, int query_error) {
    if (expected_bytes <= 0) return MacosQueryClass::kUnknown;
    if (returned_bytes == expected_bytes) return MacosQueryClass::kSnapshot;
    if (returned_bytes == 0 && query_error == ESRCH) return MacosQueryClass::kNeedsAbsenceCheck;
    return MacosQueryClass::kUnknown;
}

bool macos_absence_confirmed(int existence_result, int existence_error) {
    return existence_result == -1 && existence_error == ESRCH;
}

MacosProcessObservation reduce_macos_process_evidence(std::uint32_t requested_pid,
                                                      const MacosProcessEvidence& evidence) {
    if (requested_pid == 0 || requested_pid > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
        return {};
    if (!evidence.complete_snapshot) {
        return {evidence.absence_confirmed ? MacosObservationKind::kExited : MacosObservationKind::kUnknown, 0};
    }
    constexpr std::uint64_t micros_per_second = 1000000;
    if (evidence.pid != requested_pid || evidence.start_microseconds >= micros_per_second ||
        evidence.start_seconds > (std::numeric_limits<std::uint64_t>::max() -
                                  evidence.start_microseconds) / micros_per_second)
        return {};
    const auto ticks = evidence.start_seconds * micros_per_second + evidence.start_microseconds;
    if (ticks == 0) return {};
    switch (evidence.state) {
        case MacosProcessState::kZombie: return {MacosObservationKind::kExited, ticks};
        case MacosProcessState::kRunning:
        case MacosProcessState::kSleeping:
        case MacosProcessState::kStopped: return {MacosObservationKind::kAlive, ticks};
        case MacosProcessState::kUnknown:
        case MacosProcessState::kStarting: return {};
    }
    return {};
}

MacosProcessObservation observe_macos_process(std::uint32_t pid) {
    MacosProcessEvidence evidence;
#if defined(__APPLE__)
    if (pid == 0 || pid > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) return {};
    proc_bsdinfo info{};
    static_assert(sizeof(info) <= static_cast<std::size_t>(std::numeric_limits<int>::max()));
    errno = 0;
    // Argument 1 includes zombies. Otherwise a zombie looks absent to libproc
    // but still exists to the independent PID lookup below.
    const int size = proc_pidinfo(static_cast<int>(pid), PROC_PIDTBSDINFO, 1,
                                 &info, static_cast<int>(sizeof(info)));
    const int query_error = errno;
    const auto query = classify_macos_query_result(size, static_cast<int>(sizeof(info)), query_error);
    if (query == MacosQueryClass::kSnapshot) {
        evidence.complete_snapshot = true;
        evidence.pid = info.pbi_pid;
        evidence.start_seconds = info.pbi_start_tvsec;
        evidence.start_microseconds = info.pbi_start_tvusec;
        switch (info.pbi_status) {
            case SIDL: evidence.state = MacosProcessState::kStarting; break;
            case SRUN: evidence.state = MacosProcessState::kRunning; break;
            case SSLEEP: evidence.state = MacosProcessState::kSleeping; break;
            case SSTOP: evidence.state = MacosProcessState::kStopped; break;
            case SZOMB: evidence.state = MacosProcessState::kZombie; break;
            default: break;
        }
    } else if (query == MacosQueryClass::kNeedsAbsenceCheck) {
        // MAC restrictions can obscure libproc errors. Signal 0 sends no signal;
        // only an independent ESRCH proves neither a live PID nor zombie exists.
        errno = 0;
        const int exists = kill(static_cast<pid_t>(pid), 0);
        const int lookup_error = errno;
        evidence.absence_confirmed = macos_absence_confirmed(exists, lookup_error);
    }
#endif
    return reduce_macos_process_evidence(pid, evidence);
}

}  // namespace stsync::desktop
