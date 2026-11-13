#pragma once
#include "runtime/tavern_runner.hpp"
#include "runtime/task_controller.hpp"
#include <QPointer>
#include <QTimer>
#include "runtime/helper_lifecycle_custody.hpp"

namespace stsync::desktop::detail { class VssIntentAdmission; }
namespace stsync::desktop {
class HelperCaptureChannel;
// Session-owned lifecycle custody, NOT complete-state qualification. The actual
// runner holds the live process; this owner holds the directory task until all
// outstanding runner work drains, including when this object is destroyed.
class ManagedLiveSourceHold final : public QObject {
public:
    enum class Phase { Idle, Draining, Observed, Rechecking, Invalidated, Released };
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
    Phase phase() const { return m_phase; }
private:
    friend struct PrivateLiveRunnerTestAccess;
    bool owns() const;
    void completed(const QString& operation, const QString& error);
    void release();
    QPointer<TavernRunner> m_runner;
    QPointer<TaskController> m_tasks;
    TaskController::CancelToken m_cancel;
    QString m_reservation, m_owner;
    Phase m_phase{Phase::Idle};
    QTimer m_monitor;
    std::shared_ptr<detail::VssIntentAdmission> m_recovery_guard;
    std::shared_ptr<HelperLifecycleCustody> m_helper_lifecycle;
};
}

