#pragma once
#include "runtime/live_source_directory.hpp"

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
#include <QJsonObject>

#include <atomic>
#include <chrono>
#include <memory>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "engine/run_state.hpp"
#include "runtime/process_handle.hpp"
#include "runtime/native_share.hpp"
#include "runtime/run_store.hpp"
#include "runtime/service_probe.hpp"

class QThread;

namespace stsync::desktop {

class ManagedSourcePause;
class VerifiedManagedCandidate;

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
    bool private_windows_channel{false}; // isolated host, not a production source
    // Captured profile binding for full verification in the start worker.
    std::string candidate_profile_id;
    // Factory-issued source identity only; host runtime policy is checked separately.
    std::shared_ptr<const VerifiedManagedCandidate> verified_candidate;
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

// A failed stop can persist stopped intent while its managed process remains
// live. Closing must consider both facts, rather than intent alone.
bool run_requires_shutdown(const TavernStatus& status, const RunIntentState& intent, bool busy);

class TavernRunner : public QObject {
    Q_OBJECT

public:
    TavernRunner(RunStore store, QObject* parent = nullptr);
    ~TavernRunner() override;

    // Reads the stored state and decides what to do with it. A live process with
    // a matching identity is adopted; a foreign process on the port is reported
    // and left alone.
    void set_spec(const TavernLaunchSpec& spec, bool defer_refresh = false);
    // Changes the managed service port while the instance is stopped.
    QString set_service_port(std::uint16_t port);
    const std::optional<TavernLaunchSpec>& spec() const { return m_spec; }
    // Fail closed while any owned process handle or persisted running intent
    // could still refer to the old binding (including unobserved descendants).
    bool can_reconfigure() const;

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

    // GUI requests are serialized; all blocking work belongs to a temporary
    // runner created and destroyed on its worker thread. These methods and
    // cached accessors are called only on this object's owning thread.
    bool request_start(bool automatic = false);
    bool request_stop(bool manual = true, std::uint32_t graceful_timeout_ms = 8000);
    void request_refresh();
    bool request_recover();
    bool busy() const { return m_asyncBusy; }
    // True only when a real lifecycle operation (start/stop/recover/private-live) is running;
    // read-only background status refresh does not block user buttons.
    bool lifecycle_busy() const { return m_asyncBusy && !m_refreshing; }
    // The installer holds this gate across stop, file writes and profile save.
    // Legacy callers cannot acquire or release an owned source-pause lease.
    bool set_maintenance(bool active);
    bool maintenance() const { return m_maintenance || !m_maintenanceOwner.isEmpty(); }

    // Isolated live-host diagnostic: closes and drains while retaining the
    // owned process and maintenance lock. Never returns source qualification.
    bool request_private_live_drain(const QString& job, const QString& user,
                                   const QString& grant_epoch, std::uint32_t timeout_ms = 30000);
    // Grant-bound entry for a job-owned live hold. Reads the persisted grant,
    // rejects implicit data roots, and revalidates on every IPC boundary. This
    // binds authorization only: it does NOT qualify the browser or all writers.
    bool request_granted_private_live_drain(const QString& job, const QString& user,
        std::shared_ptr<const NativeShareStore> grants, const QString& peer,
        std::uint32_t timeout_ms = 30000);
    bool request_private_live_observation();
    bool release_private_live_maintenance();
    bool private_live_observed() const;

    bool start_pending() const { return m_starting; }
    // True when a stop was requested and has not finished yet.
    bool stop_pending() const { return m_stopping; }

signals:
    void operation_finished(const QString& operation, const QString& error);
    void maintenance_changed(bool active);
    void state_changed(const TavernStatus& status);
    void output_line(const QString& line);
    // Recovery found a situation the user must decide about.
    void attention_required(const QString& detail);

private:
    struct PrivateLiveState {
        QString owner, job, user, grant_epoch, page, stored;
        QByteArray browser_state;
        std::shared_ptr<const VerifiedManagedCandidate> candidate;
        std::shared_ptr<const VerifiedManagedCandidate> capture_candidate;
        std::uint32_t capture_timeout_ms{30000};
        QJsonObject writer_qualification;
        std::uint64_t writer_initial_sequence = 0, writer_verified_sequence = 0;
        bool writer_qualification_revoked = false;
        std::uint64_t spec_revision = 0, generation = 0, sequence = 0;
        std::chrono::steady_clock::time_point deadline;
        bool observed = false;
        bool retryable_before_begin = false;
        bool capture_fault_recorded = false;
        std::shared_ptr<const NativeShareStore> grants;
        std::optional<NativeShareMapping> grant;
        std::shared_ptr<const LiveSourceDirectory> source_directory;

    };
    std::optional<PrivateLiveState> m_privateLive;
    QString run_private_live_exchange(bool begin);
    bool private_live_binding_matches() const;
    bool private_live_capture_qualified(QString* error) const;
    bool begin_private_live_drain(const QString& job, const QString& user,
        const QString& grant_epoch, std::uint32_t timeout_ms,
        std::shared_ptr<const NativeShareStore> grants,
        std::optional<NativeShareMapping> grant);
    friend struct PrivateLiveRunnerTestAccess;
    friend class ManagedSourcePause;
    friend class ManagedLiveSourceHold;
    friend struct ManagedSourcePauseTestAccess;
    friend class NativeConnectionCoordinator;
    QString acquire_maintenance_owner();
    bool release_maintenance_owner(const QString& owner, std::function<void()> on_drained);
    bool owns_maintenance(const QString& owner) const;
    void release_drained_maintenance();
    void apply_state(InstanceState state, const std::string& detail);

    bool request_operation(const QString& operation, bool flag = false,
                           std::uint32_t timeout_ms = 8000,
                           std::optional<StoredRunState> stop_guard = std::nullopt);
    QThread* m_worker = nullptr;
    bool m_asyncBusy = false;
    bool m_refreshing = false;
    bool m_queuedStart = false;
    bool m_queuedStartAuto = false;
    bool m_maintenance = false;
    QString m_maintenanceOwner;
    bool m_releaseMaintenanceWhenIdle = false;
    std::function<void()> m_maintenanceDrained;
    std::optional<StoredRunState> m_stopGuard;
    QString m_sessionIdentity;
    std::uint64_t m_specRevision{0}, m_operationRevision{0};
    bool m_queuedStop = false;
    bool m_queuedStopManual = false;
    std::uint32_t m_queuedStopTimeout = 8000;
    std::shared_ptr<std::atomic_bool> m_cancel;
    std::optional<TavernStatus> m_cachedStatus;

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


