#pragma once

#include <QObject>
#include <atomic>
#include <memory>
#include <QPointer>
#include <QString>
#include <functional>
#include "engine/profile.hpp"
#include "runtime/native_task_store.hpp"
#include "runtime/paired_sync_incoming.hpp"
#include "runtime/paired_sync_save_guard.hpp"
#include "stsync/protocol/bootstrap.hpp"

class QWidget;
namespace stsync::desktop {
class NativeConnectionDialog;
class TavernRunner;
class TaskController;
class SyncPage;
class NativeSession;
class PairedWholeJob;

// One application-level owner for connection/session/authorization state.
// The persistent view still contains the existing protocol implementation;
// neither a page nor an onboarding request owns or replaces that object.
class NativeConnectionCoordinator final : public QObject {
    Q_OBJECT
public:
    using ReceiveCompletion = std::function<void(quint64, const QString&,
        const QVector<NativeTaskRecord>&, bool)>;
    NativeConnectionCoordinator(QWidget& window, QObject* parent = nullptr,
                                QString identityPath = QString());
    ~NativeConnectionCoordinator() override;
    static QString defaultIdentityPath();
    NativeConnectionDialog* dialog();
    NativeConnectionDialog* existingDialog() const;
    void showConnection();
    void setPairedSyncPage(SyncPage* page);
    using PairedIncomingReady = std::function<void(std::vector<PairedIncomingFile>,
        std::optional<PairedSaveProof>, QString)>;
    bool preparePairedIncoming(QObject* owner, const QString& instanceId, const QString& dataRoot,
        const QString& targetScope, std::vector<protocol::PairedSyncBinding> files,
        PairedSyncIncoming::Current stillCurrent, PairedIncomingReady completed, QString* error);
    void cancelPairedIncoming();
    void setTaskController(TaskController* tasks);
    void setDeploymentContext(const Profile& profile, TavernRunner* runner);
    quint64 requestSetupReceive(QObject* owner, const QString& stagingParent,
        ReceiveCompletion completion, QString* error = nullptr);
    // Local application task entry; does not advertise or enable production bootstrap.
    bool startCompleteCapture(QObject* owner, TaskController& tasks, const QString& user,
        const stsync::protocol::BootstrapMessage& prepare,
        std::function<void(bool, const QString&)> completion, QString* error = nullptr);
    void cancelSetupReceive(QObject* owner, quint64 generation);
    quint64 activeReceiveGeneration() const { return m_generation; }
    bool shuttingDown() const { return m_shuttingDown; }
    void beginApplicationExit();
    void resumeAfterCancelledExit();

signals:
    void connectionStateChanged(const QString& summary);

private:
    void applyPendingContext();
    void updatePairedSyncView();
    void refreshWholeLease();
    void startWhole();
    QWidget& m_window;
    std::unique_ptr<PairedWholeJob> m_wholeJob;
    QPointer<NativeSession> m_wholeSession;
    std::shared_ptr<std::atomic_bool> m_wholeLease;
    quint64 m_wholeGeneration{}, m_wholeIntent{};
    QString m_wholeRoot, m_wholeInstance, m_wholeMaintenance;
    QPointer<TavernRunner> m_wholeRunner;
    bool m_wholeRelease = false;
    QString m_identityPath;
    QPointer<NativeConnectionDialog> m_dialog;
    QPointer<SyncPage> m_pairedSyncPage;
    PairedSyncIncoming* m_pairedIncoming{nullptr};
    quint64 m_pairedIncomingOperation{0};
    bool m_pairedIncomingPending{false};
    Profile m_profile;
    TavernRunner* m_runner = nullptr;
    TaskController* m_captureTasks = nullptr;
    bool m_contextPending = false;
    bool m_shuttingDown = false;
    quint64 m_nextGeneration = 0;
    quint64 m_generation = 0;
    QPointer<QObject> m_receiveOwner;
    QMetaObject::Connection m_ownerDestroyed;
    QString m_stagingRoot;
    ReceiveCompletion m_completion;
};
}  // namespace stsync::desktop
