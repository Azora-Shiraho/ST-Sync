#include "runtime/sync_controller.hpp"

#include <QDateTime>
#include <QMetaObject>

#include <atomic>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "engine/profile.hpp"
#include "engine/toolchain.hpp"

// The controller keeps the engine off the window thread: the page never waits for
// a scan, and every engine value the interface reads is published on the window
// thread when the worker has finished. Cancellation is cooperative and reaches
// the engine through the same functor the scanner and the executor already take.
//
// Ownership: one Job per task, created on the window thread and deleted by
// `complete` after the worker has been joined. The worker owns only a raw pointer
// and never touches the controller's members directly.

namespace stsync::desktop {
namespace {

// A task identifier that stays readable in the journal file name and the log.
QString make_task_id() {
    return QStringLiteral("sync-%1").arg(QDateTime::currentMSecsSinceEpoch());
}

std::string to_utf8_path(const std::filesystem::path& path) {
    if (path.empty()) {
        return {};
    }
    return path_to_utf8(path);
}

core::DecisionChoice to_choice(stsync::core::DecisionChoice choice) {
    return choice;
}

}  // namespace

struct SyncController::Job {
    enum class Kind { kPreview, kExecute };

    Kind kind{Kind::kPreview};
    SyncPreviewRequest preview{};
    SyncExecuteRequest execute{};
    // Loaded on the window thread before the worker starts, so the baseline is
    // never read while another thread could be writing it.
    core::Baseline baseline{};
    std::string baseline_error;
    std::filesystem::path dataSpaceRoot;
    std::uint64_t generation{0};

    std::atomic<bool> cancel{false};
    std::thread thread;

    // Worker output. Written by the worker, read only after the join.
    SyncSession session{};
    bool ok{false};
    std::string error;
    ExecuteOutcome outcome{};
    AppliedTask applied{};

    ~Job() {
        if (!thread.joinable()) {
            return;
        }
        // `complete` joins on the window thread. A job destroyed on its own
        // worker thread detaches instead of aborting; that path only exists as a
        // last resort and never happens for a normally finished task.
        if (thread.get_id() == std::this_thread::get_id()) {
            thread.detach();
        } else {
            thread.join();
        }
    }
};

SyncController::SyncController(QObject* parent) : QObject(parent) {}

SyncController::~SyncController() {
    if (m_active == nullptr) {
        return;
    }
    // The window is closing: stop the engine at its next boundary and wait, so no
    // worker outlives this object.
    m_active->cancel.store(true);
    if (m_active->thread.joinable()) {
        m_active->thread.join();
    }
}

void SyncController::ensure_store() {
    if (m_dataSpaceRoot.empty() || m_store != nullptr) {
        return;
    }
    m_store = std::make_unique<BaselineStore>(m_dataSpaceRoot);
}

void SyncController::set_data_space(const QString& dataSpaceRoot) {
    if (m_busy) return;
    const std::string value = dataSpaceRoot.toStdString();
    if (to_utf8_path(m_dataSpaceRoot) == value) {
        ensure_store();
        return;
    }
    m_dataSpaceRoot = value.empty() ? std::filesystem::path{} : path_from_utf8(value);
    m_store = m_dataSpaceRoot.empty() ? nullptr : std::make_unique<BaselineStore>(m_dataSpaceRoot);
    // A different material space has a different history: the old preview and the
    // old baseline must not be carried over.
    m_session = SyncSession{};
    m_baseline = core::Baseline{};
    m_hasSession = false;
}

QString SyncController::data_space() const {
    return QString::fromStdString(to_utf8_path(m_dataSpaceRoot));
}

void SyncController::cancel() {
    m_cancelRequested = true;
    if (m_active != nullptr) {
        m_active->cancel.store(true);
    }
}

QStringList SyncController::recover_pending() {
    QStringList notes;
    if (m_dataSpaceRoot.empty()) {
        notes.append(QStringLiteral("资料空间未设置，未执行事务恢复。"));
        emit recoveryFinished(notes);
        return notes;
    }
    const std::vector<RecoveryOutcome> outcomes =
        ::stsync::desktop::recover_pending(m_dataSpaceRoot);
    if (outcomes.empty()) {
        notes.append(QStringLiteral("未发现未完成的事务日志，无需恢复。"));
        emit recoveryFinished(notes);
        return notes;
    }
    for (const RecoveryOutcome& outcome : outcomes) {
        const QString taskId = QString::fromStdString(outcome.task_id);
        if (outcome.consistent && outcome.finished) {
            notes.append(QStringLiteral("事务 %1：已恢复到一致状态（%2 项）。")
                             .arg(taskId)
                             .arg(outcome.items.size()));
        } else {
            const QString reason = outcome.failure.empty()
                                       ? QStringLiteral("状态未能证明")
                                       : QString::fromStdString(outcome.failure);
            notes.append(QStringLiteral("事务 %1：需要人工处理 — %2（%3 项）。")
                             .arg(taskId, reason)
                             .arg(outcome.items.size()));
        }
        for (const RecoveryItem& item : outcome.items) {
            notes.append(QStringLiteral("  %1：%2 — %3")
                             .arg(QString::fromStdString(item.path),
                                  QString::fromLatin1(to_string(item.action)),
                                  QString::fromStdString(item.detail)));
        }
    }
    emit recoveryFinished(notes);
    return notes;
}

void SyncController::start_preview(const SyncPreviewRequest& request) {
    if (m_busy) {
        emit previewFailed(QStringLiteral("已有任务在运行，请先取消或等待完成。"));
        return;
    }
    if (request.sourceRoot.isEmpty()) {
        emit previewFailed(QStringLiteral("没有可扫描的本端映射根：请先选择同步范围与映射。"));
        return;
    }
    ensure_store();
    auto* job = new Job();
    job->kind = Job::Kind::kPreview;
    job->preview = request;
    job->dataSpaceRoot = m_dataSpaceRoot;
    const std::string mappingId = request.mappingId.toStdString();
    if (m_store != nullptr) {
        job->baseline =
            m_store->load(mappingId, request.devicePair.toStdString(), &job->baseline_error);
    } else {
        job->baseline.mapping_id = mappingId;
        job->baseline.device_pair = request.devicePair.toStdString();
        job->baseline_error =
            "资料空间未设置，本次预览没有可用的共识基线（首次同步的两端都以新增处理）。";
    }
    start_job(job);
}

void SyncController::start_execution(const SyncExecuteRequest& request) {
    if (m_busy) {
        emit executionFailed(QStringLiteral("已有任务在运行，请先取消或等待完成。"));
        return;
    }
    if (!m_hasSession) {
        emit executionFailed(QStringLiteral("没有可执行的预览：请先扫描并预览差异。"));
        return;
    }
    if (!m_session.ok()) {
        emit executionFailed(QStringLiteral("预览存在阻塞项，请处理后重新扫描。"));
        return;
    }
    const auto same_directory = [](const std::string& left, const std::string& right) {
        std::error_code error;
        return std::filesystem::equivalent(path_from_utf8(left), path_from_utf8(right), error) &&
               !error;
    };
    if (!same_directory(request.sourceRoot.toStdString(), m_session.source_root) ||
        !same_directory(request.targetRoot.toStdString(), m_session.target_root)) {
        emit executionFailed(QStringLiteral("执行目录与预览不一致，请重新扫描。"));
        return;
    }
    if (!find_unfinished_journals(m_dataSpaceRoot).empty()) {
        emit executionFailed(QStringLiteral("存在未完成事务，请先恢复并核对结果。"));
        return;
    }
    if (request.mappingId.toStdString() != m_session.mapping_id) {
        emit executionFailed(QStringLiteral("执行请求的映射与当前预览不一致，请重新预览。"));
        return;
    }
    if (m_dataSpaceRoot.empty()) {
        emit executionFailed(QStringLiteral("资料空间未设置，无法记录事务与备份位置。"));
        return;
    }
    ensure_store();
    auto* job = new Job();
    job->kind = Job::Kind::kExecute;
    job->execute = request;
    if (job->execute.taskId.isEmpty()) {
        job->execute.taskId = make_task_id();
    }
    job->dataSpaceRoot = m_dataSpaceRoot;
    // The session carries the decisions already applied through `decide`; the
    // request carries the rows the page shows, which are reconciled on the worker
    // so a row the user changed last is what the plan uses.
    job->session = m_session;
    job->baseline = m_baseline;
    job->generation = m_baseline.revision + 1;
    start_job(job);
}

void SyncController::start_job(Job* job) {
    if (job == nullptr) {
        return;
    }
    m_active = job;
    m_cancelRequested = false;

    const auto run_preview_job = [this](Job& current) {
        const std::string mappingId = current.preview.mappingId.toStdString();
        const std::string devicePair = current.preview.devicePair.toStdString();
        const std::string sourceRoot = current.preview.sourceRoot.toStdString();
        const std::string peerRoot =
            (current.preview.remoteRoot.isEmpty() ? current.preview.targetRoot
                                                  : current.preview.remoteRoot)
                .toStdString();
        const std::string dataSpace = to_utf8_path(current.dataSpaceRoot);

        const ScanCancelFn cancelled = [&current] { return current.cancel.load(); };
        const ManifestScanLimits limits{};

        std::error_code error;
        if (!std::filesystem::is_directory(path_from_utf8(sourceRoot), error)) {
            current.error = "本端映射根不存在或不是目录：" + sourceRoot;
            return;
        }
        if (!current.preview.skipPeer &&
            !std::filesystem::is_directory(path_from_utf8(peerRoot), error)) {
            current.error = "对端映射根不存在或不是目录：" + peerRoot;
            return;
        }

        const ManifestProgressFn localProgress = [this](const ManifestScanProgress& progress) {
            emit previewProgress(static_cast<int>(progress.visited),
                                 QString::fromStdString(progress.current));
        };
        const ManifestProgressFn peerProgress = [this](const ManifestScanProgress& progress) {
            emit previewProgress(static_cast<int>(progress.visited),
                                 QStringLiteral("对端：%1")
                                     .arg(QString::fromStdString(progress.current)));
        };

        Manifest peer;
        if (!current.preview.skipPeer) {
            core::MappingRange peerRange = current.preview.mappingRange;
            peerRange.mapping_id = mappingId;
            peerRange.source_relative = peerRange.target_relative;
            peerRange.excluded_source = peerRange.excluded_target;
            peer = collect_mapping_manifest(peerRange, peerRoot, {}, core::PathRules::windows(),
                                             limits, peerProgress, cancelled);
        }

        SyncSessionOptions options{};
        const auto add_exclusions = [&](const std::vector<std::string>& exclusions,
                                        const std::string& mapping_root) {
            for (const auto& raw : exclusions) {
                const auto checked = core::normalize_relative_path(raw, core::PathRules::windows());
                if (!checked.ok()) continue;
                std::string internal = checked.path.value;
                if (internal == mapping_root) internal.clear();
                else if (!mapping_root.empty() && internal.rfind(mapping_root + "/", 0) == 0)
                    internal.erase(0, mapping_root.size() + 1);
                options.excluded_paths.push_back(std::move(internal));
            }
        };
        add_exclusions(current.preview.mappingRange.excluded_source,
                       current.preview.mappingRange.source_relative);
        add_exclusions(current.preview.mappingRange.excluded_target,
                       current.preview.mappingRange.target_relative);
        SyncSession session;
        // The mapping-aware scan is preferred: it applies the mapping's own rules
        // and reports the paths it excluded, which is what the page shows. When the
        // local root is not inside the material space (a check run against two
        // temporary directories) the plain scan supplies the same observations.
        const std::optional<std::string> sourceRelative =
            dataSpace.empty() ? std::optional<std::string>{}
                              : relative_inside(dataSpace, sourceRoot);
        if (sourceRelative.has_value()) {
            core::MappingRange range = current.preview.mappingRange;
            range.mapping_id = mappingId;
            range.source_relative = *sourceRelative;
            session = build_sync_session_from_scan(range, dataSpace, current.baseline, peer,
                                                   peerRoot, options, localProgress, cancelled,
                                                   devicePair);
        } else {
            const Manifest local =
                collect_manifest(sourceRoot, mappingId, limits, localProgress, cancelled);
            session = build_sync_session(mappingId, devicePair, current.baseline, local, peer,
                                         peerRoot, options);
            for (const std::string& line : local.errors) {
                session.problems.push_back(SyncPreviewProblem{sourceRoot, line});
            }
        }
        for (const std::string& line : peer.errors) {
            session.problems.push_back(SyncPreviewProblem{peerRoot, line});
        }
        if (!current.baseline_error.empty()) {
            session.problems.push_back(SyncPreviewProblem{mappingId, current.baseline_error});
        }
        for (auto& item : session.items) {
            for (const auto& instanceRoot : current.preview.managedInstanceRoots) {
                const auto relative = relative_inside(instanceRoot.toStdString(),
                    resolve_relative(session.source_root, item.path));
                if (relative && *relative != "data" && relative->rfind("data/", 0) != 0) {
                    item.managed_program = true;
                    item.change_detail = "受管理程序通过版本对齐处理，本次文件任务不写入";
                    break;
                }
            }
        }
        // Optional, bounded metadata stays on the existing scan worker. It never
        // changes path identity, conflict judgement, execution or consensus.
        TavernSummaryBudget summaryBudget;
        for (auto& item : session.items) {
            if (cancelled()) break;
            if (item.managed_program || !supports_tavern_summary(item.path)) continue;
            item.local_summary = read_tavern_summary(path_from_utf8(session.source_root),
                item.path, item.states.local, summaryBudget);
            if (cancelled()) break;
            if (!current.preview.skipPeer)
                item.remote_summary = read_tavern_summary(path_from_utf8(session.target_root),
                    item.path, item.states.remote, summaryBudget);
        }
        current.session = std::move(session);
        current.ok = true;
    };

    const auto run_execute_job = [this](Job& current) {
        SyncSession session = std::move(current.session);
        const std::string sourceRoot = current.execute.sourceRoot.toStdString();
        const std::string targetRoot = current.execute.targetRoot.toStdString();

        // Reconcile the rows the page shows with the plan the worker is about to
        // execute. The engine owns the decision rules; this only supplies the
        // choice the user made, including a suggested name for a rename.
        for (const DiffRecord& row : current.execute.decisions) {
            SyncItem* item = session.find(row.path.toStdString());
            if (item == nullptr || item->entry.decision == to_choice(row.decision)) {
                continue;
            }
            std::string targetName = item->entry.peer_path;
            if (row.decision == core::DecisionChoice::kKeepBothRenamed && targetName.empty()) {
                targetName = suggest_renamed_target(session, item->path);
            }
            ::stsync::desktop::decide(session, item->path, to_choice(row.decision), targetName);
        }

        // Re-verify before planning: a file that changed after the preview must be
        // blocked instead of being executed from the old plan.
        ::stsync::desktop::verify_preview(session, sourceRoot, targetRoot);

        const std::string taskId = current.execute.taskId.toStdString();
        const ExecutePlan plan = plan_execution(session, taskId, sourceRoot, targetRoot);
        ExecuteOptions options{};
        options.generation = current.generation;
        const ExecuteProgressFn progress = [this](std::size_t done, std::size_t total,
                                                  const std::string& path) {
            emit executionProgress(static_cast<int>(done), static_cast<int>(total),
                                   QString::fromStdString(path));
        };
        const ScanCancelFn cancelled = [&current] { return current.cancel.load(); };
        current.outcome = execute_plan(plan, current.dataSpaceRoot, options, progress, cancelled);
        current.applied = record_execution(
            current.baseline, current.outcome,
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString());
        current.ok = true;
    };

    const auto notify = [this, job] { complete(job); };

    // The task is visible before the worker starts, so a progress signal can
    // never arrive before its "started" signal.
    set_busy(true);
    if (job->kind == Job::Kind::kPreview) {
        emit previewStarted(job->preview.mappingId);
    } else {
        emit executionStarted(job->execute.taskId);
    }

    job->thread = std::thread([this, job, notify, run_preview_job, run_execute_job] {
        Job& current = *job;
        try {
            if (current.kind == Job::Kind::kPreview) {
                run_preview_job(current);
            } else {
                run_execute_job(current);
            }
        } catch (const std::exception& error) {
            current.ok = false;
            current.error = error.what();
        } catch (...) {
            current.ok = false;
            current.error = "引擎任务以未知错误结束。";
        }
        QMetaObject::invokeMethod(this, notify, Qt::QueuedConnection);
    });
}

void SyncController::complete(Job* job) {
    if (job == nullptr) {
        return;
    }
    if (job->thread.joinable()) {
        job->thread.join();
    }
    if (m_active == job) {
        m_active = nullptr;
    }
    // The busy flag falls first so a handler that reads `busy()` sees a finished
    // task, and the result follows as the last state the page reacts to.
    set_busy(false);

    if (job->kind == Job::Kind::kPreview) {
        if (!job->ok) {
            emit previewFailed(job->error.empty() ? QStringLiteral("扫描或预览失败。")
                                                  : QString::fromStdString(job->error));
        } else {
            m_session = std::move(job->session);
            m_hasSession = true;
            emit previewReady(QString::fromStdString(m_session.mapping_id),
                              static_cast<int>(m_session.items.size()));
        }
        delete job;
        return;
    }

    SyncExecuteSummary summary;
    summary.taskId = QString::fromStdString(job->outcome.task_id);
    summary.ok = job->outcome.ok;
    summary.cancelled = job->outcome.cancelled;
    summary.failure = QString::fromStdString(job->outcome.failure);
    summary.copied = static_cast<int>(job->outcome.copied);
    summary.deleted = static_cast<int>(job->outcome.deleted);
    summary.confirmed = static_cast<int>(job->outcome.confirmed);
    summary.skipped = static_cast<int>(job->outcome.skipped);
    summary.failed = static_cast<int>(job->outcome.failed);
    summary.journal = QString::fromStdString(job->outcome.journal);
    // The paths that failed, in the order the executor reported them. A cancelled
    // or unresolved item is counted as skipped, not as a failure.
    for (const ExecuteItemResult& item : job->outcome.items) {
        if (item.failure == ExecuteFailure::kNone || item.failure == ExecuteFailure::kCancelled ||
            item.failure == ExecuteFailure::kUnresolved) {
            continue;
        }
        summary.failedPaths.append(QString::fromStdString(item.path));
    }
    summary.baselineAdvanced = static_cast<int>(job->applied.added + job->applied.updated +
                                                job->applied.cleared);
    summary.baselineRejected = static_cast<int>(job->applied.rejected);

    const std::string mappingId = m_session.mapping_id;
    m_baseline = job->baseline;
    // The preview no longer describes the disk, so it must not be executed twice.
    m_session = SyncSession{};
    m_hasSession = false;

    if (m_store != nullptr) {
        std::string error;
        if (!m_store->save(m_baseline, &error)) {
            summary.ok = false;
            const QString line = QStringLiteral("共识基线保存失败：%1")
                                     .arg(QString::fromStdString(error));
            summary.failure =
                summary.failure.isEmpty() ? line : summary.failure + QStringLiteral("；") + line;
        }
        std::string recordError;
        if (!m_store->record(job->applied, &recordError)) {
            summary.ok = false;
            const QString line = QStringLiteral("事务历史写入失败：%1")
                                     .arg(QString::fromStdString(recordError));
            summary.failure =
                summary.failure.isEmpty() ? line : summary.failure + QStringLiteral("；") + line;
        }
    }

    emit executionFinished(summary);
    if (!mappingId.empty()) {
        emit baselineChanged(QString::fromStdString(mappingId));
    }
    delete job;
}

void SyncController::set_busy(bool busy) {
    if (m_busy == busy) {
        return;
    }
    m_busy = busy;
    if (!busy) {
        m_cancelRequested = false;
    }
    emit busyChanged(busy);
}

QString SyncController::preview_mapping_id() const {
    return m_hasSession ? QString::fromStdString(m_session.mapping_id) : QString();
}

int SyncController::preview_item_count() const {
    return m_hasSession ? static_cast<int>(m_session.items.size()) : 0;
}

QStringList SyncController::preview_problems() const {
    QStringList lines;
    for (const SyncPreviewProblem& problem : m_session.problems) {
        const QString path = QString::fromStdString(problem.path);
        const QString detail = QString::fromStdString(problem.detail);
        lines.append(path.isEmpty() ? detail : QStringLiteral("%1：%2").arg(path, detail));
    }
    return lines;
}

QStringList SyncController::preview_exclusions() const {
    QStringList lines;
    for (const std::string& path : m_session.excluded) {
        lines.append(QString::fromStdString(path));
    }
    return lines;
}

std::vector<DiffRecord> SyncController::preview_records() const {
    const QVector<DiffRecord> records = records_from_session(m_session);
    return std::vector<DiffRecord>(records.begin(), records.end());
}

int SyncController::preview_executable_count() const {
    int count = 0;
    for (const SyncItem& item : m_session.items) {
        if (core::is_executable(item.entry) && !item.changed_since_preview && !item.managed_program) {
            ++count;
        }
    }
    return count;
}

int SyncController::preview_pending_count() const {
    int count = 0;
    for (const SyncItem& item : m_session.items) {
        if (!item.managed_program && core::is_conflict(item.entry) &&
            item.entry.decision == core::DecisionChoice::kUnresolved) {
            ++count;
        }
    }
    return count;
}

int SyncController::preview_conflict_count() const {
    int count = 0;
    for (const SyncItem& item : m_session.items) {
        if (core::is_conflict(item.entry)) {
            ++count;
        }
    }
    return count;
}

int SyncController::preview_managed_program_count() const {
    int count = 0;
    for (const SyncItem& item : m_session.items) {
        if (item.managed_program) {
            ++count;
        }
    }
    return count;
}

bool SyncController::decide(const QString& path, core::DecisionChoice choice,
                            const QString& targetName) {
    if (!m_hasSession || m_busy) {
        return false;
    }
    std::string name = targetName.toStdString();
    if (choice == core::DecisionChoice::kKeepBothRenamed && name.empty()) {
        // The engine owns the naming rules; the suggestion keeps the row decidable
        // in one click and the user can still supply an explicit name.
        name = suggest_renamed_target(m_session, path.toStdString());
    }
    return ::stsync::desktop::decide(m_session, path.toStdString(), choice, name);
}

int SyncController::decide_batch(const QStringList& paths, core::DecisionChoice choice) {
    if (!m_hasSession || m_busy) {
        return 0;
    }
    std::vector<std::string> collected;
    collected.reserve(static_cast<std::size_t>(paths.size()));
    for (const QString& path : paths) {
        collected.push_back(path.toStdString());
    }
    return static_cast<int>(::stsync::desktop::decide_batch(m_session, collected, choice));
}

int SyncController::verify_preview() {
    if (!m_hasSession || m_busy) {
        return 0;
    }
    return static_cast<int>(
        ::stsync::desktop::verify_preview(m_session, m_session.source_root, m_session.target_root));
}

}  // namespace stsync::desktop
