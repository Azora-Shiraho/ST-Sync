#pragma once

// Tavern runner: start, stop and recover one managed instance.
//
// The runner owns the lifecycle of exactly one instance: it keeps the user
// intent and the launch generation in the run store, launches the entry through
// the controlled process layer, probes the service, and decides on recovery
// after a restart. It never kills a process whose recorded identity does not
// match, and a manual stop advances the intent version so a pending automatic
// restart stays cancelled.
//
// The pure decisions live in engine/run_state.hpp; this class performs the
// platform work and reports through Qt signals.

#include <QObject>
#include <QString>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "engine/run_state.hpp"
#include "runtime/process_handle.hpp"
#include "runtime/run_store.hpp"
#include "runtime/service_probe.hpp"

namespace stsync::desktop {

// Instance states shown by the interface; the values mirror the shared
// vocabulary of the two ends (see docs/shared/双端协同实施约定.md).
enum class InstanceState : std::uint8_t {
    kUnconfigured = 0,
    kPreparing,
    kStopped,
    kStarting,
    kRunning,
    kMaintenancePaused,
    kStopping,
    kFaulted,
    kHostUnavailable,
};

const char* to_string(InstanceState state);
// Simplified Chinese label for the interface.
QString instance_state_label(InstanceState state);

struct TavernLaunchSpec {
    std::string instance_id;
    std::filesystem::path instance_directory;   // working directory of the entry
    std::filesystem::path executable;           // node, git or a system program
    std::vector<std::string> arguments;         // passed as separate arguments
    std::vector<std::pair<std::string, std::string>> environment;
    std::uint16_t port{8000};
    std::string entry_relative_path;
    // User data directory handed to the entry as a separate argument. Empty means
    // the instance keeps whatever its own configuration says, which is the normal
    // case for a directly installed tavern.
    std::filesystem::path data_directory;
    // Combined output of the instance. Empty means the output is not kept.
    std::filesystem::path log_file;
};

struct TavernStatus {
    InstanceState state{InstanceState::kUnconfigured};
    bool process_live{false};
    bool process_managed{false};
    bool service_reachable{false};
    std::uint64_t generation{0};
    std::uint64_t intent_version{0};
    std::uint32_t pid{0};
    std::string detail;  // Simplified Chinese
};

class TavernRunner : public QObject {
    Q_OBJECT

public:
    TavernRunner(RunStore store, QObject* parent = nullptr);
    ~TavernRunner() override;

    // Reads the stored state and decides what to do with it. A live process with
    // a matching identity is adopted; a foreign process on the port is reported
    // and left alone.
    void set_spec(const TavernLaunchSpec& spec);
    // Changes the managed service port while the instance is stopped.
    QString set_service_port(std::uint16_t port);
    const std::optional<TavernLaunchSpec>& spec() const { return m_spec; }

    RunIntentState intent() const { return m_intent; }
    TavernStatus status() const;

    // Starts the instance if the user wants it running and it is not running.
    // Returns an error text when the launch cannot be prepared.
    QString start(bool automatic);
    // Stops the instance. A manual stop advances the intent version; the
    // recorded identity is re-checked before any process is ended.
    QString stop(bool manual, std::uint32_t graceful_timeout_ms = 8000);
    // Re-reads the store, probes the process and the service and reports.
    TavernStatus refresh();

    // Called once per session after the profile loaded: reconciles the stored
    // intent with what is actually running.
    ReconciledRun recover();

    bool start_pending() const { return m_starting; }
    // True when a stop was requested and has not finished yet.
    bool stop_pending() const { return m_stopping; }

signals:
    void state_changed(const TavernStatus& status);
    void output_line(const QString& line);
    // Recovery found a situation the user must decide about.
    void attention_required(const QString& detail);

private:
    void apply_state(InstanceState state, const std::string& detail);

    RunStore m_store;
    std::optional<TavernLaunchSpec> m_spec;
    RunIntentState m_intent;
    std::optional<RunRecord> m_record;
    std::shared_ptr<ProcessHandle> m_process;
    InstanceState m_state{InstanceState::kUnconfigured};
    std::string m_detail;
    bool m_starting{false};
    bool m_stopping{false};
};

}  // namespace stsync::desktop
