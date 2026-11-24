#include "app/native_connection_coordinator.hpp"
#include "pages/native_connection_dialog.hpp"
#include "pages/sync_page.hpp"
#include "runtime/verification_policy.hpp"
#include <QDateTime>
#include <QTimeZone>
#include <QDir>
#include <QFileInfo>
#include "runtime/app_state_paths.hpp"
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>
#include <algorithm>
#include <memory>

namespace stsync::desktop {
NativeConnectionCoordinator::NativeConnectionCoordinator(QWidget& window, QObject* parent,
    QString identityPath)
    : QObject(parent), m_window(window), m_identityPath(identityPath.isEmpty()
        ? defaultIdentityPath() : std::move(identityPath)) {
    auto* timer = new QTimer(this);
    timer->setInterval(100);
    connect(timer, &QTimer::timeout, this, &NativeConnectionCoordinator::applyPendingContext);
    timer->start();
}
NativeConnectionCoordinator::~NativeConnectionCoordinator() {
    QObject::disconnect(m_ownerDestroyed);
    m_completion = {};
    delete m_dialog.data();
}
QString NativeConnectionCoordinator::defaultIdentityPath() {
    const auto explicitPath = qEnvironmentVariable("STSYNC_NATIVE_IDENTITY_FILE");
    if (!explicitPath.isEmpty()) return explicitPath;
    const auto settings = qEnvironmentVariable("STSYNC_SETTINGS_FILE");
    const QString root = settings.isEmpty()
        ? app_state_directory(QStandardPaths::AppLocalDataLocation)
        : QFileInfo(settings).absolutePath();
    return QDir(root).absoluteFilePath(QStringLiteral("native/identity.dpapi"));
}
NativeConnectionDialog* NativeConnectionCoordinator::existingDialog() const { return m_dialog.data(); }
NativeConnectionDialog* NativeConnectionCoordinator::dialog() {
    if (!m_dialog) {
        m_dialog = new NativeConnectionDialog(m_identityPath, &m_window);
        m_dialog->setObjectName(QStringLiteral("applicationNativeConnection"));
        m_dialog->setDeploymentContext(m_profile, m_runner);
        m_dialog->setTaskController(m_captureTasks);
        connect(m_dialog, &NativeConnectionDialog::connectionStateChanged,
                this, &NativeConnectionCoordinator::connectionStateChanged);
        connect(m_dialog, &NativeConnectionDialog::connectionStateChanged,
                this, &NativeConnectionCoordinator::updatePairedSyncView);
        connect(m_dialog, &NativeConnectionDialog::receiveLeaseFinished, this,
            [this](quint64 generation, const QVector<NativeTaskRecord>& records, bool cancelled) {
                if (generation == 0 || generation != m_generation) return;
                const auto owner = m_receiveOwner;
                const auto root = m_stagingRoot;
                auto completion = std::move(m_completion);
                QObject::disconnect(m_ownerDestroyed);
                m_receiveOwner = nullptr;
                m_generation = 0;
                m_stagingRoot.clear();
                applyPendingContext();
                if (owner && completion) completion(generation, root, records, cancelled || m_shuttingDown);
            });
    }
    return m_dialog;
}
void NativeConnectionCoordinator::setPairedSyncPage(SyncPage* page) {
    m_pairedSyncPage = page;
    updatePairedSyncView();
}

void NativeConnectionCoordinator::updatePairedSyncView() {
    if (!m_pairedSyncPage || verification::is_offline()) return;
    PairedSyncViewState view;
    // Staging and pairing alone are not enough to enable this action. Until
    // batch save/stop, verified local scope and durable recovery have owners,
    // advertise no live capability, show no write action and leave tools intact.
    if (m_dialog && m_dialog->authenticated()) view.message = QStringLiteral("双向同步尚未就绪");
    m_pairedSyncPage->setPairedSyncView(view);
}

bool NativeConnectionCoordinator::preparePairedIncoming(QObject* owner, const QString& instanceId,
    const QString& dataRoot, const QString& targetScope, std::vector<protocol::PairedSyncBinding> files,
    PairedSyncIncoming::Current stillCurrent, PairedIncomingReady completed, QString* error) {
    if (error) error->clear();
    auto* session = m_dialog ? m_dialog->pairedSyncSession() : nullptr;
    if (!owner || !completed || !stillCurrent || !session || !m_runner || m_contextPending ||
        m_shuttingDown || m_generation || m_pairedIncomingPending || m_dialog->operationBusy() ||
        !verification::network_allowed() || files.empty()) {
        if (error) *error = QStringLiteral("双向同步尚未就绪");
        return false;
    }
    if (!m_pairedIncoming) m_pairedIncoming = new PairedSyncIncoming(this);
    const auto operation = ++m_pairedIncomingOperation;
    const auto peer = session->peer_id();
    const auto stageDirectory = QDir(QFileInfo(m_identityPath).absolutePath()).filePath(QStringLiteral("paired-staging"));
    const QPointer<QObject> operationOwner(owner);
    auto authority = [this, operationOwner, operation, peer, stillCurrent](const protocol::PairedSyncBinding& binding) {
        const auto* current = m_dialog ? m_dialog->pairedSyncSession() : nullptr;
        return operationOwner && m_pairedIncomingPending && operation == m_pairedIncomingOperation &&
            !m_contextPending && !m_shuttingDown && current && current->peer_id() == peer && stillCurrent(binding);
    };
    m_pairedIncomingPending = true;
    m_dialog->holdPairedSyncStage(true);
    if (!m_pairedIncoming->begin(*session, stageDirectory, std::move(files), authority,
        [this, operationOwner, operation, authority, completed = std::move(completed),
         instanceId, dataRoot, targetScope](std::vector<PairedIncomingFile> records, const QString& failure) mutable {
            if (operation != m_pairedIncomingOperation) return;
            const auto release = [this] {
                m_pairedIncomingPending = false;
                if (m_dialog) m_dialog->holdPairedSyncStage(false);
            };
            if (!failure.isEmpty() || records.empty() || !operationOwner) {
                release();
                if (operationOwner) completed(std::move(records), std::nullopt, failure);
                return;
            }
            PairedSaveBatch batch;
            batch.batchId = QString::fromStdString(records.front().binding.job_id);
            batch.instanceId = instanceId; batch.absoluteDataRoot = dataRoot;
            for (const auto& item : records) {
                const auto received = QDateTime::fromMSecsSinceEpoch(
                    static_cast<qint64>(item.stage.updated_utc / 1000000ULL), QTimeZone::utc());
                batch.jobs.push_back({QString::fromStdString(item.binding.operation_id), item.stage.task_id,
                    targetScope, received.toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss'Z'"))});
            }
            // Preserve the exact verified task IDs and timestamp; the paired
            // deployment must use the original evidence, not re-stamp it.
            auto ownedRecords = std::make_shared<std::vector<PairedIncomingFile>>(std::move(records));
            const QPointer<NativeConnectionCoordinator> guard(this);
            requestPairedSyncSaveConsent(&m_window, m_runner, std::move(batch),
                [guard, authority, ownedRecords](const PairedSaveBatch&) {
                    return guard && std::all_of(ownedRecords->cbegin(), ownedRecords->cend(),
                        [&](const auto& item) { return authority(item.binding); });
                }, [guard, operation, operationOwner, ownedRecords, completed = std::move(completed)]
                    (std::optional<PairedSaveProof> proof, QString error) mutable {
                    if (!guard || operation != guard->m_pairedIncomingOperation) return;
                    guard->m_pairedIncomingPending = false;
                    if (guard->m_dialog) guard->m_dialog->holdPairedSyncStage(false);
                    if (operationOwner) completed(std::move(*ownedRecords), std::move(proof), error);
                });
        }, error)) {
        m_pairedIncomingPending = false;
        m_dialog->holdPairedSyncStage(false);
        return false;
    }
    connect(owner, &QObject::destroyed, this, [this, operation] {
        if (m_pairedIncomingPending && operation == m_pairedIncomingOperation) cancelPairedIncoming();
    });
    return true;
}

void NativeConnectionCoordinator::cancelPairedIncoming() {
    if (!m_pairedIncomingPending) return;
    ++m_pairedIncomingOperation;
    m_pairedIncomingPending = false;
    if (m_pairedIncoming) m_pairedIncoming->cancel();
    if (m_dialog) m_dialog->holdPairedSyncStage(false);
}

void NativeConnectionCoordinator::showConnection() {
    if (m_shuttingDown) return;
    auto* view = dialog();
    if (view->isMinimized()) view->showNormal(); else view->show();
    view->raise(); view->activateWindow();
}
void NativeConnectionCoordinator::setTaskController(TaskController* tasks) {
    m_captureTasks = tasks;
    if(m_dialog)m_dialog->setTaskController(tasks);
}
void NativeConnectionCoordinator::setDeploymentContext(const Profile& profile, TavernRunner* runner) {
    if(m_dialog)m_dialog->invalidateCaptureAuthorization();
    m_profile = profile; m_runner = runner; m_contextPending = true;
    applyPendingContext();
}
void NativeConnectionCoordinator::applyPendingContext() {
    if (!m_contextPending || m_shuttingDown || m_generation || !m_dialog || m_dialog->operationBusy()) return;
    m_contextPending = false;
    m_dialog->setDeploymentContext(m_profile, m_runner);
}
quint64 NativeConnectionCoordinator::requestSetupReceive(QObject* owner, const QString& stagingParent,
    ReceiveCompletion completion, QString* error) {
    if (error) error->clear();
    if (m_shuttingDown || !owner || m_generation != 0 || !completion) {
        if (error) *error = QStringLiteral("已有接收请求或正在退出，请先完成或取消当前操作。");
        return 0;
    }
    auto* view = dialog();
    if (view->operationBusy()) {
        if (error) *error = QStringLiteral("现有连接仍在处理传输、身份准备或资料部署，请完成或取消后重试。");
        return 0;
    }
    if (!QDir::isAbsolutePath(stagingParent) || !QDir().mkpath(stagingParent)) {
        if (error) *error = QStringLiteral("无法准备首次接收暂存目录。");
        return 0;
    }
    QTemporaryDir staging(QDir(stagingParent).filePath(QStringLiteral("request-XXXXXX")));
    if (!staging.isValid()) {
        if (error) *error = QStringLiteral("无法建立独立的首次接收暂存目录。");
        return 0;
    }
    const quint64 generation = ++m_nextGeneration;
    if (!view->beginReceiveLease(generation, staging.path(), error)) return 0;
    // Receipts reference these files after cancellation; never silently erase them.
    staging.setAutoRemove(false);
    m_generation = generation;
    m_stagingRoot = staging.path();
    m_receiveOwner = owner;
    m_completion = std::move(completion);
    m_ownerDestroyed = connect(owner, &QObject::destroyed, this, [this, generation] {
        if (m_generation != generation) return;
        m_completion = {};
        m_receiveOwner = nullptr;
        if (m_dialog) m_dialog->finishReceiveLease(generation, true);
    });
    showConnection();
    return generation;
}
bool NativeConnectionCoordinator::startCompleteCapture(QObject* owner, TaskController& tasks,
    const QString& user, const stsync::protocol::BootstrapMessage& prepare,
    std::function<void(bool, const QString&)> completion, QString* error) {
    if (!owner || !completion || m_shuttingDown || m_generation || !m_dialog || m_contextPending) {
        if (error) *error = QStringLiteral("当前连接或实例上下文尚未准备好，未开始完整捕获。");
        return false;
    }
    // The selected account and request are explicit local inputs. Never infer
    // an account from a remote peer or start capture merely because it connected.
    const QPointer<QObject> receiver(owner);
    const QPointer<NativeConnectionDialog> view(m_dialog);
    const auto job = QString::fromStdString(prepare.job_id);
    auto ownerGone = std::make_shared<QMetaObject::Connection>();
    *ownerGone = connect(owner, &QObject::destroyed, m_dialog, [view, job] {
        if (view) view->cancelLocalCompleteCapture(job);
    });
    const bool started = m_dialog->startLocalCompleteCapture(tasks, user, prepare,
        [receiver, ownerGone, completion = std::move(completion)](bool captured, const QString& detail) {
            QObject::disconnect(*ownerGone);
            if (receiver) completion(captured, detail);
        }, error);
    if (!started) QObject::disconnect(*ownerGone);
    return started;
}

void NativeConnectionCoordinator::cancelSetupReceive(QObject* owner, quint64 generation) {
    if (m_receiveOwner != owner || m_generation != generation || !generation) return;
    m_completion = {};
    m_receiveOwner = nullptr;
    if (m_dialog) m_dialog->finishReceiveLease(generation, true);
}
void NativeConnectionCoordinator::beginApplicationExit() {
    cancelPairedIncoming();
    m_shuttingDown = true;
    if (m_dialog) m_dialog->beginApplicationExit();
}
void NativeConnectionCoordinator::resumeAfterCancelledExit() {
    m_shuttingDown = false;
    if (m_dialog) m_dialog->resumeAfterCancelledExit();
    applyPendingContext();
}
}  // namespace stsync::desktop
