#include "runtime/sync_controller.hpp"

#include <QDateTime>
#include <QMetaObject>
#include <QPointer>

#include <array>
#include <atomic>
#include <exception>
#include <chrono>
#include <unordered_map>
#include <filesystem>
#include <optional>
#include <mutex>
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

    // The worker only replaces these two latest values. No per-file Qt event is
    // posted, even when the window thread is blocked. Keep the phases separate
    // so a fast local scan cannot erase the peer's final progress.
    struct PreviewProgress {
        ManifestScanProgress value;
        bool peer{false};
    };
    std::mutex previewProgressMutex;
    std::array<std::optional<PreviewProgress>, 2> previewProgress;
    std::uint64_t taskGeneration{0};

    void record_preview_progress(const ManifestScanProgress& value, bool peer) {
        const std::lock_guard lock(previewProgressMutex);
        previewProgress[peer ? 0 : 1] = PreviewProgress{value, peer};
    }

    std::atomic<bool> cancel{false};
    std::thread thread;

    // Worker output. Written by the worker, read only after the join.
    SyncSession session{};
    bool ok{false};
    std::string error;
    ExecuteOutcome outcome{};
    AppliedTask applied{};
    bool preflightOnly{true};
    QStringList changedPaths;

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

SyncController::SyncController(QObject* parent) : QObject(parent), m_previewProgressTimer(this) {
    m_previewProgressTimer.setInterval(50);
    m_previewProgressTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_previewProgressTimer, &QTimer::timeout, this, [this] {
        if (m_active != nullptr && m_active->kind == Job::Kind::kPreview)
            publish_preview_progress(m_active);
    });
}

SyncController::~SyncController() {
    m_previewProgressTimer.stop();
    if (m_active == nullptr) {
        return;
    }
    // The window is closing: stop the engine at its next boundary and wait, so no
    // worker outlives this object.
    m_active->cancel.store(true);
    if (m_active->thread.joinable()) {
        m_active->thread.join();
    }
    delete m_active;
    m_active = nullptr;
}

void SyncController::ensure_store() {
    if (m_dataSpaceRoot.empty() || m_store != nullptr) {
        return;
    }
    m_store = std::make_unique<BaselineStore>(m_dataSpaceRoot);
}

bool SyncController::set_data_space(const QString& dataSpaceRoot) {
    if (m_busy) return false;
    const std::string value = dataSpaceRoot.toStdString();
    if (to_utf8_path(m_dataSpaceRoot) == value) {
        ensure_store();
        return true;
    }
    m_dataSpaceRoot = value.empty() ? std::filesystem::path{} : path_from_utf8(value);
    m_store = m_dataSpaceRoot.empty() ? nullptr : std::make_unique<BaselineStore>(m_dataSpaceRoot);
    // A different material space has a different history: the old preview and the
    // old baseline must not be carried over.
    m_session = SyncSession{};
    m_baseline = core::Baseline{};
    m_hasSession = false;
    ++m_previewRevision;
    return true;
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
    if (request.mappingId.isEmpty() || request.sourceRoot.isEmpty()) {
        emit previewFailed(QStringLiteral("没有可扫描的本端映射根：请先选择同步范围与映射。"));
        return;
    }
    if (request.dataSpaceRoot != data_space()) {
        emit previewFailed(QStringLiteral("资料空间与当前控制器不一致，请重新选择档案。"));
        return;
    }
    m_hasSession = false;
    ++m_previewRevision;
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
    if (m_baseline.mapping_id != m_session.mapping_id ||
        m_baseline.device_pair != m_session.device_pair) {
        emit executionFailed(QStringLiteral("预览共识身份不一致，请重新扫描。"));
        return;
    }
    if (!m_session.ok()) {
        emit executionFailed(QStringLiteral("预览存在阻塞项，请处理后重新扫描。"));
        return;
    }
    // Only cheap immutable identity checks belong on the window thread. Disk
    // identity and unfinished-journal checks run with the hash preflight below.
    if (request.previewRevision == 0 || request.previewRevision != m_previewRevision ||
        request.mappingId != m_previewRequest.mappingId ||
        request.devicePair != m_previewRequest.devicePair ||
        request.sourceRoot != m_previewRequest.sourceRoot ||
        request.targetRoot != m_previewRequest.targetRoot ||
        request.remoteRoot != m_previewRequest.remoteRoot ||
        request.skipPeer != m_previewRequest.skipPeer || request.skipPeer ||
        request.dataSpaceRoot != m_previewRequest.dataSpaceRoot ||
        request.dataSpaceRoot != data_space() || m_dataSpaceRoot.empty()) {
        emit executionFailed(QStringLiteral("执行请求与当前预览或资料空间不一致，请重新扫描。"));
        return;
    }
    std::unordered_map<std::string, core::DecisionChoice> decisions;
    for (const auto& row : request.decisions) {
        if (!decisions.emplace(row.path.toStdString(), row.decision).second) {
            emit executionFailed(QStringLiteral("执行裁决重复，请重新扫描。"));
            return;
        }
    }
    if (decisions.size() != m_session.items.size()) {
        emit executionFailed(QStringLiteral("执行裁决与当前预览不一致，请重新扫描。"));
        return;
    }
    for (const auto& item : m_session.items) {
        const auto found = decisions.find(item.path);
        if (found == decisions.end() || found->second != item.entry.decision ||
            item.changed_since_preview ||
            (!item.managed_program && core::is_conflict(item.entry) &&
             item.entry.decision == core::DecisionChoice::kUnresolved)) {
            emit executionFailed(QStringLiteral("执行裁决已过期或尚未完成，请重新核对。"));
            return;
        }
    }
    ensure_store();
    auto* job = new Job();
    job->kind = Job::Kind::kExecute;
    job->execute = request;
    if (job->execute.taskId.isEmpty()) {
        job->execute.taskId = make_task_id();
    }
    job->dataSpaceRoot = m_dataSpaceRoot;
    // Freeze the exact published session, including rename destinations. The
    // worker never reconciles a stale request into a newer preview.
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
    job->taskGeneration = ++m_jobGeneration;
    m_cancelRequested = false;

    const auto run_preview_job = [](Job& current) {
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

        const ManifestProgressFn localProgress = [&current](const ManifestScanProgress& progress) {
            current.record_preview_progress(progress, false);
        };
        const ManifestProgressFn peerProgress = [&current](const ManifestScanProgress& progress) {
            current.record_preview_progress(progress, true);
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
        SyncSession& session = current.session;
        const std::string sourceRoot = current.execute.sourceRoot.toStdString();
        const std::string targetRoot = current.execute.targetRoot.toStdString();
        const ScanCancelFn cancelled = [&current] { return current.cancel.load(); };
        const auto cancel_preflight = [&] {
            current.outcome.task_id = current.execute.taskId.toStdString();
            current.outcome.cancelled = true;
            current.outcome.failure = "执行前复核已取消，未写入内容。";
            current.ok = true;
        };
        if (cancelled()) { cancel_preflight(); return; }
        const auto same_directory = [](const std::string& left, const std::string& right) {
            std::error_code error;
            return std::filesystem::equivalent(path_from_utf8(left), path_from_utf8(right), error) && !error;
        };
        if (!same_directory(sourceRoot, session.source_root) ||
            !same_directory(targetRoot, session.target_root)) {
            current.error = "执行目录与预览不一致，请重新扫描。";
            return;
        }
        if (!find_unfinished_journals(current.dataSpaceRoot).empty()) {
            current.error = "存在未完成事务，请先恢复并核对结果。";
            return;
        }
        auto lastProgress = std::chrono::steady_clock::time_point::min();
        const VerifyPreviewProgressFn verificationProgress = [this, &lastProgress](
            std::size_t done, std::size_t total, const std::string& path) {
            const auto now = std::chrono::steady_clock::now();
            if (lastProgress != std::chrono::steady_clock::time_point::min() &&
                done != total && now - lastProgress < std::chrono::milliseconds(50)) return;
            lastProgress = now;
            emit executionVerificationProgress(static_cast<int>(done), static_cast<int>(total),
                                               QString::fromStdString(path));
        };
        ::stsync::desktop::verify_preview(session, sourceRoot, targetRoot, verificationProgress, cancelled);
        if (cancelled()) { cancel_preflight(); return; }
        for (const auto& item : session.items) {
            if (item.changed_since_preview) current.changedPaths.append(QString::fromStdString(item.path));
        }
        // A failed preflight blocks the whole run, not just its changed rows.
        // Nothing has created a journal, backup, baseline or destination yet.
        if (!current.changedPaths.isEmpty()) { current.ok = true; return; }
        const std::string taskId = current.execute.taskId.toStdString();
        const ExecutePlan plan = plan_execution(session, taskId, sourceRoot, targetRoot);
        ExecuteOptions options{};
        options.generation = current.generation;
        const ExecuteProgressFn progress = [this](std::size_t done, std::size_t total,
                                                  const std::string& path) {
            emit executionProgress(static_cast<int>(done), static_cast<int>(total),
                                   QString::fromStdString(path));
        };
        if (cancelled()) { cancel_preflight(); return; }
        current.preflightOnly = false;
        emit executionProgress(0, static_cast<int>(plan.ops.size()), QString());
        current.outcome = execute_plan(plan, current.dataSpaceRoot, options, progress, cancelled);
        current.applied = record_execution(
            current.baseline, current.outcome,
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString());
        current.ok = true;
    };

    const auto notify = [this, job] { complete(job); };

    // The task is visible before the worker starts, so a progress signal can
    // never arrive before its "started" signal.
    const QPointer<SyncController> lifetime(this);
    set_busy(true);
    if (!lifetime) return;
    if (job->kind == Job::Kind::kPreview) {
        emit previewStarted(job->preview.mappingId);
    } else {
        emit executionStarted(job->execute.taskId);
    }
    if (!lifetime) return;
    if (job->kind == Job::Kind::kPreview) m_previewProgressTimer.start();

    try {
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
    } catch (const std::exception& error) {
        job->ok = false;
        job->error = error.what();
        complete(job);
    }
}

bool SyncController::publish_preview_progress(Job* job) {
    const QPointer<SyncController> lifetime(this);
    const auto generation = job->taskGeneration;
    for (int phase = 0; phase < 2; ++phase) {
        std::optional<Job::PreviewProgress> progress;
        {
            const std::lock_guard lock(job->previewProgressMutex);
            // Take only one value before invoking user code. A progress handler
            // may enter a nested event loop, complete the job and start another.
            // Leaving the second phase pending lets completion flush it first.
            for (auto& pending : job->previewProgress) {
                if (pending) {
                    progress = std::move(pending);
                    pending.reset();
                    break;
                }
            }
        }
        if (!progress) break;
        const QString path = QString::fromStdString(progress->value.current);
        emit previewProgress(static_cast<int>(progress->value.visited),
                             progress->peer ? QStringLiteral("对端：%1").arg(path) : path);
        // Never dereference the job after an emission until its identity and
        // lifetime are checked; an allocator may reuse the same Job address.
        if (!lifetime || m_jobGeneration != generation || m_active != job) return false;
    }
    return true;
}

void SyncController::complete(Job* job) {
    if (job == nullptr || job != m_active) {
        return;
    }
    const QPointer<SyncController> lifetime(this);
    if (job->thread.joinable()) {
        job->thread.join();
    }
    m_previewProgressTimer.stop();
    // Joining freezes the mailbox. Flush both phase tails before success,
    // failure or cancellation, including tasks shorter than the timer interval.
    // Keep the job attached during progress so cancel() and destruction work.
    if (job->kind == Job::Kind::kPreview && !publish_preview_progress(job)) return;
    m_active = nullptr;
    // Publish all state before idle is observable. An idle handler may start
    // another job immediately; no old completion may mutate that new preview.
    if (job->kind == Job::Kind::kPreview) {
        if (job->cancel.load() || !job->ok) {
            m_hasSession = false;
            emit previewFailed(job->cancel.load() ? QStringLiteral("扫描已取消，请重新扫描。")
                : job->error.empty() ? QStringLiteral("扫描或预览失败。") : QString::fromStdString(job->error));
        } else {
            m_session = std::move(job->session);
            m_baseline = std::move(job->baseline);
            m_previewRequest = std::move(job->preview);
            m_hasSession = true;
            emit previewReady(QString::fromStdString(m_session.mapping_id),
                              static_cast<int>(m_session.items.size()));
        }
        delete job;
        if (lifetime) set_busy(false);
        return;
    }
    if (!job->ok) {
        if (!job->preflightOnly) {
            m_session = SyncSession{};
            m_hasSession = false;
            ++m_previewRevision;
        }
        emit executionFailed(job->error.empty() ? QStringLiteral("同步任务失败。") : QString::fromStdString(job->error));
        delete job;
        if (lifetime) set_busy(false);
        return;
    }
    if (!job->changedPaths.isEmpty()) {
        m_session = std::move(job->session);
        ++m_previewRevision;
        emit executionBlocked(job->changedPaths);
        delete job;
        if (lifetime) set_busy(false);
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

    if (!job->preflightOnly && m_store != nullptr) {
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
    if (lifetime && !job->preflightOnly && !mappingId.empty()) {
        emit baselineChanged(QString::fromStdString(mappingId));
    }
    delete job;
    if (lifetime) set_busy(false);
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
    const bool applied = ::stsync::desktop::decide(m_session, path.toStdString(), choice, name);
    if (applied) ++m_previewRevision;
    return applied;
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
    const int applied = static_cast<int>(choice == core::DecisionChoice::kKeepBothRenamed
        ? ::stsync::desktop::decide_batch_renamed(m_session, suggest_renamed_targets(m_session, collected))
        : ::stsync::desktop::decide_batch(m_session, collected, choice));
    if (applied != 0) ++m_previewRevision;
    return applied;
}

}  // namespace stsync::desktop
