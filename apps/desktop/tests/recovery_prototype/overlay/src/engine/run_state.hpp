#pragma once

// Run state: user intent, launch generation and process identity.
//
// The user's start/stop intent and the observed process state are recorded
// separately. A manual stop advances the intent version, so an older automatic
// restart decision cannot bring the tavern back; a new launch generation makes
// an older process receipt stale, so a receipt from a previous run can never
// address the current instance. This module is Qt free: the state machine and
// the record format stay testable without a window or a real process.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/protocol/json.hpp"

namespace stsync::desktop {

enum class RunIntent : std::uint8_t {
    kStopped = 0,  // the user wants the instance stopped
    kRunning = 1,  // the user wants the instance running
};

const char* to_string(RunIntent intent);
std::optional<RunIntent> parse_run_intent(std::string_view text);

// Filesystem identity of one process. The creation time separates a live
// process from a different process that reuses the same identifier.
struct RunRecordIdentity {
    std::uint32_t pid{0};
    std::uint64_t creation_time_ticks{0};  // 100 ns units since 1601-01-01 UTC on Windows
    std::string platform;                  // "windows", "linux", "macos"
    std::string command_line_digest;       // first 16 hex characters of the SHA-256 of the command line
    std::string executable;

    bool present() const { return pid != 0; }
    bool operator==(const RunRecordIdentity& other) const;
};

// One launch of one instance. The generation is bumped for every launch and
// never reused, which is what makes an old receipt identifiable.
struct RunRecord {
    std::string instance_id;
    std::uint64_t generation{0};
    RunRecordIdentity process;
    std::uint64_t intent_version{0};  // intent version at the moment of launch
    std::string started_utc;
    std::string stopped_utc;
    std::string entry_relative_path;
    std::string working_directory;
    std::uint16_t port{0};
};

struct RunIntentState {
    RunIntent intent{RunIntent::kStopped};
    std::uint64_t intent_version{0};
    std::uint64_t last_generation{0};
    std::string updated_utc;

    bool wants_running() const { return intent == RunIntent::kRunning; }
};

// What the application should do with an instance after reading its stored
// state and probing the operating system.
enum class RunReconcileAction : std::uint8_t {
    kStartFresh = 0,    // no live process, the user wants it running: launch
    kAdoptLive = 1,     // our recorded process is still alive: adopt and probe
    kExternalLive = 2,  // an unmanaged process holds the port: do not touch it
    kStayStopped = 3,   // the user wants it stopped and nothing is running
    kStopStale = 4,     // the user stopped it but our process is still alive
    kRecordStale = 5,   // the user wants it stopped and the record is not live
};

const char* to_string(RunReconcileAction action);

struct RunObservation {
    bool recorded_process_live{false};
    bool port_in_use{false};
    bool service_available{false};
    std::string detail;
};

struct ReconciledRun {
    RunReconcileAction action{RunReconcileAction::kStayStopped};
    bool record_matches_intent{false};
    bool process_is_managed{false};  // the live process carries our identity
    bool record_is_stale{false};
    std::string detail;
};

// Pure decision: intent + stored record + observation -> next action. It never
// probes anything itself.
ReconciledRun reconcile_run(const RunIntentState& intent, const std::optional<RunRecord>& record,
                            const RunObservation& observation);

// Pure, conservative validation of a normal stopped receipt against the current
// persisted intent. A stop advances the intent version but keeps the generation
// of the launch it stopped. Timestamps must be canonical, valid UTC seconds.
// This only validates the record: the caller must also require a successfully
// loaded intent, a strict tri-state process probe reporting ProvenGone, a free
// service port and its recovery exclusion. Unknown is not proof of exit, and
// even a proven main-process exit says nothing about descendants/external writers.
bool stopped_run_record_matches_intent(std::string_view expected_instance_id,
                                       const RunIntentState& intent, const RunRecord& record);

// The generation to use for the next launch: one above everything seen so far.
std::uint64_t next_generation(const RunIntentState& intent, const std::optional<RunRecord>& record);

// Applies a user start/stop request: a manual stop advances the intent version.
RunIntentState apply_intent(RunIntentState state, RunIntent intent, bool manual);

// JSON form of the persisted intent state and record.
protocol::JsonValue run_intent_to_json(const RunIntentState& state);
std::optional<RunIntentState> run_intent_from_json(const protocol::JsonValue& value);
protocol::JsonValue run_record_to_json(const RunRecord& record);
std::optional<RunRecord> run_record_from_json(const protocol::JsonValue& value);

// True when a process with this identifier and creation time exists right now.
bool process_identity_live(const RunRecordIdentity& identity);

// Identity of the process the current program is running in, used by tests.
RunRecordIdentity current_process_identity();

// Identity of a process identifier if it exists, otherwise an empty identity.
RunRecordIdentity process_identity_of(std::uint32_t pid);

}  // namespace stsync::desktop
