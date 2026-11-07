#include "runtime/managed_source_pause.hpp"
#include "engine/toolchain.hpp"
#include <QFileInfo>
#include <QThread>
#include <QUuid>
#include <limits>

namespace stsync::desktop {
namespace {
QString canonical_directory(const std::filesystem::path& path) {
    if (path.empty()) return {};
    const QFileInfo info(QString::fromStdString(path_to_utf8(path)));
    return info.isDir() && !info.isSymLink() ? info.canonicalFilePath() : QString{};
}
bool same_source(const ManagedPauseFacts& a, const ManagedPauseFacts& b) {
    return !a.session.isEmpty() && a.session == b.session && !a.instance.isEmpty() &&
        a.instance == b.instance && !a.source_root.isEmpty() && a.source_root == b.source_root &&
        a.data_root == b.data_root && a.spec_revision == b.spec_revision && a.generation == b.generation;
}
QString fingerprint(const StoredRunState& stored) {
    protocol::JsonObject object;
    if (stored.intent_present) object.emplace_back("intent", run_intent_to_json(stored.intent));
    if (stored.record_present) object.emplace_back("record", run_record_to_json(*stored.record));
    return QString::fromStdString(protocol::write_canonical(protocol::JsonValue::object(std::move(object))));
}
}
bool managed_pause_matches(const ManagedPauseBinding& b, const ManagedPauseFacts& c) {
    return !b.task_id.isEmpty() && same_source(b.before, c) && c.intent_present &&
        c.intent_version == b.stopped_intent_version && c.intent == RunIntent::kStopped &&
        c.phase == InstanceState::kStopped && c.process_state == ManagedProcessState::ProvenGone && !c.busy &&
        (!c.process.present() || c.process == b.before.process) &&
        (b.stopped_store_fingerprint.isEmpty() || b.stopped_store_fingerprint == c.store_fingerprint);
}
bool managed_pause_restore_eligible(const ManagedPauseBinding& b, const ManagedPauseFacts& c) {
    return managed_pause_matches(b, c) && b.before.intent == RunIntent::kRunning &&
        b.before.phase == InstanceState::kRunning &&
        b.before.process_state == ManagedProcessState::MatchingLive && b.before.owned_handle;
}

ManagedSourcePause::ManagedSourcePause(TavernRunner& runner, TaskController& tasks, QObject* parent)
    : QObject(parent), m_runner(&runner), m_tasks(&tasks), m_monitor(this) {
    connect(&runner, &TavernRunner::operation_finished, this,
        [this](const QString& operation, const QString& error) { completed(operation, error); });
    connect(&runner, &TavernRunner::state_changed, this, [this](const TavernStatus&) {
        if (m_phase == Phase::ManagedStopped) validate();
    });
    connect(&runner, &QObject::destroyed, this, [this] {
        m_runner = nullptr;
        stop_with(Phase::Invalidated, QStringLiteral("运行宿主已关闭，停止凭据已失效。"));
    });
    connect(&tasks, &QObject::destroyed, this, [this] {
        m_tasks = nullptr;
        stop_with(Phase::Invalidated, QStringLiteral("任务协调器已关闭，停止凭据已失效。"));
    });
    connect(&tasks, &TaskController::finished, this, [this](const QString& id, const TaskController::Outcome&) {
        if (!m_reservation.isEmpty() && id == m_reservation)
            stop_with(Phase::Invalidated, QStringLiteral("目录任务已结束，停止凭据已撤销。"));
    });
    m_monitor.setInterval(100);
    connect(&m_monitor, &QTimer::timeout, this, [this] {
        if (m_cancellation && m_cancellation->load()) cancel();
        else if (m_phase == Phase::ManagedStopped) validate();
    });
}
ManagedSourcePause::~ManagedSourcePause() {
    Q_ASSERT(owner_thread());
    revoke();
    m_monitor.stop();
    if (m_runner) disconnect(m_runner, nullptr, this, nullptr);
    if (m_tasks) disconnect(m_tasks, nullptr, this, nullptr);
    release_owners();
}
bool ManagedSourcePause::owner_thread() const { return QThread::currentThread() == thread(); }
ManagedSourcePause::Phase ManagedSourcePause::phase() const { return owner_thread() ? m_phase : Phase::Idle; }
QString ManagedSourcePause::detail() const { return owner_thread() ? m_detail : QString{}; }

std::optional<ManagedPauseFacts> ManagedSourcePause::facts() const {
    if (!owner_thread() || !m_runner || !m_runner->m_spec) return std::nullopt;
    const auto& spec = *m_runner->m_spec;
    std::string store_error;
    const auto stored = m_runner->m_store.load(spec.instance_id, &store_error);
    if (!store_error.empty()) return std::nullopt;
    const auto status = m_runner->status();
    ManagedPauseFacts result;
    result.session = m_runner->m_sessionIdentity;
    result.instance = QString::fromStdString(spec.instance_id);
    result.source_root = canonical_directory(spec.instance_directory);
    result.data_root = canonical_directory(spec.data_directory);
    if (result.source_root.isEmpty() || (!spec.data_directory.empty() && result.data_root.isEmpty())) return std::nullopt;
    result.intent_present = stored.intent_present;
    result.record_present = stored.record_present;
    result.store_fingerprint = fingerprint(stored);
    result.spec_revision = m_runner->m_specRevision;
    result.generation = stored.intent.last_generation;
    result.intent_version = stored.intent.intent_version;
    result.intent = stored.intent.intent;
    if (stored.record_present) {
        const auto& record = *stored.record;
        if (!stored.intent_present || record.instance_id != spec.instance_id ||
            canonical_directory(path_from_utf8(record.working_directory)) != result.source_root ||
            record.entry_relative_path != spec.entry_relative_path || record.port != spec.port ||
            record.generation != stored.intent.last_generation || record.intent_version > stored.intent.intent_version ||
            !record.process.present() || record.process.creation_time_ticks == 0) return std::nullopt;
        result.process = record.process;
    }
    if (m_runner->m_process) return std::nullopt;
    const auto identity = result.process.present() ? result.process : m_binding.before.process;
    result.process_state = identity.present() ? probe_managed_process(identity) : ManagedProcessState::ProvenGone;
    result.phase = status.state;
    result.busy = m_runner->busy();
    return result;
}

bool ManagedSourcePause::begin(const QString& task_id, const QString& instance_id,
                               const QString& source_root, QString* error) {
    const auto reject = [&](const QString& text) { if (error) *error = text; return false; };
    if (!owner_thread() || !m_runner || !m_tasks ||
        m_runner->thread() != thread() || m_tasks->thread() != thread())
        return reject(QStringLiteral("停止协调器与运行宿主必须属于同一线程。"));
    if (!m_owner.isEmpty() || task_id.isEmpty() || !m_runner->spec() ||
        QString::fromStdString(m_runner->spec()->instance_id) != instance_id ||
        source_root.isEmpty() || canonical_directory(m_runner->spec()->instance_directory) != source_root)
        return reject(QStringLiteral("停止请求与当前实例或来源目录不匹配。"));
    // Closing a process owner can itself terminate descendants (for example a
    // Windows kill-on-close job), even when the recorded main process exited.
    // Reject before starting a worker or acquiring any ownership of that handle.
    if (m_runner->m_process)
        return reject(QStringLiteral("运行宿主仍持有进程控制对象，释放副作用尚未排除，未开始整理。"));
    const auto reservation = "source-pause-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!m_tasks->reserve_external(reservation)) return reject(QStringLiteral("已有目录任务占用，未开始停止实例。"));
    const auto owner = m_runner->acquire_maintenance_owner();
    if (owner.isEmpty()) {
        m_tasks->finish_external(reservation, {false, false, QStringLiteral("运行宿主正忙。"), {}});
        return reject(QStringLiteral("运行宿主或维护任务正忙，未开始停止实例。"));
    }
    revoke();
    m_owner = owner; m_reservation = reservation;
    m_cancellation = m_tasks->cancellation_token();
    m_expected_instance = instance_id; m_expected_root = source_root;
    m_binding = {}; m_binding.task_id = task_id;
    m_stop_guard.reset(); m_cancelled = false;
    m_phase = Phase::Checking;
    m_detail = QStringLiteral("正在核对受控主进程身份；尚无源端完整停写证明。");
    m_monitor.start();
    if (!request(QStringLiteral("refresh"))) {
        stop_with(Phase::Failed, QStringLiteral("无法核对运行宿主。")); return false;
    }
    return true;
}
bool ManagedSourcePause::request(const QString& operation) {
    if (!m_runner || !m_runner->owns_maintenance(m_owner)) return false;
    m_expected_operation = operation;
    if (!m_runner->request_operation(operation, false, 8000, operation == "stop" ? m_stop_guard : std::nullopt)) return false;
    m_expected_revision = m_runner->m_operationRevision;
    return true;
}
void ManagedSourcePause::completed(const QString& operation, const QString& error) {
    if (m_owner.isEmpty() || !m_runner) return;
    if (m_cancellation && m_cancellation->load()) cancel();
    if (m_cancelled) {
        if (!m_runner->busy()) stop_with(Phase::Cancelled, QStringLiteral("已取消，保持当前运行意图，不自动恢复。"));
        return;
    }
    if (m_phase != Phase::Checking && m_phase != Phase::Stopping && m_phase != Phase::Verifying) return;
    if (operation != m_expected_operation || m_runner->m_operationRevision != m_expected_revision ||
        m_runner->busy() || !m_runner->owns_maintenance(m_owner) || !m_tasks ||
        !m_tasks->owns(m_reservation) || !error.isEmpty()) {
        stop_with(Phase::Failed, QStringLiteral("停止操作已变化或失败，未签发凭据。")); return;
    }
    const auto current = facts();
    if (!current || current->instance != m_expected_instance || current->source_root != m_expected_root) {
        stop_with(Phase::Invalidated, QStringLiteral("实例身份、运行记录或来源目录已变化。")); return;
    }
    if (m_phase == Phase::Checking) {
        // Existing ProcessHandle stop implementations can fall back to PID-only
        // signalling. Do not introduce a second caller of that path until an
        // identity-bound termination primitive has been separately validated.
        if (current->process_state == ManagedProcessState::MatchingLive) {
            stop_with(Phase::Failed, QStringLiteral("运行中实例的身份绑定停止尚未验证，未修改运行意图或停止进程。")); return;
        }
        const bool stopped = current->phase == InstanceState::kStopped && current->process_state == ManagedProcessState::ProvenGone;
        if (!stopped || current->intent_version == std::numeric_limits<std::uint64_t>::max()) {
            stop_with(Phase::Failed, QStringLiteral("宿主身份或退出状态无法确认，未执行整理。")); return;
        }
        std::string read_error;
        m_stop_guard = m_runner->m_store.load(m_runner->m_spec->instance_id, &read_error);
        if (!read_error.empty() || fingerprint(*m_stop_guard) != current->store_fingerprint) {
            stop_with(Phase::Invalidated, QStringLiteral("运行记录已变化，未执行停止。")); return;
        }
        m_binding.before = *current;
        m_binding.stopped_intent_version = current->intent_version + (current->intent == RunIntent::kRunning ? 1 : 0);
        m_phase = Phase::Stopping;
        if (!request(QStringLiteral("stop"))) stop_with(Phase::Failed, QStringLiteral("无法开始受控停止。"));
    } else if (m_phase == Phase::Stopping) {
        m_phase = Phase::Verifying;
        if (!request(QStringLiteral("refresh"))) stop_with(Phase::Failed, QStringLiteral("无法复核停止结果。"));
    } else {
        if (!managed_pause_matches(m_binding, *current)) {
            stop_with(Phase::Invalidated, QStringLiteral("停止后的代次、意图或主进程状态不匹配。")); return;
        }
        m_binding.stopped_store_fingerprint = current->store_fingerprint;
        m_valid = std::make_shared<std::atomic_bool>(true);
        m_phase = Phase::ManagedStopped;
        m_detail = QStringLiteral("受控主进程记录已核对为退出或不存在；这不证明外部写入已排除或应用资料已保存，不可据此发布初始化快照。");
    }
}
void ManagedSourcePause::revoke() { if (m_valid) m_valid->store(false); }
void ManagedSourcePause::release_owners() {
    const auto runner = m_runner;
    const auto tasks = m_tasks;
    const auto owner = m_owner;
    const auto reservation = m_reservation;
    const TaskController::Outcome outcome{m_phase == Phase::Released, m_cancelled, {}, m_detail};
    m_owner.clear(); m_reservation.clear();
    // The unique reservation remains busy until every queued lifecycle operation
    // has drained, even when the coordinator is destroyed or invalidated.
    const auto once = std::make_shared<std::atomic_bool>(false);
    const auto fallback = std::make_shared<QMetaObject::Connection>();
    const auto finish = [tasks, reservation, outcome, once, fallback] {
        if (once->exchange(true)) return;
        QObject::disconnect(*fallback);
        if (!tasks || reservation.isEmpty()) return;
        QMetaObject::invokeMethod(tasks, [tasks, reservation, outcome] {
            if (tasks) tasks->finish_external(reservation, outcome);
        }, Qt::QueuedConnection);
    };
    if (runner && !owner.isEmpty()) {
        if (tasks) *fallback = connect(runner, &QObject::destroyed, tasks, finish, Qt::DirectConnection);
        if (!runner->release_maintenance_owner(owner, finish)) finish();
    } else finish();
}
void ManagedSourcePause::stop_with(Phase phase, const QString& detail) {
    revoke(); m_monitor.stop(); m_phase = phase; m_detail = detail; release_owners();
}
void ManagedSourcePause::cancel() {
    if (!owner_thread() || m_owner.isEmpty()) return;
    revoke(); m_cancelled = true;
    m_phase = Phase::Cancelling;
    m_detail = QStringLiteral("正在等待受控操作排空，取消不会自动恢复实例。");
    if (!m_runner || !m_runner->busy()) stop_with(Phase::Cancelled, m_detail);
}
bool ManagedSourcePause::release() {
    if (!owner_thread() || m_phase != Phase::ManagedStopped || !validate()) return false;
    stop_with(Phase::Released, QStringLiteral("停止租约已释放，实例保持停止。"));
    return true;
}
bool ManagedSourcePause::validate() {
    if (!owner_thread() || m_phase != Phase::ManagedStopped) return false;
    if (m_cancellation && m_cancellation->load()) { cancel(); return false; }
    const auto current = facts();
    if (!m_runner || !m_tasks || !m_runner->owns_maintenance(m_owner) ||
        !m_tasks->owns(m_reservation) || !current || !managed_pause_matches(m_binding, *current)) {
        stop_with(Phase::Invalidated, QStringLiteral("停止凭据已撤销，实例不会自动恢复。")); return false;
    }
    return m_valid && m_valid->load();
}
bool ManagedSourcePause::restoration_eligible() {
    if (!validate()) return false;
    const auto current = facts();
    return current && managed_pause_restore_eligible(m_binding, *current);
}
std::optional<ManagedStopReceipt> ManagedSourcePause::receipt() {
    if (!validate()) return std::nullopt;
    return ManagedStopReceipt(m_binding, m_valid, m_cancellation);
}
} // namespace stsync::desktop
