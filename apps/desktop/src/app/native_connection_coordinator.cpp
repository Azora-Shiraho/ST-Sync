#include "app/native_connection_coordinator.hpp"
#include "app/settings.hpp"
#include "runtime/native_session.hpp"
#include <QUuid>
#include "pages/native_connection_dialog.hpp"
#include "pages/sync_page.hpp"
#include "runtime/verification_policy.hpp"
#include "runtime/paired_whole_job.hpp"
#include "runtime/attached_extras_sync.hpp"
#include "widgets/toast_host.hpp"
#include "runtime/paired_sync_whole_scope.hpp"
#include "runtime/tavern_runner.hpp"
#include "engine/toolchain.hpp"
#include <QMessageBox>
#include <QDateTime>
#include <QTimeZone>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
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
    // Recheck external filesystem changes and drained workers between events.
    timer->setInterval(100);
    connect(timer, &QTimer::timeout, this, &NativeConnectionCoordinator::applyPendingContext);
    connect(timer, &QTimer::timeout, this, &NativeConnectionCoordinator::refreshLeases);
    connect(&AppSettings::instance(), &AppSettings::changed, this, [this] {
        if (m_wholeLease && m_wholeUnfiltered != AppSettings::instance().fullUnfilteredSync())
            revokeWholeLease();
    });
    timer->start();
}
void NativeConnectionCoordinator::refreshLeases() {
    refreshWholeLease();
    if (m_stoppedLease && m_stoppedLease->load() && (!m_stoppedCurrent || !m_stoppedCurrent()))
        cancelBootstrap(m_stoppedJob);
    if (!m_bootstrapApproval.requestId.isEmpty() &&
        (!m_bootstrapApprovalCurrent || !m_bootstrapApprovalCurrent()))
        cancelBootstrap(m_bootstrapApproval.jobId);
    refreshStoppedBootstrap();
}
void NativeConnectionCoordinator::setBootstrapStoppedProvider(std::function<bool()> stopped,
    std::function<QString()> name, std::function<std::filesystem::path()> source) {
    if (m_stoppedLease) cancelBootstrap(m_stoppedJob);
    m_isStopped = std::move(stopped); m_instanceName = std::move(name); m_sourceDir = std::move(source);
    refreshLeases();
}
void NativeConnectionCoordinator::refreshStoppedBootstrap() {
    QPointer<NativeSession> session = m_dialog ? m_dialog->authenticatedSession() : nullptr;
    if (session != m_remoteSyncSession) {
        if (m_remoteSyncSession) m_remoteSyncSession->set_remote_sync_request_handler({});
        m_remoteSyncSession = session;
        if (session) session->set_remote_sync_request_handler([this](const QString& peerId) {
            handleRemoteSyncRequest(peerId);
        });
    }
    if (session == m_stoppedSession) return;
    if (m_stoppedSession) {
        m_stoppedSession->set_remote_bootstrap_request_handler({});
        m_stoppedSession->set_stopped_bootstrap_observer({});
    }
    m_stoppedSession = session;
    if (!session) return;
    session->set_remote_bootstrap_request_handler([this, session](const protocol::BootstrapMessage& prepare, QString* error) {
        if (!session || m_shuttingDown || !m_isStopped || !m_isStopped() || !m_sourceDir || !m_instanceName) {
            if (error) *error = QStringLiteral("desktop_not_stopped");
            return false;
        }
        const auto root = m_sourceDir();
        const auto job = QString::fromStdString(prepare.job_id);
        const QPointer<TavernRunner> runner(m_runner);
        const auto status = runner ? runner->status() : TavernStatus{};
        const auto current = [this, session, runner, status, root] {
            if (!session || !m_dialog || session != m_dialog->authenticatedSession() ||
                m_shuttingDown || !m_isStopped || !m_isStopped() || !m_sourceDir ||
                !sameWholeScopePath(QString::fromStdString(path_to_utf8(m_sourceDir())),
                                    QString::fromStdString(path_to_utf8(root))) ||
                m_runner != runner) return false;
            const auto now = runner ? runner->status() : TavernStatus{};
            return now.generation == status.generation && now.intent_version == status.intent_version;
        };
        BootstrapApprovalRequest request;
        request.requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        request.jobId = job; request.peerId = session->peer_id();
        const QString friendlyName = m_dialog ? m_dialog->device_name().trimmed() : QString();
        request.peerName = friendlyName.isEmpty() ? QStringLiteral("已配对手机") : friendlyName;
        request.instanceName = m_instanceName(); request.sourceDirectory = QString::fromStdString(path_to_utf8(root));
        const bool accepted = requestBootstrapApproval(request,
            [session, current, job] { return current() && session->bootstrap_request_pending(job); },
            [this, session, prepare, root, job, current] {
                if (!current()) return;
                m_stoppedCurrent = current;
                m_stoppedJob = job;
                m_stoppedLease = std::make_shared<std::atomic_bool>(true);
                const auto lease = m_stoppedLease;
                session->set_stopped_bootstrap_observer([this, job](const QString& phase, bool ok, const QString& detail, int progress) {
                    if (job != m_stoppedJob) return;
                    const auto message = detail.isEmpty()
                        ? (phase == QStringLiteral("transferring") ? QStringLiteral("正在向手机传输资料")
                           : phase == QStringLiteral("complete") ? QStringLiteral("初始化完成") : detail)
                        : detail;
                    const int resolvedProgress = phase == QStringLiteral("complete") ? 100
                        : (phase == QStringLiteral("capturing") && progress <= 0) ? -1 : progress;
                    const bool finished = !ok || phase == QStringLiteral("complete");
                    if (finished) {
                        m_stoppedLease->store(false);
                        m_stoppedJob.clear(); m_stoppedLease.reset(); m_stoppedCurrent = {};
                    }
                    emit bootstrapStateChanged({job, phase, message, resolvedProgress});
                    if (finished) {
                        emit bootstrapFinished(job, ok, ok ? QString{} : QStringLiteral("capture_failed"), detail);
                        if (ok && phase == QStringLiteral("complete") && m_stoppedSession &&
                            m_profile.scope.kind != core::ScopeKind::kTavernOnly) {
                            if (!m_extrasSync) {
                                m_extrasSync = std::make_unique<AttachedExtrasSync>(this);
                            }
                            m_extrasSync->start(*m_stoppedSession, m_profile,
                                                [this](int uploaded, int downloaded, const QString& err) {
                                                    if (!err.isEmpty()) {
                                                        qWarning("Bootstrap AttachedExtrasSync warning: %s", qPrintable(err));
                                                    } else if (uploaded > 0 || downloaded > 0) {
                                                        if (auto* host = qobject_cast<QWidget*>(parent())) {
                                                            ToastHost::show(
                                                                host,
                                                                QStringLiteral("附加目录已同步"),
                                                                QStringLiteral("初始化后已同步附加文件（上传 %1，下载 %2）")
                                                                    .arg(uploaded)
                                                                    .arg(downloaded),
                                                                ToastTone::kSuccess);
                                                        }
                                                    }
                                                });
                        }
                    }
                });
                QString detail;
                if (!session->start_stopped_bootstrap_capture(prepare, QString::fromStdString(path_to_utf8(root)),
                    [lease] { return lease->load(); }, &detail)) {
                    m_stoppedJob.clear(); m_stoppedLease.reset(); m_stoppedCurrent = {};
                    session->cancel_stopped_bootstrap(job);
                    emit bootstrapStateChanged({job, QStringLiteral("failed"), detail, 0});
                    emit bootstrapFinished(job, false, detail, detail);
                } else {
                    emit bootstrapStateChanged({job, QStringLiteral("capturing"), QStringLiteral("正在扫描并准备资料"), -1});
                }
            }, [session, job] { if (session) session->cancel_stopped_bootstrap(job); });
        if (accepted && error) *error = QStringLiteral("waiting_desktop_approval");
        return accepted;
    });
}

bool NativeConnectionCoordinator::requestBootstrapApproval(const BootstrapApprovalRequest& request,
    std::function<bool()> current, std::function<void()> approved, std::function<void()> cancelled) {
    if (request.requestId.isEmpty() || request.jobId.isEmpty() || !current || !approved ||
         !cancelled || !m_bootstrapApproval.requestId.isEmpty() || !m_stoppedJob.isEmpty() || m_shuttingDown ||
        (m_wholeLease && m_wholeLease->load()) || m_pairedIncomingPending) return false;
    if (!current()) return false;
    m_bootstrapApproval = request;
    m_bootstrapApprovalCurrent = std::move(current);
    m_bootstrapApproved = std::move(approved);
    m_bootstrapCancelled = std::move(cancelled);
    emit bootstrapStateChanged({request.jobId, QStringLiteral("waiting_desktop_approval"), {}, -1});
    QTimer::singleShot(60000, this, [this, id = request.requestId] {
        if (m_bootstrapApproval.requestId == id) rejectBootstrap(id);
    });
    emit bootstrapApprovalRequested(request);
    return true;
}
void NativeConnectionCoordinator::approveBootstrap(const QString& requestId) {
    if (requestId.isEmpty() || requestId != m_bootstrapApproval.requestId) return;
    if (!m_bootstrapApprovalCurrent || !m_bootstrapApprovalCurrent()) {
        rejectBootstrap(requestId); return;
    }
    auto approved = std::move(m_bootstrapApproved);
    m_bootstrapApproval = {};
    m_bootstrapApprovalCurrent = {};
    m_bootstrapCancelled = {};
    if (approved) approved();
}
void NativeConnectionCoordinator::rejectBootstrap(const QString& requestId) {
    if (requestId.isEmpty() || requestId != m_bootstrapApproval.requestId) return;
    cancelBootstrap(m_bootstrapApproval.jobId);
}
void NativeConnectionCoordinator::cancelBootstrap(const QString& jobId) {
    if (!jobId.isEmpty() && jobId == m_stoppedJob) {
        if (m_stoppedLease) m_stoppedLease->store(false);
        const auto job = jobId;
        if (m_stoppedSession) m_stoppedSession->cancel_stopped_bootstrap(job);
        if (m_stoppedJob == job) {
            m_stoppedJob.clear(); m_stoppedLease.reset(); m_stoppedCurrent = {};
            emit bootstrapStateChanged({job, QStringLiteral("cancelled"), {}, 0});
            emit bootstrapFinished(job, false, QStringLiteral("cancelled"), QStringLiteral("初始化已取消"));
        }
        return;
    }
    if (jobId.isEmpty() || jobId != m_bootstrapApproval.jobId) return;
    const QString job = jobId;
    auto cancelled = std::move(m_bootstrapCancelled);
    m_bootstrapApproval = {};
    m_bootstrapApproved = {};
    m_bootstrapApprovalCurrent = {};
    if (cancelled) cancelled();
    emit bootstrapStateChanged({job, QStringLiteral("cancelled"), {}, 0});
    emit bootstrapFinished(job, false, QStringLiteral("cancelled"), QStringLiteral("初始化已取消"));
}
NativeConnectionCoordinator::~NativeConnectionCoordinator() {
    if (m_stoppedLease) m_stoppedLease->store(false);
    if (m_stoppedSession) {
        m_stoppedSession->set_remote_bootstrap_request_handler({});
        m_stoppedSession->set_stopped_bootstrap_observer({});
    }
    if (m_remoteSyncSession) {
        m_remoteSyncSession->set_remote_sync_request_handler({});
    }
    QObject::disconnect(m_ownerDestroyed);
    m_completion = {};
    if (m_wholeLease) m_wholeLease->store(false);
    m_wholeJob.reset();
    if (m_wholeRunner && !m_wholeMaintenance.isEmpty())
        m_wholeRunner->release_maintenance_owner(m_wholeMaintenance,{});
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
                this, &NativeConnectionCoordinator::pairedDevicesChanged);
        connect(m_dialog, &NativeConnectionDialog::sessionAuthorityChanged, this, [this] {
            refreshLeases();
            updatePairedSyncView();
        });
        connect(m_dialog, &NativeConnectionDialog::connectionStateChanged,
                this, [this] { refreshLeases(); updatePairedSyncView(); });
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
#if defined(STSYNC_ENABLE_PAIRED_WHOLE)
    if (page && !verification::is_offline()) page->setPairedSyncHandlers({
        [this]{startWhole();}, [this]{cancelWhole();}, [this]{startWhole();},
        [this](const auto& task,const auto& choices){if(m_wholeJob)m_wholeJob->choose(task,choices);}
    });
#endif
    updatePairedSyncView();
}

QVector<PairedDeviceEntry> NativeConnectionCoordinator::pairedDevices() const {
    QVector<PairedDeviceEntry> result;
    NativeIdentity identity;
    QString error;
    if (!load_native_identity(m_identityPath, &identity, &error)) {
        return result;
    }
    QString activePeer;
    if (m_dialog != nullptr) {
        if (NativeSession* session = m_dialog->authenticatedSession()) {
            activePeer = session->peer_id();
        }
    }
    QSettings settings(m_identityPath + QStringLiteral(".connections.ini"), QSettings::IniFormat);
    for (auto it = identity.peers.cbegin(); it != identity.peers.cend(); ++it) {
        const QString peerId = it.key();
        const QString alias = settings.value(peerId + QStringLiteral("/alias")).toString().trimmed();
        const QString rawName =
            settings.value(peerId + QStringLiteral("/name"), QStringLiteral("已配对设备")).toString().trimmed();
        const QString host = settings.value(peerId + QStringLiteral("/host")).toString().trimmed();
        const int port = settings.value(peerId + QStringLiteral("/port"), 0).toInt();
        const QString lastSeen = settings.value(peerId + QStringLiteral("/last_seen")).toString().trimmed();

        PairedDeviceEntry entry;
        entry.peerId = peerId;
        entry.rawName = rawName.isEmpty() ? QStringLiteral("已配对设备") : rawName;
        entry.alias = alias;
        entry.displayName = alias.isEmpty() ? entry.rawName : alias;
        entry.lastAddress = (!host.isEmpty() && port > 0)
                                ? QStringLiteral("%1:%2").arg(host).arg(port)
                                : host;
        entry.lastSeen = lastSeen;
        entry.connected = (!activePeer.isEmpty() && activePeer == peerId);
        result.push_back(std::move(entry));
    }
    return result;
}

void NativeConnectionCoordinator::renamePairedDevice(const QString& peerId) {
    if (peerId.isEmpty()) return;
    dialog()->rename_peer(peerId);
    emit pairedDevicesChanged();
}

void NativeConnectionCoordinator::removePairedDevice(const QString& peerId, const QString& displayName) {
    if (peerId.isEmpty()) return;
    dialog()->remove_paired_peer(peerId, displayName);
    emit pairedDevicesChanged();
}

void NativeConnectionCoordinator::openFileTransferForPeer(const QString& peerId) {
    if (peerId.isEmpty()) return;
    dialog()->open_file_transfer_for_peer(peerId);
}

void NativeConnectionCoordinator::handleRemoteSyncRequest(const QString& peerId) {
    if (m_shuttingDown) return;
    emit remoteSyncRequested(peerId);
#if defined(STSYNC_ENABLE_PAIRED_WHOLE)
    if (m_wholeJob || m_wholeStopTimer) {
        ToastHost::show(&m_window, QStringLiteral("双向同步正在进行中"), QString(), ToastTone::kInfo);
        if (m_pairedSyncPage != nullptr) {
            m_pairedSyncPage->openPairedSyncDialog();
        }
        return;
    }
    ToastHost::show(&m_window, QStringLiteral("收到手机同步请求"),
                    QStringLiteral("正在启动双向同步…"), ToastTone::kInfo);
    if (m_pairedSyncPage != nullptr) {
        m_pairedSyncPage->openPairedSyncDialog();
    }
    startWhole();
#else
    Q_UNUSED(peerId);
    ToastHost::show(&m_window, QStringLiteral("收到手机同步请求"),
                    QStringLiteral("当前版本未启用双向同步。"), ToastTone::kWarning);
#endif
}

void NativeConnectionCoordinator::updatePairedSyncView() {
    if (!m_pairedSyncPage || verification::is_offline()) return;
    PairedSyncViewState view;
    if (auto* session = wholeSyncSession()) {
        if (m_wholeJob && m_wholeSession==session) return;
        view.phase=PairedSyncPhase::kReady; view.canStart=true;
        m_pairedSyncPage->setPairedSyncView(view); return;
    }
    // Do not offer live sync when either build does not support it.
    if (m_dialog && m_dialog->authenticated()) view.message = QStringLiteral("双向同步尚未就绪");
    m_pairedSyncPage->setPairedSyncView(view);
}

NativeSession* NativeConnectionCoordinator::wholeSyncSession() const {
#if defined(STSYNC_ENABLE_PAIRED_WHOLE)
    auto* session = m_dialog ? m_dialog->authenticatedSession() : nullptr;
    if (!m_shuttingDown && session && session->peer_can(protocol::capability::kPairedWhole))
        return session;
#endif
    return nullptr;
}

void NativeConnectionCoordinator::invalidateWholeLease() {
    if (m_wholeLease) m_wholeLease->store(false);
    if (m_wholeRunner) m_wholeRelease = true;
}

void NativeConnectionCoordinator::revokeWholeLease(bool sessionChanged) {
    const bool wasActive = m_wholeLease && m_wholeLease->load();
    invalidateWholeLease();
    if (!wasActive || !m_wholeJob) return;
    const auto phase = m_wholeJob->phase();
    if (phase != PairedSyncPhase::kChecking && phase != PairedSyncPhase::kApplying &&
        phase != PairedSyncPhase::kConflicts) return;
    if (sessionChanged) m_wholeJob->connectionLost();
    else m_wholeJob->cancel(QStringLiteral("同步范围已变化"));
}

void NativeConnectionCoordinator::refreshWholeLease() {
#if defined(STSYNC_ENABLE_PAIRED_WHOLE)
    if (m_wholeLease && m_wholeLease->load()) {
        const bool sessionChanged = !m_wholeSession || m_wholeSession != wholeSyncSession();
        if (sessionChanged || !m_wholeRunner || m_runner != m_wholeRunner ||
            !m_wholeRunner->owns_maintenance(m_wholeMaintenance) ||
            !m_runner->spec() || m_runner->busy() || m_runner->start_pending() || m_runner->stop_pending() ||
            m_wholeUnfiltered != AppSettings::instance().fullUnfilteredSync()) {
            revokeWholeLease(sessionChanged);
        } else {
            const auto state = m_runner->status();
            const auto& spec = *m_runner->spec();
            const auto root = canonicalWholeDataRoot(spec.instance_directory, spec.data_directory);
            if (state.state != InstanceState::kStopped || state.process_live || state.service_reachable ||
                state.generation != m_wholeGeneration || state.intent_version != m_wholeIntent ||
                QString::fromStdString(spec.instance_id) != m_wholeInstance ||
                !sameWholeScopePath(root, m_wholeRoot)) {
                revokeWholeLease();
            }
        }
    }
    if (m_wholeRelease && m_wholeRunner && (!m_wholeJob || !m_wholeJob->localWriterBusy())) {
        invalidateWholeLease();
        auto runner = m_wholeRunner;
        auto owner = std::move(m_wholeMaintenance);
        m_wholeMaintenance.clear();
        m_wholeRunner.clear();
        m_wholeRelease = false;
        if (!owner.isEmpty()) runner->release_maintenance_owner(owner, {});
    }
#endif
}
void NativeConnectionCoordinator::startWhole() {
#if defined(STSYNC_ENABLE_PAIRED_WHOLE)
    if (m_wholeStopTimer || (m_wholeJob && (m_wholeJob->localWriterBusy() ||
        m_wholeJob->phase() == PairedSyncPhase::kChecking || m_wholeJob->phase() == PairedSyncPhase::kApplying ||
        m_wholeJob->phase() == PairedSyncPhase::kConflicts))) return;
    auto* session = wholeSyncSession();
    const auto denied=[this](QString message) {
        if(!m_wholeTaskId.isEmpty()) {
            emit pairedSyncTaskUpdated(m_wholeTaskId, QStringLiteral("failed"), message, true, false, false);
        }
        if(m_pairedSyncPage){PairedSyncViewState v;v.phase=PairedSyncPhase::kBlocked;
            v.message=std::move(message);m_pairedSyncPage->setPairedSyncView(v);}
    };
    if(!session||
       m_generation||!m_runner||!m_runner->spec()||!verification::network_allowed()){
        denied(QStringLiteral("同步连接尚未就绪"));return;
    }
    auto stopped=[this]{
        if(!m_runner||!m_runner->spec()||m_runner->busy()||m_runner->start_pending()||m_runner->stop_pending())return false;
        auto state=m_runner->status(); return state.state==InstanceState::kStopped&&
            !state.process_live&&!state.service_reachable&&m_runner->spec()->port!=0;
    };
    const auto showChecking=[this](QString phase, QString message) {
        if(!m_wholeTaskId.isEmpty()) {
            emit pairedSyncTaskUpdated(m_wholeTaskId, phase, message, false, false, false);
        }
        if(m_pairedSyncPage){
            PairedSyncViewState v;
            v.phase=PairedSyncPhase::kChecking;
            v.message=std::move(message);
            v.canCancel=true;
            m_pairedSyncPage->setPairedSyncView(v);
        }
    };
    const QPointer<TavernRunner> expectedRunner(m_runner);
    const auto spec = *m_runner->spec();
    const auto expectedRoot = canonicalWholeDataRoot(spec.instance_directory, spec.data_directory);
    if (expectedRoot.isEmpty()) {
        denied(QStringLiteral("资料目录无法安全使用")); return;
    }
    const auto launchAfterStopped=[this,denied,showChecking,stopped,expectedRunner,expectedRoot,spec](QPointer<NativeSession> same) {
        if(!same||same!=wholeSyncSession()||m_generation||!expectedRunner||m_runner!=expectedRunner||!m_runner->spec()) {
            denied(QStringLiteral("同步连接已变化，请重试")); return;
        }
        if(!stopped()||!m_runner->can_reconfigure()||
           m_runner->spec()->instance_id!=spec.instance_id||
           !sameWholeScopePath(canonicalWholeDataRoot(m_runner->spec()->instance_directory,
                                                       m_runner->spec()->data_directory),
                               expectedRoot)) {
            denied(QStringLiteral("酒馆尚未完全停止，请稍后重试")); return;
        }
        refreshWholeLease();
        if(!m_wholeJob||!m_wholeLease||!m_wholeLease->load()){
            const auto now=m_runner->status();
            const auto& root = expectedRoot;
            const auto instance=QString::fromStdString(spec.instance_id);
            const auto privateRoot=QDir(QFileInfo(m_identityPath).absolutePath()).filePath(QStringLiteral("whole-sync"));
            PairedWholeScopeStore grants(privateRoot);
            QString error;
            auto saved=grants.resolve(same->peer_id(),instance,root,&error);
            if(!saved&&grants.grant(same->peer_id(),instance,root,&error))
                saved=grants.resolve(same->peer_id(),instance,root,&error);
            if(!saved){
                denied(error.isEmpty()
                           ? QStringLiteral("同步范围不可用")
                           : QStringLiteral("同步范围不可用：%1").arg(error));
                return;
            }
            m_wholeMaintenance=m_runner->acquire_maintenance_owner();
            if(m_wholeMaintenance.isEmpty()){denied(QStringLiteral("酒馆正在处理操作"));return;}
            m_wholeRunner=m_runner;
            if(m_wholeLease)m_wholeLease->store(false);
            m_wholeLease=std::make_shared<std::atomic_bool>(true);
            m_wholeGeneration=now.generation;m_wholeIntent=now.intent_version;
            m_wholeInstance=instance;m_wholeRoot=root;m_wholeSession=same;
            m_wholeUnfiltered = AppSettings::instance().fullUnfilteredSync();
            auto flag=m_wholeLease;auto pin=saved->pinnedRoot;
            const auto rooted=path_from_utf8(root.toStdString()).lexically_normal();
            if(!m_wholeJob)m_wholeJob=std::make_unique<PairedWholeJob>();
            if(!m_wholeJob->attach(*same,{saved->mappingId.toStdString(),saved->rootId.toStdString(),
                root.toStdString(),QDir(privateRoot).filePath(saved->mappingId),
                m_wholeUnfiltered,
                [flag,pin,rooted]{return flag->load()&&pin&&pin->matches(rooted);}},[this](const auto& view){
                    if(m_dialog)m_dialog->holdPairedSyncStage(view.phase==PairedSyncPhase::kChecking||
                        view.phase==PairedSyncPhase::kApplying||view.phase==PairedSyncPhase::kConflicts);
                    if(view.phase==PairedSyncPhase::kChecking||view.phase==PairedSyncPhase::kApplying||
                       view.phase==PairedSyncPhase::kConflicts)m_wholeRelease=!m_wholeLease->load();
                    else if(view.phase==PairedSyncPhase::kCompleted||view.phase==PairedSyncPhase::kBlocked||
                            view.phase==PairedSyncPhase::kRetry)m_wholeRelease=true;
                    if(!m_wholeTaskId.isEmpty()) {
                        QString phaseStr;
                        bool done = false, ok = false, cancelled = false;
                        switch (view.phase) {
                        case PairedSyncPhase::kChecking: phaseStr = QStringLiteral("checking"); break;
                        case PairedSyncPhase::kConflicts: phaseStr = QStringLiteral("conflicts"); break;
                        case PairedSyncPhase::kApplying: phaseStr = QStringLiteral("applying"); break;
                        case PairedSyncPhase::kCompleted:
                            phaseStr = QStringLiteral("complete");
                            done = true;
                            ok = true;
                            AppSettings::instance().setLastSyncEpochSecs(QDateTime::currentSecsSinceEpoch());
                            if (m_wholeSession && m_profile.scope.kind != core::ScopeKind::kTavernOnly) {
                                if (!m_extrasSync) {
                                    m_extrasSync = std::make_unique<AttachedExtrasSync>(this);
                                }
                                m_extrasSync->start(*m_wholeSession, m_profile,
                                                    [this](int uploaded, int downloaded, const QString& err) {
                                                        if (!err.isEmpty()) {
                                                            qWarning("AttachedExtrasSync warning: %s", qPrintable(err));
                                                        } else if ((uploaded > 0 || downloaded > 0)) {
                                                            if (auto* host = qobject_cast<QWidget*>(parent())) {
                                                                ToastHost::show(
                                                                    host,
                                                                    QStringLiteral("附加目录已同步"),
                                                                    QStringLiteral("上传 %1 个文件，下载 %2 个文件").arg(uploaded).arg(downloaded),
                                                                    ToastTone::kSuccess);
                                                            }
                                                        }
                                                    });
                            }
                            break;
                        case PairedSyncPhase::kRetry:
                        case PairedSyncPhase::kBlocked:
                            phaseStr = QStringLiteral("failed");
                            done = true;
                            cancelled = view.message.contains(QStringLiteral("ST-E2003"));
                            break;
                        default: break;
                        }
                        if (!phaseStr.isEmpty()) {
                            const QString msg = !view.message.isEmpty() ? view.message
                                : (ok ? QStringLiteral("双向同步已完成") : QString());
                            emit pairedSyncTaskUpdated(m_wholeTaskId, phaseStr, msg, done, ok, cancelled);
                        }
                    }
                    if(m_pairedSyncPage)m_pairedSyncPage->setPairedSyncView(view);
                })){m_wholeRelease=true; denied(QStringLiteral("同步范围已变化"));return;}
        }
        m_wholeRelease=false;
        showChecking(QStringLiteral("checking"), QStringLiteral("正在停止手机酒馆并检查同步内容…"));
        if(!m_wholeJob->retry()&&!m_wholeJob->start())m_wholeRelease=true;
    };

    const QPointer<NativeSession> same(session);
    refreshWholeLease();
    if(!same||same!=wholeSyncSession()) {
        denied(QStringLiteral("同步连接已变化（ST-E1001）"));
        return;
    }
    ++m_wholeStopGeneration;
    if (m_wholeTaskId.isEmpty() || !m_wholeJob || m_wholeJob->phase() == PairedSyncPhase::kCompleted ||
        m_wholeJob->phase() == PairedSyncPhase::kReady || m_wholeJob->phase() == PairedSyncPhase::kUnavailable) {
        m_wholeTaskId = QStringLiteral("paired-sync:%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces).left(8));
    }
    if(stopped() && m_runner->can_reconfigure()){
        launchAfterStopped(same);
        return;
    }
    const quint64 stopGen = m_wholeStopGeneration;
    auto* waitTimer = new QTimer(this);
    m_wholeStopTimer = waitTimer;
    waitTimer->setInterval(250);
    auto ticks = std::make_shared<int>(0);
    connect(waitTimer, &QTimer::timeout, this, [this, waitTimer, stopGen, ticks, same, stopped, denied, launchAfterStopped]() {
        if (stopGen != m_wholeStopGeneration) {
            waitTimer->stop(); waitTimer->deleteLater();
            return;
        }
        ++(*ticks);
        if(!same || same != wholeSyncSession()) {
            waitTimer->stop(); waitTimer->deleteLater();
            if (m_wholeStopTimer == waitTimer) m_wholeStopTimer.clear();
            denied(QStringLiteral("同步连接已断开（ST-E1001）"));
            return;
        }
        if(stopped() && m_runner && m_runner->can_reconfigure()) {
            waitTimer->stop(); waitTimer->deleteLater();
            if (m_wholeStopTimer == waitTimer) m_wholeStopTimer.clear();
            launchAfterStopped(same);
            return;
        }
        if(*ticks >= 120) {
            waitTimer->stop(); waitTimer->deleteLater();
            if (m_wholeStopTimer == waitTimer) m_wholeStopTimer.clear();
            denied(QStringLiteral("等待电脑酒馆停止超时，请手动停止后重试（ST-E1002）"));
        }
    });
    waitTimer->start();
    showChecking(QStringLiteral("stopping"), QStringLiteral("正在自动停止电脑酒馆…"));
    if (m_wholeStopTimer == waitTimer && expectedRunner && !expectedRunner->stop_pending()) {
        expectedRunner->request_stop(true, 8000);
    }
#endif
}

void NativeConnectionCoordinator::cancelWhole() {
#if defined(STSYNC_ENABLE_PAIRED_WHOLE)
    const bool wasWaitingStop = m_wholeStopTimer != nullptr;
    ++m_wholeStopGeneration;
    if (m_wholeStopTimer) {
        m_wholeStopTimer->stop();
        m_wholeStopTimer->deleteLater();
        m_wholeStopTimer.clear();
    }
    if (wasWaitingStop) {
        const QString msg = QStringLiteral("操作已取消（ST-E2003）");
        if (!m_wholeTaskId.isEmpty()) {
            emit pairedSyncTaskUpdated(m_wholeTaskId, QStringLiteral("cancelled"), msg, true, false, true);
        }
        if (m_pairedSyncPage) {
            PairedSyncViewState v;
            v.phase = PairedSyncPhase::kRetry;
            v.message = msg;
            m_pairedSyncPage->setPairedSyncView(v);
        }
        return;
    }
    if (m_wholeJob) m_wholeJob->cancel();
#endif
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
    if (m_wholeStopTimer) cancelWhole();
    revokeWholeLease();
    if (m_stoppedLease) cancelBootstrap(m_stoppedJob);
    if (!m_bootstrapApproval.requestId.isEmpty()) cancelBootstrap(m_bootstrapApproval.jobId);
    if(m_dialog)m_dialog->invalidateCaptureAuthorization();
    if (m_runner && m_runner != runner) {
        disconnect(m_runner, &TavernRunner::state_changed, this, nullptr);
        disconnect(m_runner, &TavernRunner::operation_finished, this, nullptr);
        disconnect(m_runner, &TavernRunner::maintenance_changed, this, nullptr);
    }
    const bool runnerChanged = (m_runner != runner);
    m_profile = profile; m_runner = runner; m_contextPending = true;
    if (runnerChanged && m_runner) {
        connect(m_runner, &TavernRunner::state_changed, this,
                &NativeConnectionCoordinator::refreshLeases);
        connect(m_runner, &TavernRunner::operation_finished, this,
                &NativeConnectionCoordinator::refreshLeases);
        connect(m_runner, &TavernRunner::maintenance_changed, this,
                &NativeConnectionCoordinator::refreshLeases);
    }
    refreshLeases();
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
    m_shuttingDown = true;
    if (m_wholeStopTimer) cancelWhole();
    invalidateWholeLease();
    refreshLeases();
    if(m_wholeJob)m_wholeJob->detach();
    cancelPairedIncoming();
    if (m_dialog) m_dialog->beginApplicationExit();
}
void NativeConnectionCoordinator::resumeAfterCancelledExit() {
    m_shuttingDown = false;
    if (m_dialog) m_dialog->resumeAfterCancelledExit();
    applyPendingContext();
}
}  // namespace stsync::desktop
