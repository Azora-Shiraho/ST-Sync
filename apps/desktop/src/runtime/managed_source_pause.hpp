#pragma once

#include "runtime/tavern_runner.hpp"
#include "runtime/task_controller.hpp"
#include "runtime/managed_process_probe.hpp"
#include <QPointer>
#include <QTimer>
#include <atomic>
#include <memory>
#include <optional>

namespace stsync::desktop {

// Facts about one managed main process, never a filesystem freeze, a process
// tree guarantee or a statement that another application cannot write files.
struct ManagedPauseFacts {
    QString session, instance, source_root, data_root, store_fingerprint;
    std::uint64_t spec_revision{0}, generation{0}, intent_version{0};
    RunIntent intent{RunIntent::kStopped};
    RunRecordIdentity process;
    InstanceState phase{InstanceState::kUnconfigured};
    ManagedProcessState process_state{ManagedProcessState::Unknown};
    bool intent_present{false}, record_present{false}, owned_handle{false}, busy{false};
};
struct ManagedPauseBinding {
    QString task_id;
    ManagedPauseFacts before;
    std::uint64_t stopped_intent_version{0};
    QString stopped_store_fingerprint;
};

// These pure checks cannot issue a receipt.
bool managed_pause_matches(const ManagedPauseBinding& binding, const ManagedPauseFacts& current);
bool managed_pause_restore_eligible(const ManagedPauseBinding& binding, const ManagedPauseFacts& current);

class ManagedStopReceipt {
public:
    // Revocation status, not a continuously refreshed observation or a permit
    // to read source files. Copies may query these atomics on another thread.
    bool valid() const { return m_valid && m_valid->load() && m_cancel && !m_cancel->load(); }
    const ManagedPauseBinding& binding() const { return m_binding; }
    bool external_writers_excluded() const { return false; }
private:
    friend class ManagedSourcePause;
    ManagedStopReceipt(ManagedPauseBinding binding, std::shared_ptr<std::atomic_bool> valid,
                       TaskController::CancelToken cancel)
        : m_binding(std::move(binding)), m_valid(std::move(valid)), m_cancel(std::move(cancel)) {}
    ManagedPauseBinding m_binding;
    std::shared_ptr<std::atomic_bool> m_valid;
    TaskController::CancelToken m_cancel;
};

// All methods and destruction belong to the QObject owner thread. Exclusivity
// covers only this runner and TaskController, not other apps or RunStore users.
// Any existing ProcessHandle is rejected, even for an exited main process,
// because releasing its ownership can itself terminate descendants.
// No copying, capability publication or automatic restart occurs here.
class ManagedSourcePause : public QObject {
public:
    enum class Phase { Idle, Checking, Stopping, Verifying, ManagedStopped,
                       Cancelling, Cancelled, Released, Invalidated, Failed };
    ManagedSourcePause(TavernRunner& runner, TaskController& tasks, QObject* parent = nullptr);
    ~ManagedSourcePause() override;
    bool begin(const QString& task_id, const QString& instance_id,
               const QString& canonical_source_root, QString* error = nullptr);
    void cancel();
    bool release();
    bool validate();
    // Advisory only: restoring needs durable completion/profile-save evidence
    // from a later coordinator. This class never acts on this decision.
    bool restoration_eligible();
    Phase phase() const;
    QString detail() const;
    std::optional<ManagedStopReceipt> receipt();
private:
    friend struct ManagedSourcePauseTestAccess;
    bool owner_thread() const;
    std::optional<ManagedPauseFacts> facts() const;
    bool request(const QString& operation);
    void completed(const QString& operation, const QString& error);
    void stop_with(Phase phase, const QString& detail);
    void revoke();
    void release_owners();
    QPointer<TavernRunner> m_runner;
    QPointer<TaskController> m_tasks;
    QTimer m_monitor;
    QString m_owner, m_reservation, m_expected_operation, m_expected_instance, m_expected_root;
    std::uint64_t m_expected_revision{0};
    ManagedPauseBinding m_binding;
    std::optional<StoredRunState> m_stop_guard;
    std::shared_ptr<std::atomic_bool> m_valid;
    TaskController::CancelToken m_cancellation;
    Phase m_phase{Phase::Idle};
    QString m_detail;
    bool m_cancelled{false};
};
} // namespace stsync::desktop
