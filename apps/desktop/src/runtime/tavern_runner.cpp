#include "runtime/capture_diagnostic.hpp"
// Tavern runner: start, stop and recover one managed instance.
//
// The runner is the only place that turns the stored intent into operating
// system actions. Before it starts anything it re-reads the store, before it
// ends anything it re-checks the recorded identity, and it never touches a
// process on its port that this application did not start.

#include "runtime/tavern_runner.hpp"
#include "runtime/managed_process_probe.hpp"
#include "runtime/verified_managed_candidate.hpp"

#include <QCryptographicHash>
#include <chrono>
#include <exception>
#include <fstream>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QThread>
#include <QUuid>

#include "engine/toolchain.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <tlhelp32.h>
#else
#include <signal.h>
#endif

namespace stsync::desktop {

namespace {

constexpr std::uint32_t kServicePollMs = 250;

// A possibly live receipt must prove the full launch binding before adoption
// or signalling. Proven exit permits migration of older receipts on next start.
QString receipt_binding_error(const RunRecord& record, const TavernLaunchSpec& spec,
                              ManagedProcessState* state = nullptr) {
    const auto observed = probe_managed_process(record.process);
    if (state) *state = observed;
    if (observed == ManagedProcessState::ProvenGone) return {};
    if (observed == ManagedProcessState::Unknown)
        return QStringLiteral("运行进程身份无法确认，未接管、启动或停止进程；请先核对原实例。");
    if (record.instance_id != spec.instance_id || !record.data_directory ||
        record.entry_relative_path != spec.entry_relative_path)
        return QStringLiteral("运行回执缺少完整目录绑定或属于其他实例，未接管或停止进程。");
    const auto same_path = [](const std::filesystem::path& left, const std::filesystem::path& right) {
        if (left.empty() || right.empty()) return left.empty() && right.empty();
        if (!left.is_absolute() || !right.is_absolute()) return false;
        std::error_code error;
        const auto a = std::filesystem::weakly_canonical(left, error);
        if (error) return false;
        const auto b = std::filesystem::weakly_canonical(right, error);
        return !error && a == b;
    };
    if (!same_path(path_from_utf8(record.working_directory), spec.instance_directory) ||
        !same_path(path_from_utf8(*record.data_directory), spec.data_directory))
        return QStringLiteral("运行回执属于其他程序或资料目录，未接管或停止进程。");
    return {};
}


std::string now_utc_text() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
}

QString to_qstring(const std::string& text) { return QString::fromUtf8(text); }

#if defined(_WIN32)

struct ProcessNode {
    std::uint32_t pid{0};
    std::uint32_t parent{0};
};

std::vector<ProcessNode> snapshot_processes() {
    std::vector<ProcessNode> nodes;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return nodes;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry) != 0) {
        do {
            nodes.push_back(ProcessNode{entry.th32ProcessID, entry.th32ParentProcessID});
        } while (Process32NextW(snapshot, &entry) != 0);
    }
    CloseHandle(snapshot);
    return nodes;
}

bool terminate_one(std::uint32_t pid) {
    HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (process == nullptr) {
        return false;
    }
    const bool terminated = TerminateProcess(process, 1) != 0;
    CloseHandle(process);
    return terminated;
}

#endif

// Ends one process whose recorded identity still matches, together with the
// descendants it started. An adopted instance has no handle from this session,
// so the identity is re-checked here and the tree is collected from a process
// snapshot; a process that reused the identifier is never ended.
bool terminate_recorded_process(const RunRecordIdentity& identity) {
#if defined(__APPLE__)
    (void)identity;
    return false;
#else
    if (!process_identity_live(identity)) {
        return false;
    }
#if defined(_WIN32)
    const std::vector<ProcessNode> nodes = snapshot_processes();
    std::vector<std::uint32_t> ordered;
    std::vector<std::uint32_t> frontier{identity.pid};
    while (!frontier.empty()) {
        const std::uint32_t current = frontier.back();
        frontier.pop_back();
        ordered.push_back(current);
        for (const ProcessNode& node : nodes) {
            if (node.parent == current && node.pid != current) {
                frontier.push_back(node.pid);
            }
        }
    }
    bool terminated = false;
    for (auto item = ordered.rbegin(); item != ordered.rend(); ++item) {
        terminated = terminate_one(*item) || terminated;
    }
#else
    const bool terminated = kill(static_cast<pid_t>(identity.pid), SIGKILL) == 0;
#endif
    if (!terminated) {
        return false;
    }
    return wait_for_exit(identity, 5000);
#endif
}

ServiceProbe wait_for_service(std::uint16_t port, std::uint32_t timeout_ms,
                              const std::shared_ptr<std::atomic_bool>& cancelled) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    ServiceProbe probe = probe_http(local_service_url(port), 400);
    while (!probe.reachable && !(cancelled && cancelled->load()) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kServicePollMs));
        probe = probe_http(local_service_url(port), 400);
    }
    return probe;
}

QString prepare_data_root(const TavernLaunchSpec& spec) {
    if (spec.data_directory.empty()) return {};

    std::error_code error;
    std::filesystem::create_directories(spec.data_directory, error);
    if (error) {
        return to_qstring("无法准备酒馆独立资料目录：" + error.message());
    }
    const std::filesystem::path config_file = spec.data_directory / "config.yaml";
    if (std::filesystem::exists(config_file, error)) {
        if (error || std::filesystem::is_symlink(config_file, error) || error ||
            !std::filesystem::is_regular_file(config_file, error) || error) {
            return QStringLiteral("酒馆独立运行配置不是可安全读取的普通文件。");
        }
        return {};
    }
    if (error) {
        return to_qstring("无法检查酒馆独立运行配置：" + error.message());
    }

    std::ofstream stream(config_file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return to_qstring("无法创建酒馆独立运行配置：" + path_to_utf8(config_file));
    }
    stream << "dataRoot: " << path_to_utf8(spec.data_directory) << "\n";
    stream << "port: " << spec.port << "\n";
    // A verification or host run must not pull third-party content: that is a
    // user decision on their own installation.
    stream << "skipContentCheck: true\n";
    stream.flush();
    if (!stream) {
        return to_qstring("无法完整写入酒馆独立运行配置：" + path_to_utf8(config_file));
    }
    return {};
}

}  // namespace

const char* to_string(InstanceState state) {
    switch (state) {
        case InstanceState::kUnconfigured:
            return "unconfigured";
        case InstanceState::kPreparing:
            return "preparing";
        case InstanceState::kStopped:
            return "stopped";
        case InstanceState::kStarting:
            return "starting";
        case InstanceState::kRunning:
            return "running";
        case InstanceState::kMaintenancePaused:
            return "maintenance_paused";
        case InstanceState::kStopping:
            return "stopping";
        case InstanceState::kFaulted:
            return "faulted";
        case InstanceState::kHostUnavailable:
            return "host_unavailable";
    }
    return "unconfigured";
}

QString instance_state_label(InstanceState state) {
    switch (state) {
        case InstanceState::kUnconfigured:
            return QStringLiteral("未配置");
        case InstanceState::kPreparing:
            return QStringLiteral("准备中");
        case InstanceState::kStopped:
            return QStringLiteral("已停止");
        case InstanceState::kStarting:
            return QStringLiteral("启动中");
        case InstanceState::kRunning:
            return QStringLiteral("运行中");
        case InstanceState::kMaintenancePaused:
            return QStringLiteral("维护暂停");
        case InstanceState::kStopping:
            return QStringLiteral("停止中");
        case InstanceState::kFaulted:
            return QStringLiteral("故障");
        case InstanceState::kHostUnavailable:
            return QStringLiteral("宿主不可用");
    }
    return QStringLiteral("未配置");
}

bool run_requires_shutdown(const TavernStatus& status, const RunIntentState& intent, bool busy) {
    return busy || intent.wants_running() || (status.process_managed && status.process_live);
}

TavernRunner::TavernRunner(RunStore store, QObject* parent)
    : QObject(parent), m_sessionIdentity(QUuid::createUuid().toString(QUuid::WithoutBraces)), m_store(std::move(store)) {
    qRegisterMetaType<TavernStatus>();
}

TavernRunner::~TavernRunner() {
    // Normal window closure waits asynchronously. This is the final lifetime
    // fence for non-window owners: no worker may outlive its QObject receiver.
    if (m_worker) {
        if (m_cancel) m_cancel->store(true);
        m_worker->wait();
        delete m_worker;
    }
    m_asyncBusy = m_queuedStop = false;
    release_drained_maintenance();
}

bool TavernRunner::set_maintenance(bool active) {
    if (active && (m_asyncBusy || !m_maintenanceOwner.isEmpty())) return false;
    const bool wasInMaintenance = maintenance();
    m_maintenance = active;
    if (wasInMaintenance != maintenance()) emit maintenance_changed(maintenance());
    return true;
}

QString TavernRunner::acquire_maintenance_owner() {
    if (m_asyncBusy || m_queuedStop || maintenance() || !m_spec) return {};
    m_maintenanceOwner = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_releaseMaintenanceWhenIdle = false;
    emit maintenance_changed(true);
    return m_maintenanceOwner;
}

bool TavernRunner::owns_maintenance(const QString& owner) const {
    return !owner.isEmpty() && owner == m_maintenanceOwner && !m_releaseMaintenanceWhenIdle;
}

bool TavernRunner::release_maintenance_owner(const QString& owner, std::function<void()> on_drained) {
    if (owner.isEmpty() || owner != m_maintenanceOwner) return false;
    if (m_releaseMaintenanceWhenIdle) return false;
    m_maintenanceDrained = std::move(on_drained);
    m_releaseMaintenanceWhenIdle = true;
    release_drained_maintenance();
    return true;
}

void TavernRunner::release_drained_maintenance() {
    if (m_releaseMaintenanceWhenIdle && !m_asyncBusy && !m_queuedStop) {
        m_maintenanceOwner.clear();
        m_releaseMaintenanceWhenIdle = false;
        auto drained = std::move(m_maintenanceDrained);
        emit maintenance_changed(maintenance());
        if (drained) drained();
    }
}

bool TavernRunner::request_start(bool automatic) {
    if (maintenance()) return false;
    if (m_asyncBusy && m_refreshing) {
        m_queuedStartAuto = m_queuedStart ? (m_queuedStartAuto && automatic) : automatic;
        m_queuedStart = true;
        m_starting = true;
        emit state_changed(status());
        return true;
    }
    return request_operation(QStringLiteral("start"), automatic);
}

bool TavernRunner::request_stop(bool manual, std::uint32_t timeout_ms) {
    if (m_privateLive) m_privateLive->observed = false;
    if (m_asyncBusy) {
        m_queuedStop = true;
        m_queuedStopManual = m_queuedStopManual || manual;
        m_queuedStopTimeout = timeout_ms;
        m_stopping = true;
        if (m_cancel) m_cancel->store(true);
        emit state_changed(status());
        return true;
    }
    return request_operation(QStringLiteral("stop"), manual, timeout_ms);
}

void TavernRunner::request_refresh() {
    // A periodic poll is obsolete while a lifecycle operation is in progress.
    if (!m_asyncBusy && m_maintenanceOwner.isEmpty()) request_operation(QStringLiteral("refresh"));
}

bool TavernRunner::request_recover() {
    if (maintenance()) return false;
    return request_operation(QStringLiteral("recover"));
}

bool TavernRunner::request_operation(const QString& operation, bool flag, std::uint32_t timeout_ms,
                                     std::optional<StoredRunState> stop_guard) {
    if (m_asyncBusy) return false;
    if (m_worker) { m_worker->wait(); delete m_worker; m_worker = nullptr; }
    m_cachedStatus = status();
    ++m_operationRevision;
    m_asyncBusy = true;
    m_refreshing = (operation == QStringLiteral("refresh"));
    m_starting = operation == QStringLiteral("start") || operation == QStringLiteral("recover");
    m_stopping = operation == QStringLiteral("stop");
    m_cancel = std::make_shared<std::atomic_bool>(false);
    const auto cancel = m_cancel;
    const auto store = m_store;
    const auto spec = m_spec;
    const auto intent = m_intent;
    const auto record = m_record;
    const auto process = m_process;
    const auto state = m_state;
    const auto detail = m_detail;
    const auto privateLive = m_privateLive;
    const auto specRevision = m_specRevision;
    const bool maintenanceHeld = maintenance();
    // GUI reads cached facts until the worker returns ownership of the handle.
    m_worker = QThread::create([this, operation, flag, timeout_ms, cancel, store,
                               spec, intent, record, process, state, detail, privateLive, specRevision, maintenanceHeld, stop_guard]() {
        TavernRunner worker(store);
        worker.m_spec = spec;
        worker.m_intent = intent;
        worker.m_record = record;
        worker.m_process = process;
        worker.m_state = state;
        worker.m_detail = detail;
        worker.m_cancel = cancel;
        worker.m_maintenance = maintenanceHeld;
        worker.m_stopGuard = stop_guard;
        worker.m_privateLive = privateLive;
        worker.m_specRevision = specRevision;
        connect(&worker, &TavernRunner::state_changed, this,
                [this](const TavernStatus& update) {
                    m_cachedStatus = update;
                    emit state_changed(update);
                }, Qt::QueuedConnection);
        connect(&worker, &TavernRunner::output_line, this,
                &TavernRunner::output_line, Qt::QueuedConnection);
        connect(&worker, &TavernRunner::attention_required, this,
                &TavernRunner::attention_required, Qt::QueuedConnection);
        QString error;
        try {
            if (operation == QStringLiteral("private-drain")) error = worker.run_private_live_exchange(true);
            else if (operation == QStringLiteral("private-observe")) error = worker.run_private_live_exchange(false);
            else if (operation == QStringLiteral("start")) error = worker.start(flag);
            else if (operation == QStringLiteral("stop")) error = worker.stop(flag, timeout_ms);
            else if (operation == QStringLiteral("recover")) worker.recover();
            else worker.refresh();
        } catch (const std::exception& exception) {
            error = QString::fromUtf8(exception.what());
            worker.apply_state(InstanceState::kFaulted, error.toStdString());
        } catch (...) {
            error = QStringLiteral("实例操作异常，运行记录已保留。");
            worker.apply_state(InstanceState::kFaulted, error.toStdString());
        }
        const auto finalStatus = worker.status();
        const auto finalIntent = worker.m_intent;
        const auto finalRecord = worker.m_record;
        const auto finalProcess = worker.m_process;
        const auto finalPrivateLive = worker.m_privateLive;
        const auto finalCandidate = worker.m_spec ? worker.m_spec->verified_candidate : nullptr;
        QMetaObject::invokeMethod(this, [this, operation, error, finalStatus,
                                        finalIntent, finalRecord, finalProcess, finalPrivateLive,
                                        finalCandidate, specRevision]() {
            m_intent = finalIntent;
            m_record = finalRecord;
            m_process = finalProcess;
            m_privateLive = finalPrivateLive;
            if(m_spec && m_specRevision==specRevision)
                m_spec->verified_candidate=finalCandidate;
            if (m_privateLive && !error.isEmpty()) m_privateLive->observed = false;
            m_state = finalStatus.state;
            m_detail = finalStatus.detail;
            m_cachedStatus.reset();
            m_cancel.reset();
            m_asyncBusy = false;
            m_refreshing = false;
            m_starting = false;
            m_stopping = false;
            const bool stopNext = m_queuedStop;
            const bool manual = m_queuedStopManual;
            const auto timeout = m_queuedStopTimeout;
            const bool startNext = !stopNext && m_queuedStart;
            const bool autoStart = m_queuedStartAuto;
            m_queuedStop = m_queuedStopManual = false;
            m_queuedStart = m_queuedStartAuto = false;
            if (stopNext) request_stop(manual, timeout);
            else if (startNext) request_start(autoStart);
            release_drained_maintenance();
            emit state_changed(status());
            if (!error.isEmpty()) emit attention_required(error);
            emit operation_finished(operation, error);
        }, Qt::QueuedConnection);
    });
    emit state_changed(status());
    m_worker->start();
    return true;
}

namespace {
QString private_stored_fingerprint(const StoredRunState& state) {
    protocol::JsonObject object;
    if (state.intent_present) object.emplace_back("intent", run_intent_to_json(state.intent));
    if (state.record_present) object.emplace_back("record", run_record_to_json(*state.record));
    return QString::fromStdString(protocol::write_canonical(protocol::JsonValue::object(std::move(object))));
}
bool diagnostic_false(const QJsonObject& object, const char* field) {
    const auto value = object.value(QLatin1String(field));
    return value.isBool() && !value.toBool();
}
}
bool TavernRunner::private_live_binding_matches() const {
    if (!m_privateLive || !m_spec || !m_record || !m_process || !m_process->has_private_channel() ||
        m_specRevision != m_privateLive->spec_revision || m_record->generation != m_privateLive->generation ||
        m_process->child().identity != m_record->process || !m_process->is_running() ||
        (m_cancel && m_cancel->load()) || std::chrono::steady_clock::now() >= m_privateLive->deadline) return false;
    if(m_privateLive->capture_candidate && !m_privateLive->capture_candidate->capture_current(
        canonical_managed_source_root(QString::fromStdString(path_to_utf8(m_spec->instance_directory))),
        QString::fromStdString(m_spec->instance_id),m_privateLive->candidate->profileId()))return false;
    // No disk lock is held across an async drain: revoke remains possible.
    // A fresh locked read denies changed, revoked, unreadable or contended grants.
    if (m_privateLive->grants || m_privateLive->grant) {
        if (!m_privateLive->grants || !m_privateLive->grant || !m_privateLive->source_directory ||
            m_spec->instance_directory.empty() || m_spec->data_directory.empty()) return false;
        const auto& expected = *m_privateLive->grant;
        const auto permit = m_privateLive->grants->authorize(expected.peer, nullptr);
        const QString source = QFileInfo(QString::fromStdString(path_to_utf8(m_spec->instance_directory))).canonicalFilePath();
        // A complete-state grant is the explicit instance root, not just its
        // user-data folder. External data needs a separate multi-root contract;
        // never silently omit it or broaden access to a common parent.
        const QString data = m_spec->data_directory.empty() ? QString{} :
            QFileInfo(QString::fromStdString(path_to_utf8(m_spec->data_directory))).canonicalFilePath();
#ifdef _WIN32
        constexpr auto sourceCase = Qt::CaseInsensitive;
#else
        constexpr auto sourceCase = Qt::CaseSensitive;
#endif
        const auto sourcePrefix = source.endsWith(QLatin1Char('/')) ? source : source + QLatin1Char('/');
        if (!m_spec->data_directory.empty() && (data.isEmpty() ||
            (data.compare(source, sourceCase) != 0 && !data.startsWith(sourcePrefix, sourceCase)))) return false;
        const QString granted = QFileInfo(expected.root_path).canonicalFilePath();
        if (!permit || expected.grant_token.isEmpty() || !same_native_share_grant(permit->mapping(), expected) ||
            expected.grant_token != m_privateLive->grant_epoch || source.isEmpty() || granted.isEmpty() || source != granted ||
            !m_privateLive->source_directory->matches(path_from_utf8(source.toStdString())))
            return false;
    }
    std::string error;
    const auto stored = m_store.load(m_spec->instance_id, &error);
    return error.empty() && stored.record_present && stored.intent_present && stored.record &&
        stored.intent.wants_running() && stored.intent.last_generation == m_privateLive->generation &&
        stored.record->instance_id == m_spec->instance_id && stored.record->generation == m_privateLive->generation &&
        stored.record->process == m_process->child().identity && stored.record->stopped_utc.empty() &&
        protocol::write_canonical(run_record_to_json(*stored.record)) == protocol::write_canonical(run_record_to_json(*m_record)) &&
        private_stored_fingerprint(stored) == m_privateLive->stored;
}
bool TavernRunner::private_live_observed() const {
    return QThread::currentThread() == thread() && !m_asyncBusy && m_privateLive && owns_maintenance(m_privateLive->owner) &&
        m_privateLive->observed && private_live_binding_matches();
}
bool TavernRunner::private_live_capture_qualified(QString* error) const {
    const auto fail=[&](const QString& detail){if(error)*error=detail;return false;};
    if(!private_live_observed()||!m_spec||!m_spec->verified_candidate||!m_privateLive->candidate||!m_privateLive->capture_candidate||
       m_spec->verified_candidate!=m_privateLive->candidate)
        return fail(QStringLiteral("捕获来源没有当前受信程序身份与实际持有会话。"));
    const auto& state=*m_privateLive;
    if(state.writer_qualification_revoked||state.writer_qualification.isEmpty()||
       state.writer_initial_sequence==0||state.writer_verified_sequence!=state.sequence||
       state.writer_verified_sequence<=state.writer_initial_sequence)
        return fail(QStringLiteral("尚无同一不可重建写者持有期的捕获前后认证复核。"));
    const auto sourceRoot=canonical_managed_source_root(QString::fromStdString(path_to_utf8(m_spec->instance_directory)));
    if(sourceRoot.isEmpty()||
       state.candidate->supportedProfile()!=QStringLiteral("pinned-tracked-source-only-v1")||
       state.candidate->instanceId()!=QString::fromStdString(m_spec->instance_id)||
       state.candidate->sourceRoot()!=sourceRoot)
        return fail(QStringLiteral("受支持捕获候选与实际启动来源不一致。"));
    // Source identity alone cannot authenticate executable dependencies. Only
    // the factory's immutable closure receipt can add that qualification; each
    // before/after host challenge also revalidates it through matches_current.
    if(!state.candidate->dependenciesQualified()||
       state.candidate->dependencyPolicy()!=QStringLiteral("all-lock-packages-no-lifecycle-v1")||
       !QRegularExpression(QStringLiteral("^sha256:[0-9a-f]{64}$")).match(
           state.candidate->dependencyClosureSha256()).hasMatch())
        return fail(QStringLiteral("候选源码身份已验证，但运行依赖闭包尚未验证，不能签发捕获封存资格。"));
    const auto envelope=QJsonDocument::fromJson(state.browser_state).object();
    const auto binding=envelope["binding"].toObject();
    for(const auto* key:{"bootId","instance","job","document","user","nonce"})
        if(state.writer_qualification[QLatin1String(key)]!=binding[QLatin1String(key)])
            return fail(QStringLiteral("封存浏览器内容与写者资格来源不同。"));
    return state.writer_qualification["browserSha256"].toString()==QString::fromLatin1(
        QCryptographicHash::hash(state.browser_state,QCryptographicHash::Sha256).toHex());
}
bool TavernRunner::request_private_live_drain(const QString& job, const QString& user,
                                              const QString& grant_epoch, std::uint32_t timeout_ms) {
    return begin_private_live_drain(job, user, grant_epoch, timeout_ms, {}, {});
}
bool TavernRunner::request_granted_private_live_drain(const QString& job, const QString& user,
        std::shared_ptr<const NativeShareStore> grants, const QString& peer, std::uint32_t timeout_ms) {
    if (QThread::currentThread() != thread() || !grants) return false;
    NativeShareMapping expected;
    {
        const auto permit = grants->authorize(peer, nullptr);
        if (!permit || permit->mapping().grant_token.isEmpty()) return false;
        expected = permit->mapping();
    } // release before worker admission; begin rechecks the exact epoch again
    return begin_private_live_drain(job, user, expected.grant_token, timeout_ms,
                                   std::move(grants), expected);
}
bool TavernRunner::begin_private_live_drain(const QString& job, const QString& user,
        const QString& grant_epoch, std::uint32_t timeout_ms,
        std::shared_ptr<const NativeShareStore> grants, std::optional<NativeShareMapping> grant) {
    static const QRegularExpression opaque(QStringLiteral("^[A-Za-z0-9_-]{1,96}$"));
    if (QThread::currentThread() != thread() || m_asyncBusy || m_privateLive || !m_spec || !m_spec->private_windows_channel || !m_record || !m_process ||
        !m_process->has_private_channel() || !opaque.match(job).hasMatch() ||
        user.size() > 256 || !opaque.match(grant_epoch).hasMatch() || timeout_ms < 1 || timeout_ms > 30000)
        return false;
    const QString owner = acquire_maintenance_owner();
    if (owner.isEmpty()) return false;
    std::string error;
    const auto stored = m_store.load(m_spec->instance_id, &error);
    PrivateLiveState state;
    state.candidate=m_spec->verified_candidate;
    state.owner = owner; state.job = job; state.user = user; state.grant_epoch = grant_epoch;
    state.grants = std::move(grants); state.grant = std::move(grant);
    if (state.grants && state.grant) {
        const auto source = QFileInfo(QString::fromStdString(path_to_utf8(m_spec->instance_directory))).canonicalFilePath();
        if (!source.isEmpty()) state.source_directory = LiveSourceDirectory::capture(path_from_utf8(source.toStdString()));
    }
    state.spec_revision = m_specRevision; state.generation = m_record->generation;
    state.stored = private_stored_fingerprint(stored);
    state.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    state.capture_timeout_ms=timeout_ms;
    // Full source hashing is preflight, before any browser freeze or VSS lease.
    if(state.candidate)state.deadline=std::chrono::steady_clock::time_point::max();
    m_privateLive = state;
    if (!error.empty() || !private_live_binding_matches() ||
        !request_operation(QStringLiteral("private-drain"), false, timeout_ms)) {
        release_private_live_maintenance(); return false;
    }
    return true;
}
bool TavernRunner::request_private_live_observation() {
    if (!private_live_observed()) return false;
    // The result is an at-send observation only, not a renewable source lease.
    return request_operation(QStringLiteral("private-observe"));
}
bool TavernRunner::release_private_live_maintenance() {
    if (QThread::currentThread() != thread() || m_asyncBusy || !m_privateLive || !owns_maintenance(m_privateLive->owner)) return false;
    const auto owner = m_privateLive->owner;
    const bool keepChannel = m_privateLive->retryable_before_begin;
    m_privateLive.reset();
    if (m_process && !keepChannel) m_process->close_private_channel();
    return release_maintenance_owner(owner, {});
}
QString TavernRunner::run_private_live_exchange(bool begin) {
    auto diagnosticStage = capture_diagnostic::Fault::Binding;
    const auto recordFirst = [&] {
        if (!m_privateLive || !m_privateLive->capture_fault_recorded) {
            capture_diagnostic::first_fault(diagnosticStage, begin);
            if (m_privateLive) m_privateLive->capture_fault_recorded = true;
        }
    };
    const auto reject = [&](const QString& reason) {
        recordFirst();
        if (m_privateLive) {
            m_privateLive->observed = false;
            m_privateLive->writer_qualification_revoked = true;
        }
        if (m_process) m_process->close_private_channel();
        return reason;
    };
    if (!private_live_binding_matches()) return reject(QStringLiteral("活宿主维护绑定已失效。"));
    auto& state = *m_privateLive;
    state.observed = false;
    state.retryable_before_begin = false;
    if(begin&&state.candidate) {
        diagnosticStage = capture_diagnostic::Fault::Preflight;
        QString error;
        const auto preflightDeadline=std::chrono::steady_clock::now()+std::chrono::minutes(10);
        state.capture_candidate=state.candidate->prepare_capture(&error,[&] {
            return (m_cancel&&m_cancel->load())||std::chrono::steady_clock::now()>=preflightDeadline;
        });
        if(!state.capture_candidate||!private_live_binding_matches())
            return reject(error.isEmpty()?QStringLiteral("捕获前程序保护或授权已失效。"):error);
        // This is the first short hold deadline. It is never renewed afterward.
        state.deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(state.capture_timeout_ms);
    }
    const auto remaining = [&]() -> std::uint32_t {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(state.deadline - std::chrono::steady_clock::now()).count();
        return left > 0 ? static_cast<std::uint32_t>(left) : 0;
    };
    std::string failure;
    const auto receive = [&](QJsonObject& object) {
        std::string frame;
        failure.clear();
        if (!remaining()) { failure="receive-deadline"; return false; }
        if (!private_live_binding_matches()) { failure="receive-binding-before-read"; return false; }
        if (!m_process->private_receive(frame, remaining(), failure)) {
            if(failure.empty())failure="receive-private-transport";
            return false;
        }
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(frame), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) { failure="receive-json"; return false; }
        if (!private_live_binding_matches()) { failure="receive-binding-after-read"; return false; }
        object = doc.object();
        if(!diagnostic_false(object, "productionEligible")) { failure="receive-production-gate"; return false; }
        return true;
    };
    const auto send = [&](const QJsonObject& object) {
        failure.clear();
        if (!remaining()) { failure="send-deadline-before-binding"; return false; }
        if (!private_live_binding_matches()) { failure="send-binding-before-write"; return false; }
        const auto timeout=remaining();
        if (!timeout) { failure="send-deadline-before-write"; return false; }
        if (!m_process->private_send(QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString(), timeout, failure)) {
            if(failure.empty())failure="send-private-transport";
            return false;
        }
        if (!remaining()) { failure="send-deadline-after-write"; return false; }
        if (!private_live_binding_matches()) { failure="send-binding-after-write"; return false; }
        return true;
    };
    if (begin) {
        const auto pageRandom=QUuid::createUuid().toRfc4122()+QUuid::createUuid().toRfc4122();
        const auto pageChallenge=QString::fromLatin1(pageRandom.toBase64(
            QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
        // Resolve the current page internally; this does not filter disk data by account.
        const bool automaticUser = state.user.isEmpty();
        QJsonObject pageRequest{{"kind", automaticUser ? "request-current-page-auto-v1" : "request-current-page-v1"},
                                {"challenge", pageChallenge}};
        if (!automaticUser) pageRequest["user"] = state.user;
        diagnosticStage = capture_diagnostic::Fault::PageSend;
        if(!send(pageRequest))
            return reject(QStringLiteral("当前页面查询发送失败（%1）。").arg(QString::fromStdString(failure)));
        diagnosticStage = capture_diagnostic::Fault::PageReceive;
        QJsonObject page;
        int staleAnnouncements=0;
        for(;;) {
            if(!receive(page))return reject(QStringLiteral("未收到当前页面确认。"));
            if(page.value("kind")!=QStringLiteral("private-page-ready"))break;
            // Old unsolicited announcements may precede the correlated answer
            // after reload. They never select a page or authorize a drain.
            if(staleAnnouncements++>=64 || page.size()!=4 || !diagnostic_false(page,"productionEligible") ||
               (!automaticUser && page.value("user")!=state.user) ||
               !page.value("page").isString() ||
               !QRegularExpression(QStringLiteral("^[A-Za-z0-9_-]{43}$")).match(page.value("page").toString()).hasMatch())
                return reject(QStringLiteral("历史页面通知无效或超过限制。"));
        }
        diagnosticStage = capture_diagnostic::Fault::PageValidate;
        if (page.size() != 5 || page.value("kind") != (automaticUser ? QStringLiteral("private-current-page-auto-v1") : QStringLiteral("private-current-page-v1")) ||
            !diagnostic_false(page,"productionEligible") ||
            page.value("challenge") != pageChallenge ||
            (!automaticUser && page.value("user") != state.user))
            return reject(QStringLiteral("当前页面确认与请求不匹配。"));
        if (page.value("page").isNull()) {
            diagnosticStage = capture_diagnostic::Fault::NoPage;
            recordFirst();
            // A correlated refusal before begin has acquired no writer hold.
            // Keep the authenticated control channel for a fresh user request.
            state.retryable_before_begin = true;
            state.writer_qualification_revoked = true;
            return automaticUser
                ? QStringLiteral("当前酒馆页面尚不能一起保存，本次未开始。请检查是否已打开酒馆；多个页面的接续暂未完成支持，请勿直接关闭未保存的页面。")
                : QStringLiteral("当前页面登录已失效，本次未开始。请在酒馆重新登录后再试。");
        }
        if (!page.value("page").isString() ||
            !QRegularExpression(QStringLiteral("^[A-Za-z0-9_-]{43}$")).match(page.value("page").toString()).hasMatch())
            return reject(QStringLiteral("未收到匹配用户的活页面，未停止实例。"));
        if (automaticUser) {
            if (!page.value("user").isString()) return reject(QStringLiteral("无法确认当前酒馆，本次未开始。"));
            const auto selectedUser = page.value("user").toString();
            if (selectedUser.isEmpty() || selectedUser.toUtf8().size() > 256 ||
                std::any_of(selectedUser.cbegin(), selectedUser.cend(), [](QChar c) { return c.unicode() < 32 || c.unicode() == 127; }))
                return reject(QStringLiteral("无法确认当前酒馆，本次未开始。"));
            state.user = selectedUser;
        }
        state.page = page.value("page").toString();
        diagnosticStage = capture_diagnostic::Fault::BeginSend;
        if (!send(QJsonObject{{"kind", "begin-scoped"}, {"page", state.page}, {"job", state.job},
                              {"instance", QString::fromStdString(m_spec->instance_id)}, {"timeoutMs", static_cast<int>(remaining())}}))
            return reject(QStringLiteral("活宿主排空请求发送失败。"));
        QJsonObject started, claimed;
        const auto drainFailure=[&](const QString& stage,const QJsonObject& message) {
            QString tag=QString::fromStdString(failure);
            if(tag.isEmpty()) {
                const auto kind=message.value("kind").toString();
                tag=(kind=="private-command-rejected"||kind=="private-command-failed"||kind=="private-command-invalidated")
                    ? kind : QStringLiteral("unexpected-response");
                if(kind=="private-command-invalidated" && message.value("reason")=="deadline")tag+="/deadline";
            }
            return reject(QStringLiteral("活宿主未完成本作业的排空观察（%1：%2）。").arg(stage,tag));
        };
        diagnosticStage = capture_diagnostic::Fault::DrainStarted;
        if (!receive(started) || started.size() != 3 || started.value("kind") != QStringLiteral("private-command-started") ||
            started.value("job") != state.job)
            return drainFailure(QStringLiteral("开始"),started);
        diagnosticStage = capture_diagnostic::Fault::DrainClaimed;
        if (!receive(claimed) || claimed.size() != 7 ||
            claimed.value("kind") != QStringLiteral("private-command-claimed") || claimed.value("job") != state.job ||
            claimed.value("observation") != QStringLiteral("at-send-only") ||
            !diagnostic_false(claimed, "fullStateComplete") || !diagnostic_false(claimed, "exportReady"))
            return drainFailure(QStringLiteral("排空确认"),claimed);
    }
    if(begin) {
        diagnosticStage = capture_diagnostic::Fault::BrowserState;
        QByteArray payload; QString expectedDigest; qint64 expectedSize=-1;
        constexpr qint64 maxStateBytes=8*1024*1024;
        do {
            const qint64 offset=payload.size();
            if(!send(QJsonObject{{"kind","read-browser-state-v1"},{"job",state.job},
                    {"offset",offset},{"length",16384}}))
                return reject(QStringLiteral("浏览器状态读取请求失败。"));
            QJsonObject chunk;
            if(!receive(chunk) || chunk.size()!=7 || chunk["kind"]!="private-browser-state-chunk-v1" ||
               chunk["job"]!=state.job || !chunk["offset"].isDouble() ||
               chunk["offset"].toDouble()!=static_cast<double>(offset) || !chunk["totalBytes"].isDouble() ||
               !chunk["sha256"].isString() || !chunk["dataBase64"].isString()) {
                QString tag=QString::fromStdString(failure);
                if(tag.isEmpty()) {
                    const auto kind=chunk.value("kind").toString();
                    tag=(kind=="private-command-rejected"||kind=="private-command-failed"||kind=="private-command-invalidated")
                        ? kind : QStringLiteral("chunk-fields-or-binding");
                }
                return reject(QStringLiteral("浏览器状态块绑定不匹配（%1）。").arg(tag));
            }
            const double total=chunk["totalBytes"].toDouble();
            if(total<1 || total>maxStateBytes || total!=static_cast<double>(static_cast<qint64>(total)))
                return reject(QStringLiteral("浏览器状态大小无效。"));
            const auto digest=chunk["sha256"].toString();
            if(!QRegularExpression(QStringLiteral("^[a-f0-9]{64}$")).match(digest).hasMatch())
                return reject(QStringLiteral("浏览器状态摘要无效。"));
            if(expectedSize<0){expectedSize=static_cast<qint64>(total);expectedDigest=digest;}
            if(total!=expectedSize || digest!=expectedDigest)
                return reject(QStringLiteral("浏览器状态传输期间发生变化。"));
            const auto encoded=chunk["dataBase64"].toString().toLatin1();
            const auto bytes=QByteArray::fromBase64(encoded,QByteArray::AbortOnBase64DecodingErrors);
            if(bytes.isEmpty() || bytes.size()>16384 || bytes.toBase64()!=encoded ||
               offset+bytes.size()>expectedSize)
                return reject(QStringLiteral("浏览器状态块格式或预算无效。"));
            payload+=bytes;
        } while(payload.size()<expectedSize);
        if(QString::fromLatin1(QCryptographicHash::hash(payload,QCryptographicHash::Sha256).toHex())!=expectedDigest)
            return reject(QStringLiteral("浏览器状态完整摘要不匹配。"));
        QJsonParseError parseError;
        const auto envelopeDoc=QJsonDocument::fromJson(payload,&parseError);
        const auto envelope=envelopeDoc.object();const auto binding=envelope["binding"].toObject();
        if(parseError.error!=QJsonParseError::NoError || !envelopeDoc.isObject() || envelope.size()!=6 ||
           envelope["schema"]!=1 || envelope["kind"]!="stsync-browser-state-v1" || binding.size()!=7 ||
           binding["instance"].toString()!=QString::fromStdString(m_spec->instance_id) ||
           binding["job"].toString()!=state.job || binding["user"].toString()!=state.user ||
           binding["document"].toString()!=state.page)
            return reject(QStringLiteral("浏览器状态来源或作业不匹配。"));
        for(const auto* key:{"instance","bootId","job","user","document","chatId","nonce"}) {
            const auto value=binding[QLatin1String(key)];
            if(!value.isString() || value.toString().isEmpty() || value.toString().size()>1024 || value.toString().contains(QChar(0)))
                return reject(QStringLiteral("浏览器状态绑定字段无效。"));
        }
        if(!envelope["payloadJson"].isString() || !envelope["payloadBytes"].isDouble() || !envelope["sha256"].isString())
            return reject(QStringLiteral("浏览器状态正文格式无效。"));
        const auto stateBytes=envelope["payloadJson"].toString().toUtf8();
        if(stateBytes.isEmpty() || envelope["payloadBytes"].toDouble()!=static_cast<double>(stateBytes.size()) ||
           envelope["sha256"].toString()!=QString::fromLatin1(QCryptographicHash::hash(stateBytes,QCryptographicHash::Sha256).toHex()))
            return reject(QStringLiteral("浏览器状态正文摘要不匹配。"));
        state.browser_state=std::move(payload);
    }
    diagnosticStage = capture_diagnostic::Fault::Observe;
    const QByteArray random = QUuid::createUuid().toRfc4122() + QUuid::createUuid().toRfc4122();
    const QString challenge = QString::fromLatin1(random.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
    if (state.sequence >= 1000000) return reject(QStringLiteral("活宿主观察序列已耗尽。"));
    ++state.sequence;
    if (!send(QJsonObject{{"kind", "observe-scoped-v1"}, {"job", state.job}, {"challenge", challenge},
                          {"sequence", static_cast<qint64>(state.sequence)}}))
        return reject(QStringLiteral("活宿主复核发送失败。"));
    QJsonObject observation;
    if (!receive(observation) || observation.size() != 9 || observation.value("kind") != QStringLiteral("private-command-observation-v1") ||
        observation.value("job") != state.job || observation.value("challenge") != challenge ||
        !observation.value("sequence").isDouble() || observation.value("sequence").toDouble() != static_cast<double>(state.sequence) ||
        !observation.value("current").isBool() || !observation.value("current").toBool() ||
        observation.value("observation") != QStringLiteral("at-send-only") ||
        !diagnostic_false(observation, "fullStateComplete") || !diagnostic_false(observation, "exportReady") ||
        !private_live_binding_matches()) return reject(QStringLiteral("活宿主最终观察失效或不匹配。"));
    if(state.candidate) {
        diagnosticStage = capture_diagnostic::Fault::Qualification;
        // Full hashes were checked with write protection before begin. Keep
        // those exact handles and namespace watch current throughout this hold.
        const auto verifySource=[&] {
            const auto sourceRoot=canonical_managed_source_root(QString::fromStdString(path_to_utf8(m_spec->instance_directory)));
            return !sourceRoot.isEmpty() &&
                m_spec->verified_candidate==state.candidate &&
                state.candidate->supportedProfile()==QStringLiteral("pinned-tracked-source-only-v1") &&
                state.capture_candidate&&state.capture_candidate->capture_current(sourceRoot,
                    QString::fromStdString(m_spec->instance_id),state.candidate->profileId()) && private_live_binding_matches();
        };
        if(state.writer_qualification_revoked||!verifySource())
            return reject(QStringLiteral("受信候选程序在捕获资格复核时变化。"));
        if(state.sequence>=1000000)return reject(QStringLiteral("写者挑战序列已耗尽。"));
        ++state.sequence; // Host shares one strict sequence across both commands.
        const auto qualificationRandom=QUuid::createUuid().toRfc4122()+QUuid::createUuid().toRfc4122();
        const auto qualificationChallenge=QString::fromLatin1(qualificationRandom.toBase64(
            QByteArray::Base64UrlEncoding|QByteArray::OmitTrailingEquals));
        if(!send(QJsonObject{{"kind","qualify-capture-v1"},{"job",state.job},
                 {"challenge",qualificationChallenge},{"sequence",static_cast<qint64>(state.sequence)}}))
            return reject(QStringLiteral("无法发起受支持写者的实际浏览器挑战。"));
        QJsonObject reply;
        if(!receive(reply)||reply.size()!=3||reply["kind"]!="private-capture-qualification-v1"||
           !reply["captureQualification"].isObject())
            return reject(QStringLiteral("受支持候选没有返回持续写者资格。"));
        const auto proof=reply["captureQualification"].toObject();
        const auto envelope=QJsonDocument::fromJson(state.browser_state).object();
        const auto binding=envelope["binding"].toObject();
        if(proof.size()!=13||proof["kind"]!="supported-writer-hold-v1"||
           proof["writerPolicy"]!="pinned-textgen-single-chat-v1"||
           !proof["stickyCurrent"].isBool()||!proof["stickyCurrent"].toBool()||
           proof["challenge"]!=qualificationChallenge||!proof["sequence"].isDouble()||
           proof["sequence"].toDouble()!=static_cast<double>(state.sequence)||
           !proof["holdEpoch"].isString()||!QRegularExpression(QStringLiteral("^[A-Za-z0-9_-]{43}$")).match(proof["holdEpoch"].toString()).hasMatch()||
           proof["browserSha256"].toString()!=QString::fromLatin1(QCryptographicHash::hash(state.browser_state,QCryptographicHash::Sha256).toHex()))
            return reject(QStringLiteral("受支持写者资格的挑战、序列、状态或浏览器摘要无效。"));
        for(const auto* key:{"bootId","instance","job","document","user","nonce"})
            if(proof[QLatin1String(key)]!=binding[QLatin1String(key)])
                return reject(QStringLiteral("受支持写者资格与导出浏览器来源不一致。"));
        if(begin) {
            if(state.writer_initial_sequence||!state.writer_qualification.isEmpty())
                return reject(QStringLiteral("写者持有期不能重新建立。"));
            state.writer_initial_sequence=state.sequence;
        } else {
            auto stable=proof;stable.remove("sequence");stable.remove("challenge");
            auto previous=state.writer_qualification;previous.remove("sequence");previous.remove("challenge");
            if(!state.writer_initial_sequence||state.writer_initial_sequence>=state.sequence||stable!=previous)
                return reject(QStringLiteral("捕获期间写者持有期已变化或被重建。"));
        }
        if(!verifySource())return reject(QStringLiteral("写者挑战期间来源程序或授权发生变化。"));
        state.writer_qualification=proof;state.writer_verified_sequence=state.sequence;
    }
    state.observed = true;
    // No stop(), VSS, source issuance or publication occurs here. The owned
    // process and runner maintenance stay held until an explicit terminal release.
    return {};
}

void TavernRunner::apply_state(InstanceState state, const std::string& detail) {
    m_state = state;
    m_detail = detail;
    emit state_changed(status());
}

void TavernRunner::set_spec(const TavernLaunchSpec& spec, bool defer_refresh) {
    if (m_asyncBusy || maintenance()) {
        emit attention_required(QStringLiteral("实例操作或维护进行中，请完成后再更换实例。"));
        return;
    }
    const bool sameInstance = m_spec && m_spec->instance_id == spec.instance_id &&
        m_spec->instance_directory.lexically_normal() == spec.instance_directory.lexically_normal();
    m_spec = spec;
    ++m_specRevision;
    if (!sameInstance) {
        m_process.reset();
        m_intent = RunIntentState{};
        m_record.reset();
    }
    m_starting = false;
    m_stopping = false;
    // Profile saves for the same instance must not erase a manual stop/version
    // while the installer decides whether its old restart intent is still valid.
    if (defer_refresh) {
        if (sameInstance) emit state_changed(status());
        else apply_state(InstanceState::kStopped, "实例已配置，等待核对运行状态。");
    } else refresh();
}

bool TavernRunner::can_reconfigure() const {
    if (m_asyncBusy || maintenance() || m_starting || m_stopping || m_process ||
        m_intent.wants_running() || m_state == InstanceState::kRunning) return false;
    if (m_record && probe_managed_process(m_record->process) != ManagedProcessState::ProvenGone) return false;
    if (m_spec) {
        std::string error;
        const auto stored = m_store.load(m_spec->instance_id, &error);
        if (!error.empty() || (stored.intent_present && stored.intent.wants_running()) ||
            (stored.record && probe_managed_process(stored.record->process) != ManagedProcessState::ProvenGone)) return false;
    }
    return true;
}

QString TavernRunner::set_service_port(std::uint16_t port) {
    if (m_asyncBusy || maintenance()) return QStringLiteral("实例操作或维护进行中，请稍候。");
    if (!m_spec.has_value() || port == 0) {
        return QStringLiteral("酒馆实例尚未配置有效端口。");
    }
    const TavernStatus current = status();
    if (current.process_live || current.service_reachable || m_starting || m_stopping) {
        return QStringLiteral("酒馆仍在运行，暂时不能更换端口。");
    }
    m_spec->port = port;
    ++m_specRevision;
    request_refresh();
    return QString();
}

TavernStatus TavernRunner::status() const {
    if (m_asyncBusy && m_cachedStatus) return *m_cachedStatus;
    TavernStatus status;
    status.state = m_state;
    status.detail = m_detail;
    status.intent_version = m_intent.intent_version;
    status.generation = m_record.has_value() ? m_record->generation : m_intent.last_generation;

    bool live = false;
    if (m_process != nullptr) {
        live = m_process->is_running();
    } else if (m_record.has_value() && m_record->process.present()) {
        live = probe_managed_process(m_record->process) == ManagedProcessState::MatchingLive;
    }
    status.process_live = live;
    // Only a process whose recorded identity still matches is managed by us.
    status.process_managed = live;
    status.pid = m_record.has_value() ? m_record->process.pid : 0;
    // The service fact is settled by refresh()/recover() and carried by the
    // state, so reading the status never blocks on the network.
    status.service_reachable = m_state == InstanceState::kRunning;
    return status;
}

TavernStatus TavernRunner::refresh() {
    if (m_asyncBusy) return status();
    if (!m_spec.has_value()) {
        apply_state(InstanceState::kUnconfigured, "尚未选择实例。");
        return status();
    }

    std::string read_error;
    const StoredRunState stored = m_store.load(m_spec->instance_id, &read_error);
    if (!read_error.empty()) {
        apply_state(InstanceState::kFaulted, read_error);
        return status();
    }
    if (stored.intent_present) {
        m_intent = stored.intent;
    }
    if (stored.record_present) {
        m_record = stored.record;
    } else if (!m_process) {
        m_record.reset();
    }

    ManagedProcessState receipt_state = ManagedProcessState::ProvenGone;
    if (m_record) {
        const QString binding_error = receipt_binding_error(*m_record, *m_spec, &receipt_state);
        if (!binding_error.isEmpty()) {
            apply_state(InstanceState::kFaulted, binding_error.toStdString());
            return status();
        }
    }

    if (m_process &&
        (receipt_state != ManagedProcessState::MatchingLive || !m_record ||
         !(m_process->child().identity == m_record->process))) {
        apply_state(InstanceState::kFaulted, "运行控制对象的回执未能确认，请先安全停止实例。");
        return status();
    }

    RunObservation observation;
    observation.recorded_process_live =
        receipt_state == ManagedProcessState::MatchingLive;
    const PortProbe port = probe_port(m_spec->port);
    observation.port_in_use = port.state == PortState::kInUse;
    const ServiceProbe service = port.state == PortState::kInUse
        ? probe_http(local_service_url(m_spec->port)) : ServiceProbe{};
    observation.service_available = service.reachable;
    observation.detail = port.detail;

    if (!observation.recorded_process_live) {
        const std::uint32_t excludePid = m_record ? m_record->process.pid : 0;
        const ExternalTavernProbe external =
            probe_external_tavern_in_directory(m_spec->instance_directory, excludePid);
        if (external.detected) {
            std::string extDetail;
            if (port.state == PortState::kInUse) {
                extDetail = "检测到当前目录的酒馆已由外部程序启动（PID " +
                            std::to_string(external.pid) + "），正在使用端口 " +
                            std::to_string(m_spec->port) +
                            "。如需由 ST-Sync 管理或同步，请先在外部程序中停止。";
            } else {
                extDetail = "检测到当前目录的酒馆已由外部程序启动（PID " +
                            std::to_string(external.pid) +
                            "）。为避免数据冲突，请先在外部程序中停止后再启动或同步。";
            }
            apply_state(InstanceState::kFaulted, extDetail);
            return status();
        }
    }

    const ReconciledRun reconciled = reconcile_run(m_intent, m_record, observation);
    std::string detail = reconciled.detail;
    switch (reconciled.action) {
        case RunReconcileAction::kAdoptLive:
            apply_state(service.reachable ? InstanceState::kRunning : InstanceState::kStarting,
                        service.reachable ? "实例正在运行，服务可用。"
                                          : "已接管实例进程，服务仍在准备。");
            break;
        case RunReconcileAction::kStartFresh:
            apply_state(InstanceState::kStopped, "实例未在运行，可以启动。");
            break;
        case RunReconcileAction::kExternalLive:
            apply_state(InstanceState::kFaulted,
                        "端口 " + std::to_string(m_spec->port) +
                            " 已被其它程序占用，请在设置中更换端口或关闭占用程序。");
            break;
        case RunReconcileAction::kStopStale:
            apply_state(InstanceState::kFaulted, detail);
            break;
        case RunReconcileAction::kRecordStale:
            apply_state(InstanceState::kStopped, detail);
            break;
        case RunReconcileAction::kStayStopped:
            apply_state(InstanceState::kStopped, detail);
            break;
    }
    return status();
}

QString TavernRunner::start(bool automatic) {
    if (maintenance()) return QStringLiteral("实例维护中，请等待文件操作完成。");
    if (m_asyncBusy) return QStringLiteral("实例操作进行中，请稍候。");
    if (m_cancel && m_cancel->load()) return QStringLiteral("启动请求已取消。");
    if (!m_spec.has_value()) {
        return QStringLiteral("尚未选择实例，无法启动。");
    }
    if (m_starting) {
        return QStringLiteral("实例正在启动中，请稍候。");
    }

    // The store is the truth: a decision made before a manual stop must not
    // start anything, and a live process with our identity is adopted.
    std::string read_error;
    const StoredRunState stored = m_store.load(m_spec->instance_id, &read_error);
    if (!read_error.empty()) {
        apply_state(InstanceState::kFaulted, read_error);
        return to_qstring(read_error);
    }
    if (stored.intent_present) {
        m_intent = stored.intent;
    }
    if (stored.record_present) {
        m_record = stored.record;
    }

    ManagedProcessState receipt_state = ManagedProcessState::ProvenGone;
    if (m_record) {
        const QString binding_error = receipt_binding_error(*m_record, *m_spec, &receipt_state);
        if (!binding_error.isEmpty()) {
            apply_state(InstanceState::kFaulted, binding_error.toStdString());
            return binding_error;
        }
    }

    if (m_process &&
        (receipt_state != ManagedProcessState::MatchingLive || !m_record ||
         !(m_process->child().identity == m_record->process))) {
        apply_state(InstanceState::kFaulted, "运行控制对象的回执未能确认，请先安全停止实例。");
        return QStringLiteral("运行控制对象的回执未能确认，未启动新进程。");
    }

    if (automatic && stored.intent_present && !m_intent.wants_running()) {
        // The user stopped the instance after the automatic restart was
        // decided, so the older decision stays cancelled: the stored intent
        // wins over it.
        const std::string detail = "维护任务已过期，实例保持停止。";
        apply_state(InstanceState::kStopped, detail);
        return to_qstring(detail);
    }

    if (m_process != nullptr && m_process->is_running()) {
        const ServiceProbe service = probe_http(local_service_url(m_spec->port));
        apply_state(service.reachable ? InstanceState::kRunning : InstanceState::kStarting,
                    service.reachable ? "实例已经在运行。" : "实例进程已经在运行，服务仍在准备。");
        return QString();
    }
    if (receipt_state == ManagedProcessState::MatchingLive) {
        const ServiceProbe service = probe_http(local_service_url(m_spec->port));
        apply_state(service.reachable ? InstanceState::kRunning : InstanceState::kStarting,
                    service.reachable ? "已接管正在运行的实例。" : "已接管实例进程，服务仍在准备。");
        return QString();
    }

    if(!m_spec->candidate_profile_id.empty()) {
        if(!m_spec->private_windows_channel)
            return QStringLiteral("候选核验与启动模式不一致，未启动。");
        apply_state(InstanceState::kPreparing,"正在核验酒馆程序与运行组件。");
        const auto cancelled=[this]{return m_cancel&&m_cancel->load();};
        const auto root=canonical_managed_source_root(QString::fromStdString(path_to_utf8(m_spec->instance_directory)));
        const auto data=QFileInfo(QString::fromStdString(path_to_utf8(m_spec->data_directory))).canonicalFilePath();
        if(root.isEmpty()||data.isEmpty()||data.compare(root+"/data",Qt::CaseInsensitive)!=0)
            return QStringLiteral("受管候选的实例与资料目录绑定已变化，未启动。");
        QString failure;
        m_spec->verified_candidate=VerifiedManagedCandidate::verify(root,
            QString::fromStdString(m_spec->instance_id),QString::fromStdString(m_spec->candidate_profile_id),
            QString::fromStdString(m_spec->entry_relative_path),&failure,cancelled);
        if(cancelled()) {
            m_spec->verified_candidate.reset();
            return QStringLiteral("启动请求已取消。");
        }
        if(!m_spec->verified_candidate) {
            apply_state(InstanceState::kFaulted,failure.toStdString());
            return failure;
        }
    }

    // Ensure no external SillyTavern is already running from this exact instance directory.
    const ExternalTavernProbe external =
        probe_external_tavern_in_directory(m_spec->instance_directory);
    if (external.detected) {
        const std::string detail =
            "检测到当前目录的酒馆已由外部程序启动（PID " + std::to_string(external.pid) +
            "），请先在外部程序中停止后再启动。";
        apply_state(InstanceState::kFaulted, detail);
        emit attention_required(to_qstring(detail));
        return to_qstring(detail);
    }

    // A new process requires a confirmed free port. Timeout or an unavailable
    // probe cannot establish that an unmanaged listener is absent.
    const PortProbe port = probe_port(m_spec->port);
    if (port.state == PortState::kInUse) {
        // An unmanaged process holds the port: it is reported and left alone.
        const std::string detail =
            "端口 " + std::to_string(m_spec->port) + " 已被其它程序占用，未启动实例。";
        apply_state(InstanceState::kFaulted, detail);
        emit attention_required(to_qstring(detail));
        return to_qstring(detail);
    }
    if (port.state != PortState::kFree) {
        apply_state(InstanceState::kFaulted, port.detail);
        return to_qstring(port.detail);
    }
    if(m_cancel&&m_cancel->load())return QStringLiteral("启动请求已取消。");

    const QString data_root_error = prepare_data_root(*m_spec);
    if (!data_root_error.isEmpty()) {
        apply_state(InstanceState::kFaulted, data_root_error.toStdString());
        return data_root_error;
    }

    // A start is a launch request; a user start advances the intent version, an
    // automatic restore keeps it, and the generation is always new.
    m_intent = apply_intent(m_intent, RunIntent::kRunning, !automatic);
    const std::uint64_t generation = next_generation(m_intent, m_record);
    m_intent.last_generation = generation;

    std::string error;
    if (!m_store.save_intent(m_spec->instance_id, m_intent, &error)) {
        apply_state(InstanceState::kFaulted, error);
        return to_qstring(error);
    }

    ProcessStartRequest request;
    std::error_code launch_error;
    if (!std::filesystem::is_directory(m_spec->instance_directory, launch_error)) {
        const std::string detail = "酒馆工作目录不存在或无法访问，请检查实例目录后重试。";
        apply_state(InstanceState::kFaulted, detail);
        return to_qstring(detail);
    }
    if (!std::filesystem::is_regular_file(m_spec->executable, launch_error)) {
        const std::string detail = "运行程序不存在或无法访问，请检查 Node.js 安装位置后重试。";
        apply_state(InstanceState::kFaulted, detail);
        return to_qstring(detail);
    }
    request.executable = m_spec->executable;
    request.arguments = m_spec->arguments;
    if (!m_spec->data_directory.empty()) {
        const std::filesystem::path config_file = m_spec->data_directory / "config.yaml";
        // Both arguments point into the selected instance's dedicated data
        // root, leaving installation and other user data outside this run.
        request.arguments.push_back("--configPath");
        request.arguments.push_back(path_to_utf8(config_file));
        request.arguments.push_back("--dataRoot");
        request.arguments.push_back(path_to_utf8(m_spec->data_directory));
    }
    request.working_directory = m_spec->instance_directory;
    request.environment = m_spec->environment;
    request.detached_console = false;
    request.port = m_spec->port;
    request.output_file = m_spec->log_file;
    request.private_windows_channel = m_spec->private_windows_channel;

    m_starting = true;
    apply_state(InstanceState::kPreparing, "正在启动实例。");
    if (m_cancel && m_cancel->load()) { m_starting = false; return QStringLiteral("启动请求已取消。"); }
    const ProcessStartResult started = start_process(request);
    if (!started.ok()) {
        m_starting = false;
        apply_state(InstanceState::kFaulted, started.error);
        return to_qstring(started.error);
    }
    m_process = started.handle;

    RunRecord record;
    record.instance_id = m_spec->instance_id;
    record.generation = generation;
    record.process = m_process->child().identity;
    record.intent_version = m_intent.intent_version;
    record.started_utc = now_utc_text();
    record.entry_relative_path = m_spec->entry_relative_path;
    record.working_directory = path_to_utf8(m_spec->instance_directory);
    record.data_directory = path_to_utf8(m_spec->data_directory);
    record.port = m_spec->port;
    m_record = record;

    std::string save_error;
    if (!m_store.save_record(record, &save_error)) {
        // The instance is running, but its receipt could not be stored: say so
        // instead of pretending the next session can recognize it.
        emit output_line(to_qstring(save_error));
    }

    const ServiceProbe service = wait_for_service(m_spec->port, 3000, m_cancel);
    m_starting = false;
    if (service.reachable) {
        apply_state(InstanceState::kRunning, "实例已启动，服务可用。");
    } else {
        apply_state(InstanceState::kStarting, "实例进程已启动，服务仍在准备。");
    }
    return QString();
}

QString TavernRunner::stop(bool manual, std::uint32_t graceful_timeout_ms) {
    if (m_asyncBusy) return QStringLiteral("实例操作进行中，请稍候。");
    if (!m_spec.has_value()) {
        return QStringLiteral("尚未选择实例，无法停止。");
    }
    if (m_stopping) {
        return QStringLiteral("实例正在停止中，请稍候。");
    }
    // Even releasing an exited process handle may kill descendants through a
    // kill-on-close job. Guarded bookkeeping must neither adopt nor reset one.
    if (m_stopGuard && m_process)
        return QStringLiteral("运行宿主仍持有进程控制对象，未修改意图、记录或对象所有权。");
    m_stopping = true;
    // Deferred GUI configuration may not have probed the store yet. Preserve
    // monotonic intent versions and recover the recorded process before stopping.
    std::string read_error;
    const StoredRunState stored = m_store.load(m_spec->instance_id, &read_error);
    if (m_stopGuard) {
        const auto& expected = *m_stopGuard;
        const bool matches = read_error.empty() &&
            stored.intent_present == expected.intent_present &&
            stored.record_present == expected.record_present &&
            (!stored.intent_present || run_intent_to_json(stored.intent) == run_intent_to_json(expected.intent)) &&
            (!stored.record_present || run_record_to_json(*stored.record) == run_record_to_json(*expected.record));
        // The guarded operation acts only on the exact receipt checked by its
        // coordinator, never a newer or different process loaded by the worker.
        if (!matches) {
            m_stopping = false;
            return QStringLiteral("运行记录在停止前已变化，未修改意图或结束进程。");
        }
        const auto observed = stored.record_present ? probe_managed_process(stored.record->process)
                                                    : ManagedProcessState::ProvenGone;
        if (observed != ManagedProcessState::ProvenGone) {
            m_stopping = false;
            return QStringLiteral("受控进程尚未确认退出，身份绑定停止未开放，未修改意图或结束进程。");
        }
    }
    if (!read_error.empty()) {
        m_stopping = false;
        return to_qstring(read_error);
    }
    ManagedProcessState receipt_state = ManagedProcessState::ProvenGone;
    const auto& stopping_record = stored.record ? stored.record : m_record;
    if (!m_stopGuard && stopping_record) {
        const QString binding_error = receipt_binding_error(*stopping_record, *m_spec, &receipt_state);
        if (!binding_error.isEmpty()) {
            m_stopping = false;
            apply_state(InstanceState::kFaulted, binding_error.toStdString());
            return binding_error;
        }
    }
    if (!m_stopGuard && m_process && !stopping_record) {
        m_stopping = false;
        return QStringLiteral("运行宿主缺少目录绑定回执，未结束进程或释放控制对象。");
    }
    if (!m_stopGuard && m_process && m_process->is_running() &&
        (receipt_state != ManagedProcessState::MatchingLive || !stopping_record ||
         !(m_process->child().identity == stopping_record->process))) {
        m_stopping = false;
        return QStringLiteral("进程控制对象与回执不一致，未结束进程或释放控制对象。");
    }
#if defined(__APPLE__)
    if (!m_stopGuard && receipt_state == ManagedProcessState::MatchingLive &&
        (!m_process || !m_process->is_running())) {
        // A child may exit between the receipt probe and waitpid. Confirm that
        // transition rather than blocking a normal close after natural exit.
        if (stopping_record && probe_managed_process(stopping_record->process) == ManagedProcessState::ProvenGone) {
            receipt_state = ManagedProcessState::ProvenGone;
        } else {
            m_stopping = false;
            return QStringLiteral("当前会话没有可证明所有权的进程控制对象，未修改意图或停止进程。请在原运行环境安全停止实例。");
        }
    }
#endif
    if (stored.intent_present) m_intent = stored.intent;
    if (stored.record_present) m_record = stored.record;

    // The intent is stored first: a manual stop must outlive an automatic
    // restart decision even when no process is found afterwards.
    m_intent = apply_intent(m_intent, RunIntent::kStopped, manual);
    std::string error;
    if (!m_store.save_intent(m_spec->instance_id, m_intent, &error)) {
        m_stopping = false;
        apply_state(InstanceState::kFaulted, error);
        return to_qstring(error);
    }

    apply_state(InstanceState::kStopping, "正在停止实例。");

    // Guarded source-pause is deliberately bookkeeping-only. In particular,
    // a zombie can be ProvenGone to the strict probe but still look live to the
    // legacy bool probe. Never fall through to a signalling path in this mode.
    const bool handle_live = !m_stopGuard && m_process != nullptr && m_process->is_running();
    const bool recorded_live = !m_stopGuard && receipt_state == ManagedProcessState::MatchingLive;

    if (!handle_live && !recorded_live) {
        // Nothing of ours runs: only the receipt is cleared, and the intent
        // stays "stopped" so no old task can bring the instance back.
        if (m_record.has_value()) {
            std::string clear_error;
            if (!m_store.clear_record(m_spec->instance_id, &clear_error)) {
                emit output_line(to_qstring(clear_error));
            }
            m_record.reset();
        }
        m_process.reset();
        m_stopping = false;
        apply_state(InstanceState::kStopped, "实例已停止。");
        return QString();
    }

    bool stopped = false;
    if (handle_live) {
        stopped = m_process->request_stop(graceful_timeout_ms);
        if (!stopped) {
            stopped = m_process->force_stop();
        }
    } else if (m_record.has_value()) {
        stopped = terminate_recorded_process(m_record->process);
    }
    m_stopping = false;

    if (!stopped) {
        const std::string detail = "无法结束实例进程，请在任务管理器中确认后重试。";
        apply_state(InstanceState::kFaulted, detail);
        return to_qstring(detail);
    }

    m_process.reset();
    if (m_record.has_value()) {
        m_record->stopped_utc = now_utc_text();
        std::string save_error;
        if (!m_store.save_record(*m_record, &save_error)) {
            emit output_line(to_qstring(save_error));
        }
    }
    apply_state(InstanceState::kStopped, "实例已停止。");
    return QString();
}

ReconciledRun TavernRunner::recover() {
    if (m_asyncBusy || maintenance()) {
        ReconciledRun blocked; blocked.action = RunReconcileAction::kStayStopped;
        blocked.detail = "实例操作或维护进行中，未执行恢复。";
        return blocked;
    }
    if (!m_spec.has_value()) {
        ReconciledRun reconciled;
        reconciled.action = RunReconcileAction::kStayStopped;
        reconciled.detail = "尚未选择实例。";
        apply_state(InstanceState::kUnconfigured, reconciled.detail);
        return reconciled;
    }

    std::string read_error;
    const StoredRunState stored = m_store.load(m_spec->instance_id, &read_error);
    if (!read_error.empty()) {
        apply_state(InstanceState::kFaulted, read_error);
        ReconciledRun blocked; blocked.action = RunReconcileAction::kStayStopped;
        blocked.detail = read_error; return blocked;
    }
    m_intent = stored.intent_present ? stored.intent : RunIntentState{};
    if (stored.record_present) m_record = stored.record;
    else if (!m_process) m_record.reset();

    ManagedProcessState receipt_state = ManagedProcessState::ProvenGone;
    if (m_record) {
        const QString binding_error = receipt_binding_error(*m_record, *m_spec, &receipt_state);
        if (!binding_error.isEmpty()) {
            apply_state(InstanceState::kFaulted, binding_error.toStdString());
            ReconciledRun blocked; blocked.action = RunReconcileAction::kStayStopped;
            blocked.detail = binding_error.toStdString(); return blocked;
        }
    }

    if (m_process &&
        (receipt_state != ManagedProcessState::MatchingLive || !m_record ||
         !(m_process->child().identity == m_record->process))) {
        apply_state(InstanceState::kFaulted, "运行控制对象的回执未能确认，请先安全停止实例。");
        ReconciledRun blocked; blocked.action = RunReconcileAction::kStayStopped;
        blocked.detail = "运行控制对象的回执未能确认，未执行恢复。"; return blocked;
    }

    RunObservation observation;
    observation.recorded_process_live =
        receipt_state == ManagedProcessState::MatchingLive;
    const PortProbe port = probe_port(m_spec->port);
    observation.port_in_use = port.state == PortState::kInUse;
    const ServiceProbe service = port.state == PortState::kInUse
        ? probe_http(local_service_url(m_spec->port)) : ServiceProbe{};
    observation.service_available = service.reachable;
    observation.detail = port.detail;

    const ReconciledRun reconciled = reconcile_run(m_intent, m_record, observation);
    switch (reconciled.action) {
        case RunReconcileAction::kAdoptLive:
            apply_state(service.reachable ? InstanceState::kRunning : InstanceState::kStarting,
                        service.reachable ? "已接管正在运行的实例。"
                                          : "已接管实例进程，服务仍在准备。");
            break;
        case RunReconcileAction::kStartFresh:
            if (m_intent.wants_running()) {
                // The user still wants it running, so the restore may proceed;
                // start() reads the store again and refuses on an occupied port.
                apply_state(InstanceState::kStopped, "实例未在运行，将按运行意图启动。");
                const QString failure = start(true);
                if (!failure.isEmpty()) {
                    emit attention_required(failure);
                }
            } else {
                apply_state(InstanceState::kStopped, "实例未在运行。");
            }
            break;
        case RunReconcileAction::kExternalLive:
            apply_state(InstanceState::kFaulted, reconciled.detail);
            emit attention_required(to_qstring(reconciled.detail));
            break;
        case RunReconcileAction::kStopStale:
            apply_state(InstanceState::kStopping, reconciled.detail);
            stop(true, 8000);
            break;
        case RunReconcileAction::kRecordStale: {
            std::string clear_error;
            if (!m_store.clear_record(m_spec->instance_id, &clear_error)) {
                emit output_line(to_qstring(clear_error));
            }
            m_record.reset();
            m_process.reset();
            apply_state(InstanceState::kStopped, "运行回执已失效，已清理。");
            break;
        }
        case RunReconcileAction::kStayStopped:
            apply_state(InstanceState::kStopped, reconciled.detail);
            break;
    }
    return reconciled;
}

}  // namespace stsync::desktop


