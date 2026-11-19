#include "runtime/capture_diagnostic.hpp"
#include "runtime/managed_live_source_hold.hpp"
#include "runtime/helper_capture_channel.hpp"
#include <QThread>
#include <QDir>
#include <QFile>
#include "runtime/app_state_paths.hpp"
#include "runtime/verified_managed_candidate.hpp"
#include <limits>
#include <algorithm>
#include <QUuid>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>

namespace stsync::desktop {
class ManagedLiveSourceHold::CaptureSeal final {
    friend class ManagedLiveSourceHold;
    friend class NativeBootstrapSource;
    NativeShareMapping mapping;
    QJsonObject prepare;
    QString snapshot, browser_digest, snapshot_point_digest;
    std::string source_binding;
    snapshot::SourceDirectoryIdentity source_identity;
    std::chrono::steady_clock::time_point completed_at, original_deadline, copy_deadline;
    std::shared_ptr<const NativeShareStore> grants;
    std::atomic_bool revoked{false};
};
ManagedLiveSourceHold::ManagedLiveSourceHold(TavernRunner& runner, TaskController& tasks, QObject* parent,
        std::shared_ptr<detail::VssIntentAdmission> recovery_guard)
    : QObject(parent), m_runner(&runner), m_tasks(&tasks), m_monitor(this), m_recovery_guard(std::move(recovery_guard)) {
    connect(&runner, &TavernRunner::operation_finished, this,
        [this](const QString& operation, const QString& error) { completed(operation, error); });
    connect(&runner, &QObject::destroyed, this, [this] { m_runner = nullptr; cancel(); });
    connect(&tasks, &QObject::destroyed, this, [this] { m_tasks = nullptr; cancel(); });
    connect(&tasks, &TaskController::finished, this, [this](const QString& id, const TaskController::Outcome&) {
        if (id == m_reservation) cancel();
    });
    m_monitor.setInterval(100);
    connect(&m_monitor, &QTimer::timeout, this, [this] {
        if(m_failureRecovery){
            const auto permit=m_recoveryMapping&&m_recoveryGrants?m_recoveryGrants->authorize(m_recoveryMapping->peer,nullptr):nullptr;
            const bool revoked=!m_runner||!m_tasks||!m_tasks->owns(m_reservation)||(m_cancel&&m_cancel->load())||
                !permit||!same_native_share_grant(permit->mapping(),*m_recoveryMapping)||!m_runner->m_spec||
                m_runner->m_specRevision!=m_restartSpecRevision||m_runner->m_queuedStop;
            if(revoked){
                if(m_runner&&m_runner->m_cancel)m_runner->m_cancel->store(true);
                if(!m_runner||!m_runner->busy())restart_attention(QStringLiteral("恢复授权或运行意图已变化，源实例未继续恢复。"));
            }
            return;
        }
        if(m_phase==Phase::Sealed||m_phase==Phase::SnapshotCopy) {
            const auto permit=m_seal&&m_seal->grants ? m_seal->grants->authorize(m_seal->mapping.peer,nullptr) : nullptr;
            if(!m_seal || m_seal->revoked || (m_cancel&&m_cancel->load()) ||
               (m_phase==Phase::SnapshotCopy && std::chrono::steady_clock::now()>=m_seal->copy_deadline) || !permit ||
               !same_native_share_grant(permit->mapping(),m_seal->mapping))cancel();
            return;
        }
        if (!owns() || (m_cancel && m_cancel->load()) ||
            (m_phase == Phase::Observed && !m_runner->private_live_observed())) cancel();
    });
}
ManagedLiveSourceHold::~ManagedLiveSourceHold() { cancel(); }
bool ManagedLiveSourceHold::owns() const {
    return QThread::currentThread() == thread() && m_runner && m_tasks &&
        !m_reservation.isEmpty() && m_tasks->owns(m_reservation) &&
        m_runner->m_privateLive && m_runner->m_privateLive->owner == m_owner &&
        m_runner->owns_maintenance(m_owner);
}
bool ManagedLiveSourceHold::begin(const QString& job, const QString& user,
        std::shared_ptr<const NativeShareStore> grants, const QString& peer, std::uint32_t timeout_ms) {
    if (QThread::currentThread() != thread() || m_phase != Phase::Idle || !m_runner || !m_tasks ||
        m_runner->thread() != thread() || m_tasks->thread() != thread()) return false;
    const QString reservation = "live-source-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!m_tasks->reserve_external(reservation)) return false;
    m_reservation = reservation;
    m_cancel = m_tasks->cancellation_token();
    if (!m_runner->request_granted_private_live_drain(job, user, std::move(grants), peer, timeout_ms)) {
        m_phase = Phase::Invalidated; release(); return false;
    }
    m_owner = m_runner->m_privateLive->owner;
    if(m_runner->m_spec&&m_runner->m_record&&m_runner->m_intent.wants_running()){
        m_restartInstance=QString::fromStdString(m_runner->m_spec->instance_id);
        m_restartUser=user;m_restartSpecRevision=m_runner->m_specRevision;
        m_restartGeneration=m_runner->m_record->generation;m_restartIntentVersion=m_runner->m_intent.intent_version;
    }
    m_phase = Phase::Draining;
    m_monitor.start();
    return true;
}
bool ManagedLiveSourceHold::observed() const {
    return m_phase == Phase::Observed && owns() && !(m_cancel && m_cancel->load()) &&
        m_runner->private_live_observed();
}
bool ManagedLiveSourceHold::recheck() {
    if (!observed()) { cancel(); return false; }
    m_phase = Phase::Rechecking;
    if (!m_runner->request_private_live_observation()) { cancel(); return false; }
    return true;
}
void ManagedLiveSourceHold::completed(const QString& operation, const QString& error) {
    if(m_restartStopping||m_restartStarting){finish_source_restart(operation,error);return;}
    if (operation != "private-drain" && operation != "private-observe") return;
    if (m_phase != Phase::Draining && m_phase != Phase::Rechecking) return;
    // Preserve a host-resolved identity even when later capture work fails.
    if (operation == "private-drain" && m_runner && m_runner->m_privateLive && !m_runner->m_privateLive->user.isEmpty())
        m_restartUser = m_runner->m_privateLive->user;
    if (!error.isEmpty() || !owns() || (m_cancel && m_cancel->load()) || !m_runner->private_live_observed()) {
        m_failure_detail = error;
        cancel(); return;
    }
    m_phase = Phase::Observed;
    if(operation=="private-observe"&&!m_seal_recheck_binding.empty()&&
       m_runner->m_privateLive->sequence>m_seal_recheck_sequence&&
       helper_capture_current(m_seal_recheck_binding))m_seal_recheck_complete=true;
}
std::string ManagedLiveSourceHold::helper_capture_binding() const {
    // No cross-thread reads of the held job. The controller must dispatch to
    // this QObject's owner thread, never invoke this from the native helper.
    if (QThread::currentThread() != thread() || !observed()) return {};
    const auto& live = *m_runner->m_privateLive;
    if (!live.grants || !live.grant || !live.source_directory) return {};
    const QJsonArray fields{QStringLiteral("stsync-held-capture-v1"), live.owner,
        live.job, live.user, live.grant_epoch, live.page, live.stored,
        QString::number(live.spec_revision), QString::number(live.generation),
        m_reservation, live.grant->peer};
    return QCryptographicHash::hash(QJsonDocument(fields).toJson(QJsonDocument::Compact),
        QCryptographicHash::Sha256).toHex().toStdString();
}
std::optional<std::chrono::steady_clock::time_point> ManagedLiveSourceHold::helper_capture_deadline(const std::string& binding) const {
    if(!helper_capture_current(binding))return {};
    return m_runner->m_privateLive->deadline;
}
std::optional<QByteArray> ManagedLiveSourceHold::helper_browser_state(const std::string& binding) const {
    if(!helper_capture_current(binding)) return {};
    const auto& bytes=m_runner->m_privateLive->browser_state;
    if(bytes.isEmpty() || bytes.size()>8*1024*1024) return {};
    return bytes;
}
std::shared_ptr<ManagedSnapshotVerifier> ManagedLiveSourceHold::helper_program_verifier(const std::string& binding) const {
    if(!helper_capture_current(binding)||!m_runner->m_privateLive->capture_candidate)return {};
    return m_runner->m_privateLive->capture_candidate->snapshot_verifier();
}
bool ManagedLiveSourceHold::helper_capture_matches(const NativeShareMapping& mapping,const QJsonObject& prepare) const {
    if(QThread::currentThread()!=thread()||!observed()||!m_runner->m_privateLive->grant)return false;
    const auto& live=*m_runner->m_privateLive;const auto& held=*live.grant;
    return prepare["job_id"].toString()==live.job&&prepare["mapping_id"].toString()==held.mapping_id&&
        prepare["root_id"].toString()==held.root_id&&prepare["source_relative"].toString().isEmpty()&&
        mapping.active&&held.active&&mapping.peer==held.peer&&mapping.mapping_id==held.mapping_id&&
        mapping.root_id==held.root_id&&mapping.root_path==held.root_path&&mapping.authorized_ns==held.authorized_ns&&
        mapping.grant_token==held.grant_token;
}
bool ManagedLiveSourceHold::helper_capture_current(const std::string& expected_binding) const {
    if (expected_binding.size() != 64) return false;
    const auto actual = helper_capture_binding();
    return !actual.empty() && actual == expected_binding;
}
std::optional<snapshot::SourceDirectoryIdentity> ManagedLiveSourceHold::helper_source_identity(
        const std::string& expected_binding) const {
    if (!helper_capture_current(expected_binding)) return {};
    const auto identity = m_runner->m_privateLive->source_directory->native_identity();
    if (!identity || !helper_capture_current(expected_binding)) return {};
    return identity;
}
bool ManagedLiveSourceHold::serve_helper_source_identity(HelperCaptureChannel& channel,
        const std::string& expected_binding) const {
    const auto expected = helper_source_identity(expected_binding);
    if (!expected) { channel.revoke(); return false; }
    return channel.serve_source_identity(*expected, [this, &expected_binding, expected] {
        const auto actual = helper_source_identity(expected_binding);
        return actual && snapshot::same_source_directory_identity(*actual, *expected);
    });
}
bool ManagedLiveSourceHold::serve_helper_capture_check(HelperCaptureChannel& channel,
        const std::string& expected_binding) const {
    if (!helper_capture_current(expected_binding)) { channel.revoke(); return false; }
    return channel.serve_check([this, &expected_binding] {
        return helper_capture_current(expected_binding);
    });
}
bool ManagedLiveSourceHold::request_seal_recheck(const std::string& binding, QString* error) {
    if(!m_seal_recheck_binding.empty())return m_seal_recheck_binding==binding;
    if(!helper_capture_current(binding)) {if(error)*error=QStringLiteral("封存前实际持有窗口已失效。");return false;}
    m_seal_recheck_binding=binding;m_seal_recheck_sequence=m_runner->m_privateLive->sequence;
    m_seal_recheck_complete=false;
    if(!recheck()){if(error)*error=QStringLiteral("封存后最终保存复核无法发起。");return false;}
    return true;
}
bool ManagedLiveSourceHold::seal_recheck_pending(const std::string& binding) const {
    return QThread::currentThread()==thread()&&m_phase==Phase::Rechecking&&m_seal_recheck_binding==binding&&
        owns()&&!(m_cancel&&m_cancel->load());
}
bool ManagedLiveSourceHold::qualify_snapshot_point(const NativeShareMapping& mapping,
        const QJsonObject& prepare,const std::string& binding,
        const snapshot::SourceDirectoryIdentity& identity,const QString& browser_digest,
        std::string_view receipt,QString* error) {
    const auto fail=[&](const QString& why){if(error)*error=why;return false;};
    if(m_seal||!m_seal_recheck_complete||m_seal_recheck_binding!=binding||
       !helper_capture_current(binding)||!helper_capture_matches(mapping,prepare)||
       !m_helper_lifecycle||m_helper_lifecycle->phase()!=HelperLifecycleCustody::Phase::Running||
       !snapshot_point_matches_source(receipt,identity))
        return fail(QStringLiteral("快照点未在原持有窗口内通过来源和最终写者复核。"));
    const auto actual=helper_source_identity(binding);const auto bytes=helper_browser_state(binding);
    if(!actual||!snapshot::same_source_directory_identity(*actual,identity)||!bytes||
       browser_digest!=QStringLiteral("sha256:")+QString::fromLatin1(QCryptographicHash::hash(*bytes,QCryptographicHash::Sha256).toHex())||
       !m_runner->private_live_capture_qualified(error))return false;
    auto seal=std::make_shared<CaptureSeal>();seal->mapping=mapping;seal->prepare=prepare;
    seal->browser_digest=browser_digest;seal->source_binding=binding;seal->source_identity=identity;
    seal->snapshot_point_digest=QString::fromLatin1(QCryptographicHash::hash(
        QByteArray(receipt.data(),static_cast<qsizetype>(receipt.size())),QCryptographicHash::Sha256).toHex());
    seal->original_deadline=m_runner->m_privateLive->deadline;
    seal->copy_deadline=seal->original_deadline+std::chrono::minutes(30)-std::chrono::seconds(30);
    seal->grants=m_runner->m_privateLive->grants;
    m_restartBrowserState=*bytes;
    if(!m_helper_lifecycle->enter_snapshot_copy()||!m_runner->release_private_live_maintenance()){
        cancel();return fail(QStringLiteral("无法将实际快照点交给独立复制生命周期。"));
    }
    m_owner.clear();m_seal=std::move(seal);m_phase=Phase::SnapshotCopy;
    return true;
}
std::shared_ptr<const ManagedLiveSourceHold::CaptureSeal> ManagedLiveSourceHold::seal_capture(
        const QString& snapshot, const NativeShareMapping& mapping, const QJsonObject& prepare,
        const std::string& binding, const snapshot::SourceDirectoryIdentity& identity,
        const QString& browser_digest, std::chrono::steady_clock::time_point completed_at,
        std::chrono::steady_clock::time_point deadline, QString* error) {
    const auto reject=[&](const QString& detail)->std::shared_ptr<const CaptureSeal>{if(error)*error=detail;return {};};
    if(!m_seal||m_phase!=Phase::SnapshotCopy||snapshot.isEmpty()||m_seal->revoked||
       m_seal->source_binding!=binding||m_seal->prepare!=prepare||
       !same_native_share_grant(m_seal->mapping,mapping)||m_seal->browser_digest!=browser_digest||
       !snapshot::same_source_directory_identity(m_seal->source_identity,identity)||
       deadline!=m_seal->original_deadline||completed_at==std::chrono::steady_clock::time_point{}||
       completed_at>=m_seal->copy_deadline||std::chrono::steady_clock::now()>=m_seal->copy_deadline||
       !m_helper_lifecycle||m_helper_lifecycle->phase()!=HelperLifecycleCustody::Phase::Exited||
       !m_helper_lifecycle->process_ended()||(m_cancel&&m_cancel->load()))
        return reject(QStringLiteral("快照复制未完成、快照点资格失效或辅助进程未成功退出。"));
    const auto permit=m_seal->grants?m_seal->grants->authorize(mapping.peer,nullptr):nullptr;
    if(!permit||!same_native_share_grant(permit->mapping(),mapping))return reject(QStringLiteral("复制授权已撤销。"));
    m_seal->snapshot=snapshot;m_seal->completed_at=completed_at;
    m_helper_lifecycle.reset();m_phase=Phase::Sealed;
    QTimer::singleShot(0,this,[this]{restart_sealed_source();});
    return m_seal;
}
bool ManagedLiveSourceHold::restart_binding_current(bool stopped) const {
    const bool sourceReady=m_failureRecovery
        ? (m_phase==Phase::Invalidated&&!m_seal&&m_recoveryMapping.has_value()&&bool(m_recoveryGrants))
        : (m_phase==Phase::Sealed&&m_seal&&!m_seal->revoked);
    if(QThread::currentThread()!=thread()||!sourceReady||
       (m_cancel&&m_cancel->load())||!m_runner||!m_tasks||!m_tasks->owns(m_reservation)||
       m_restartInstance.isEmpty()||!m_runner->m_spec||!m_runner->m_record||
       m_runner->m_specRevision!=m_restartSpecRevision||m_runner->m_spec->instance_id!=m_restartInstance.toStdString()||
       m_runner->m_record->generation!=m_restartGeneration||m_runner->m_queuedStop||m_runner->maintenance()||
       m_restartIntentVersion==std::numeric_limits<std::uint64_t>::max())return false;
    const auto& mapping=m_failureRecovery?*m_recoveryMapping:m_seal->mapping;
    const auto grants=m_failureRecovery?m_recoveryGrants:m_seal->grants;
    const auto permit=grants?grants->authorize(mapping.peer,nullptr):nullptr;
    if(!permit||!same_native_share_grant(permit->mapping(),mapping))return false;
    std::string error;const auto stored=m_runner->m_store.load(m_restartInstance.toStdString(),&error);
    if(!error.empty()||!stored.intent_present||!stored.record||
       stored.record->generation!=m_restartGeneration||
       stored.intent.intent_version!=m_restartIntentVersion+(stopped?1:0)||
       stored.intent.wants_running()==stopped||
       run_intent_to_json(stored.intent)!=run_intent_to_json(m_runner->m_intent)||
       run_record_to_json(*stored.record)!=run_record_to_json(*m_runner->m_record))return false;
    return stopped?!m_runner->status().process_live:m_runner->status().process_managed;
}
void ManagedLiveSourceHold::restart_attention(const QString& text){
    if(m_runner)emit m_runner->attention_required(text);
    if(m_failureRecovery&&m_recoveryDone){m_monitor.stop();auto done=std::move(m_recoveryDone);done();}
}
void ManagedLiveSourceHold::restart_sealed_source(){
    if(m_restartAttempted)return;
    m_restartAttempted=true;
    const auto report=[this](const QString& text){restart_attention(text);};
    if(!restart_binding_current(false)||m_runner->busy()){
        report(QStringLiteral("原实例或运行意图已变化，未自动重启；请确认后手动重新打开。"));return;
    }
    const auto digest=QString::fromLatin1(QCryptographicHash::hash(m_restartBrowserState,QCryptographicHash::Sha256).toHex());
    QJsonParseError parse;const auto envelope=QJsonDocument::fromJson(m_restartBrowserState,&parse).object();
    const auto binding=envelope.value(QStringLiteral("binding")).toObject();
    if(m_restartBrowserState.isEmpty()||parse.error!=QJsonParseError::NoError||
       (m_failureRecovery?m_recoveryDigest:m_seal->browser_digest)!=QStringLiteral("sha256:")+digest||
       binding.value(QStringLiteral("instance")).toString()!=m_restartInstance||
       binding.value(QStringLiteral("user")).toString()!=m_restartUser||
       binding.value(QStringLiteral("job")).toString()!=(m_failureRecovery?m_recoveryJob:m_seal->prepare.value(QStringLiteral("job_id")).toString())){
        report(QStringLiteral("源页面恢复数据绑定未确认，未重启。"));return;
    }
    const auto recoveryRoot=app_state_directory(QStandardPaths::AppLocalDataLocation);
    if(recoveryRoot.isEmpty()){report(QStringLiteral("缺少私有恢复目录，原实例未重启。"));return;}
    const QString directory=QDir(recoveryRoot).filePath(
        QStringLiteral("native/source-recovery/")+QUuid::createUuid().toString(QUuid::WithoutBraces));
    if(!QDir().mkpath(directory)){report(QStringLiteral("无法保存独立页面恢复数据，原实例未重启。"));return;}
    const auto filePath=QDir(directory).filePath(QStringLiteral("sidecar.json"));QFile file(filePath);
    if(!file.open(QIODevice::WriteOnly|QIODevice::NewOnly)||file.write(m_restartBrowserState)!=m_restartBrowserState.size()||!file.flush()){
        report(QStringLiteral("无法完整保存页面恢复数据，原实例未重启。"));return;
    }
    file.close();
    QFile::setPermissions(filePath,QFileDevice::ReadOwner|QFileDevice::WriteOwner);
    m_restartSidecar=filePath;
    if(!restart_binding_current(false)){report(QStringLiteral("恢复准备期间运行意图已变化，未重启。"));return;}
    m_restartStopping=true;
    if(m_failureRecovery)m_monitor.start();
    if(!m_runner->request_stop(false)){m_restartStopping=false;report(QStringLiteral("原实例无法进入受控重启，请手动确认。"));}
}
void ManagedLiveSourceHold::finish_source_restart(const QString& operation,const QString& error){
    if(!m_runner)return;
    if(m_restartStopping&&operation==QStringLiteral("stop")){
        m_restartStopping=false;
        if(!error.isEmpty()||!restart_binding_current(true)||m_runner->busy()){
            restart_attention(QStringLiteral("源实例恢复已停止：")+(error.isEmpty()?QStringLiteral("实例、取消状态或运行意图已变化，未重新启动。"):error));return;
        }
        // Only this exact job may install its account-bound private recovery file.
        auto& environment=m_runner->m_spec->environment;
        environment.erase(std::remove_if(environment.begin(),environment.end(),[](const auto& entry){return entry.first.rfind("STSYNC_BROWSER_STATE_",0)==0;}),environment.end());
        environment.emplace_back("STSYNC_BROWSER_STATE_RESTORE",m_restartSidecar.toStdString());
        environment.emplace_back("STSYNC_BROWSER_STATE_SHA256",(m_failureRecovery?m_recoveryDigest:m_seal->browser_digest).mid(7).toStdString());
        environment.emplace_back("STSYNC_BROWSER_STATE_USER",m_restartUser.toStdString());
        environment.emplace_back("STSYNC_BROWSER_STATE_ORIGIN","http://127.0.0.1:"+std::to_string(m_runner->m_spec->port));
        ++m_runner->m_specRevision;m_restartSpecRevision=m_runner->m_specRevision;
        if(!restart_binding_current(true)){restart_attention(QStringLiteral("恢复上下文已失效，实例保持停止。"));return;}
        m_restartStarting=true;
        if(!m_runner->request_start(false)){m_restartStarting=false;restart_attention(QStringLiteral("实例保持停止，未能提交已授权的恢复启动。"));}
        return;
    }
    if(m_restartStarting&&operation==QStringLiteral("start")){
        m_restartStarting=false;
        if(!error.isEmpty()){restart_attention(QStringLiteral("源实例新进程启动失败：")+error);return;}
        if((m_failureRecovery?m_phase!=Phase::Invalidated:m_phase!=Phase::Sealed)||(m_cancel&&m_cancel->load())||!m_runner->m_spec||m_runner->m_specRevision!=m_restartSpecRevision||!m_runner->m_record||m_runner->m_record->generation!=m_restartGeneration+1||!m_runner->status().process_managed){restart_attention(QStringLiteral("源实例恢复上下文已变化或取消，未确认新页面恢复，请检查实例状态。"));return;}
        restart_attention(QStringLiteral("源实例已以新进程启动。请关闭旧冻结页，重新打开 http://127.0.0.1:%1 并登录原账号 %2；新页面确认恢复后才算浏览器状态恢复完成。").arg(m_runner->m_spec?m_runner->m_spec->port:0).arg(m_restartUser));
    }
}
bool ManagedLiveSourceHold::seal_current(const std::shared_ptr<const CaptureSeal>& seal,
        const NativeShareMapping& mapping,const QJsonObject& prepare,const QString& snapshot) const {
    return QThread::currentThread()==thread()&&seal&&seal==m_seal&&m_phase==Phase::Sealed&&
        !seal->revoked&&!(m_cancel&&m_cancel->load())&&seal->snapshot==snapshot&&seal->prepare==prepare&&
        mapping.active&&same_native_share_grant(seal->mapping,mapping);
}
bool ManagedLiveSourceHold::authorize_publication(QString* error) const {
    // No lock acquisition here: the session already holds its per-send share
    // and identity permits. Timeout is not revocation of a sealed private copy.
    if(m_seal&&seal_current(m_seal,m_seal->mapping,m_seal->prepare,m_seal->snapshot))return true;
    if(error)*error=QStringLiteral("尚无同作业完整写者保存及实际快照封存资格，禁止发布。");
    return false;
}
std::shared_ptr<HelperLifecycleCustody> ManagedLiveSourceHold::prepare_helper_lifecycle(
        const std::string& binding,std::chrono::steady_clock::time_point deadline) {
    const auto now=std::chrono::steady_clock::now();
    if(QThread::currentThread()!=thread()||m_helper_lifecycle||!m_recovery_guard||
        !helper_capture_current(binding)||deadline<=now||deadline-now>std::chrono::seconds(30)||deadline>m_runner->m_privateLive->deadline)return {};
    m_helper_lifecycle=std::shared_ptr<HelperLifecycleCustody>(new HelperLifecycleCustody(binding,deadline,m_recovery_guard));
    return m_helper_lifecycle;
}
void ManagedLiveSourceHold::cancel() {
    Q_ASSERT(QThread::currentThread() == thread());
    m_monitor.stop();
    if(m_failureRecovery){
        if(!m_recoveryDone)return;
        if(m_runner&&m_runner->m_cancel&&(m_restartStopping||m_restartStarting))m_runner->m_cancel->store(true);
        if(!m_runner||!m_runner->busy())restart_attention(QStringLiteral("源端恢复已取消，请检查实例状态。"));
        return;
    }
    if((m_restartStopping||m_restartStarting)&&m_runner&&m_runner->m_specRevision==m_restartSpecRevision&&m_runner->m_cancel)
        m_runner->m_cancel->store(true);
    if(m_seal)m_seal->revoked.store(true);
    if (m_phase != Phase::Idle && m_phase != Phase::Released) m_phase = Phase::Invalidated;
    release();
}
void ManagedLiveSourceHold::release() {
    const auto runner = m_runner;
    const auto tasks = m_tasks;
    const auto owner = m_owner;
    const auto reservation = m_reservation;
    const auto restartInstance=m_restartInstance,restartUser=m_restartUser;
    const auto restartRevision=m_restartSpecRevision,restartGeneration=m_restartGeneration,restartIntent=m_restartIntentVersion;
    const auto taskCancel=m_cancel;
    const bool allowRecovery=!m_failureRecovery&&!m_restartAttempted&&m_phase==Phase::Invalidated;
    const QByteArray fallbackState=m_restartBrowserState;
    const auto fallbackMapping=m_seal?std::optional<NativeShareMapping>(m_seal->mapping):std::nullopt;
    const auto fallbackGrants=m_seal?m_seal->grants:nullptr;
    const QString fallbackJob=m_seal?m_seal->prepare.value(QStringLiteral("job_id")).toString():QString();
    const bool canFallbackRecovery=allowRecovery&&!fallbackState.isEmpty()&&fallbackMapping&&fallbackGrants;
    // Allocate before moving custody out of the live holder.
    auto* cleanup = new QObject;
    auto done = std::make_shared<bool>(false);
    auto helper = std::move(m_helper_lifecycle);
    if(helper)helper->cancel();
    auto recovery_guard = std::move(m_recovery_guard);
    m_owner.clear(); m_reservation.clear();
    if (reservation.isEmpty()) { delete cleanup; return; }
    // Self-owned cleanup survives this RAII object's destruction. It retains
    // the task reservation until the worker has returned handle ownership.
    const auto finish = [tasks, reservation, cleanup, done, recovery_guard = std::move(recovery_guard)] {
        (void)recovery_guard; // Retained until this cleanup closure is destroyed after worker drain.
        if (*done) return;
        *done = true;
        if (tasks && tasks->owns(reservation))
            tasks->finish_external(reservation, {false, true, QStringLiteral("活宿主持有会话已终止，未发布。"), {}});
        cleanup->deleteLater();
    };
    if (!runner || owner.isEmpty() || !runner->m_privateLive || runner->m_privateLive->owner != owner) {
        // Missing original runner is not proof that a held child drained.
        if(!helper&&!canFallbackRecovery&&!(runner&&runner->busy()&&(m_restartStopping||m_restartStarting))){finish();return;}
    } else {
        runner->m_privateLive->observed = false;
        if (runner->m_cancel) runner->m_cancel->store(true);
    }
    const auto recovery=std::make_shared<std::shared_ptr<ManagedLiveSourceHold>>();
    const auto drain = [runner, tasks, owner, reservation, taskCancel, finish, helper, recovery,
        allowRecovery,restartInstance,restartUser,restartRevision,restartGeneration,restartIntent,
        fallbackState,fallbackMapping,fallbackGrants,fallbackJob] {
        if (helper && !helper->process_ended()) return;
        if (!runner) { if(!helper||helper->process_ended())finish(); return; }
        if (runner->busy()) return;
        if(helper&&!owner.isEmpty()&&(!runner->m_privateLive||runner->m_privateLive->owner!=owner))return;
        if(*recovery)return;
        QByteArray browser=fallbackState;
        auto mapping=fallbackMapping;
        auto grants=fallbackGrants;
        QString job=fallbackJob;
        if(runner->m_privateLive&&runner->m_privateLive->owner==owner){
            const auto& live=*runner->m_privateLive;
            browser=live.browser_state;mapping=live.grant;grants=live.grants;job=live.job;
            if(!runner->release_private_live_maintenance())return;
        }
        capture_diagnostic::recovery({allowRecovery, bool(runner), bool(tasks),
            tasks && tasks->owns(reservation), bool(taskCancel && taskCancel->load()),
            !browser.isEmpty(), bool(grants), bool(mapping), !restartInstance.isEmpty()});
        if(allowRecovery&&tasks&&tasks->owns(reservation)&&!(taskCancel&&taskCancel->load())&&
            !browser.isEmpty()&&grants&&mapping&&!restartInstance.isEmpty()){
            // Bytes originate only from completed envelope validation or the same snapshot point.
            auto local=std::make_shared<ManagedLiveSourceHold>(*runner,*tasks);
            local->m_failureRecovery=true;local->m_phase=Phase::Invalidated;
            local->m_reservation=reservation;local->m_cancel=taskCancel;
            local->m_restartInstance=restartInstance;local->m_restartUser=restartUser;
            local->m_restartSpecRevision=restartRevision;local->m_restartGeneration=restartGeneration;
            local->m_restartIntentVersion=restartIntent;local->m_restartBrowserState=browser;
            local->m_recoveryMapping=mapping;local->m_recoveryGrants=grants;local->m_recoveryJob=job;
            local->m_recoveryDigest=QStringLiteral("sha256:")+QString::fromLatin1(QCryptographicHash::hash(browser,QCryptographicHash::Sha256).toHex());
            local->m_recoveryDone=finish;*recovery=std::move(local);
        }
        if(*recovery){(*recovery)->restart_sealed_source();return;}
        if(allowRecovery&&runner)emit runner->attention_required(QStringLiteral("接续已停止，页面保持暂停。未执行自动恢复，请确认实例状态后重新打开。"));
        finish();
    };
    if(runner) {
        QObject::connect(runner, &TavernRunner::operation_finished, cleanup,
            [drain](const QString&, const QString&) { drain(); });
        QObject::connect(runner, &QObject::destroyed, cleanup, [drain] { drain(); });
    }
    if(helper) {
        auto* timer=new QTimer(cleanup);timer->setInterval(100);
        QObject::connect(timer,&QTimer::timeout,cleanup,drain);timer->start();
    }
    drain();
}
}

