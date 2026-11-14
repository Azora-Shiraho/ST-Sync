#pragma once
#include "runtime/tavern_runner.hpp"
#include "runtime/task_controller.hpp"
#include <QPointer>
#include <QTimer>
#include "runtime/helper_lifecycle_custody.hpp"

namespace stsync::desktop::detail { class VssIntentAdmission; }
namespace stsync::desktop {
class HelperCaptureChannel;
class NativeBootstrapSource;
class ManagedSnapshotVerifier;
// Session-owned lifecycle custody. Only the private post-capture final-check
// issuer can create a sealed-copy qualification; ordinary observations cannot.
// The directory task remains owned through transfer or cleanup.
class ManagedLiveSourceHold final : public QObject {
public:
    enum class Phase { Idle, Draining, Observed, Rechecking, Invalidated, Released, SnapshotCopy, Sealed };
    ManagedLiveSourceHold(TavernRunner&, TaskController&, QObject* parent = nullptr,
        std::shared_ptr<detail::VssIntentAdmission> recovery_guard = {});
    ~ManagedLiveSourceHold() override;
    bool begin(const QString& job, const QString& user,
        std::shared_ptr<const NativeShareStore> grants, const QString& peer,
        std::uint32_t timeout_ms = 30000);
    bool recheck();
    void cancel();
    bool observed() const;
    bool authorize_publication(QString* error) const;
    // Owner-thread-only identity for denial checks over an authenticated helper
    // pipe. Never source authority, and does not extend this holder's lifetime.
    std::string helper_capture_binding() const;
    std::optional<std::chrono::steady_clock::time_point> helper_capture_deadline(const std::string& binding) const;
    bool helper_capture_matches(const NativeShareMapping&,const QJsonObject& prepare) const;
    bool helper_capture_current(const std::string& expected_binding) const;
    std::optional<QByteArray> helper_browser_state(const std::string& binding) const;
    std::shared_ptr<ManagedSnapshotVerifier> helper_program_verifier(const std::string& binding) const;
    // Only for the already-bound private controller; compare with the helper's
    // actual open before VSS mutation. Identity is not writer qualification.
    std::optional<snapshot::SourceDirectoryIdentity> helper_source_identity(
        const std::string& expected_binding) const;
    bool serve_helper_capture_check(HelperCaptureChannel&, const std::string& expected_binding) const;
    bool serve_helper_source_identity(HelperCaptureChannel&, const std::string& expected_binding) const;
    // Prepare on this owner thread before the worker starts a diagnostic child.
    // The worker must use a separate safe current callback, never a raw QObject.
    std::shared_ptr<HelperLifecycleCustody> prepare_helper_lifecycle(
        const std::string& binding, std::chrono::steady_clock::time_point deadline);
    class CaptureSeal; // opaque; only a completed native source can request issuance
    Phase phase() const { return m_phase; }
    QString failure_detail() const { return m_failure_detail; }
private:
    friend struct PrivateLiveRunnerTestAccess;
    friend class NativeBootstrapSource;
    bool qualify_snapshot_point(const NativeShareMapping&,const QJsonObject& prepare,
        const std::string& binding,const snapshot::SourceDirectoryIdentity&,
        const QString& browser_digest,std::string_view receipt,QString* error);
    bool request_seal_recheck(const std::string& binding, QString* error);
    bool seal_recheck_pending(const std::string& binding) const;
    std::shared_ptr<const CaptureSeal> seal_capture(const QString& snapshot,
        const NativeShareMapping&, const QJsonObject& prepare, const std::string& binding,
        const snapshot::SourceDirectoryIdentity&, const QString& browser_digest,
        std::chrono::steady_clock::time_point completed_at,
        std::chrono::steady_clock::time_point deadline, QString* error);
    bool seal_current(const std::shared_ptr<const CaptureSeal>&, const NativeShareMapping&,
        const QJsonObject& prepare, const QString& snapshot) const;
    std::shared_ptr<CaptureSeal> m_seal;
    std::string m_seal_recheck_binding;
    std::uint64_t m_seal_recheck_sequence = 0;
    bool m_seal_recheck_complete = false;
    bool owns() const;
    void completed(const QString& operation, const QString& error);
    void restart_sealed_source();
    void finish_source_restart(const QString& operation,const QString& error);
    bool restart_binding_current(bool stopped) const;
    QString m_restartInstance,m_restartUser,m_restartSidecar;
    QByteArray m_restartBrowserState;
    std::uint64_t m_restartSpecRevision{0},m_restartGeneration{0},m_restartIntentVersion{0};
    bool m_restartStopping{false},m_restartStarting{false},m_restartAttempted{false};
    void restart_attention(const QString& text);
    bool m_failureRecovery{false};
    QString m_recoveryJob,m_recoveryDigest;
    std::optional<NativeShareMapping> m_recoveryMapping;
    std::shared_ptr<const NativeShareStore> m_recoveryGrants;
    std::function<void()> m_recoveryDone;
    void release();
    QPointer<TavernRunner> m_runner;
    QPointer<TaskController> m_tasks;
    TaskController::CancelToken m_cancel;
    QString m_reservation, m_owner;
    QString m_failure_detail;
    Phase m_phase{Phase::Idle};
    QTimer m_monitor;
    std::shared_ptr<detail::VssIntentAdmission> m_recovery_guard;
    std::shared_ptr<HelperLifecycleCustody> m_helper_lifecycle;
};
}

