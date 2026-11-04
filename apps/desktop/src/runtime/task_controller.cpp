// Task controller: one running long task at a time, with stages and cancellation.
//
// The controller is the single owner of "a task is running": every page asks it
// instead of keeping its own flag, so two operations can never fight over the
// same directory. Cancellation is cooperative and checked at stage boundaries,
// which is the only safe point: a step that started a child process is
// responsible for stopping it before it returns.

#include "runtime/task_controller.hpp"

#include <exception>
#include <string>
#include <utility>
#include <vector>

namespace stsync::desktop {

namespace {

QString skipped_text() { return QStringLiteral("任务已取消，未执行该阶段。"); }

}  // namespace

const char* to_string(TaskStageState state) {
    switch (state) {
        case TaskStageState::kPending:
            return "pending";
        case TaskStageState::kRunning:
            return "running";
        case TaskStageState::kSucceeded:
            return "succeeded";
        case TaskStageState::kFailed:
            return "failed";
        case TaskStageState::kCancelled:
            return "cancelled";
        case TaskStageState::kSkipped:
            return "skipped";
    }
    return "pending";
}

QString task_stage_state_label(TaskStageState state) {
    switch (state) {
        case TaskStageState::kPending:
            return QStringLiteral("等待中");
        case TaskStageState::kRunning:
            return QStringLiteral("进行中");
        case TaskStageState::kSucceeded:
            return QStringLiteral("已完成");
        case TaskStageState::kFailed:
            return QStringLiteral("失败");
        case TaskStageState::kCancelled:
            return QStringLiteral("已取消");
        case TaskStageState::kSkipped:
            return QStringLiteral("已跳过");
    }
    return QStringLiteral("等待中");
}

TaskController::TaskController(QObject* parent, CancelToken cancellation)
    : QObject(parent),
      m_cancel_requested(cancellation ? cancellation : std::make_shared<std::atomic_bool>(false)),
      m_shared_cancellation(static_cast<bool>(cancellation)) {}

bool TaskController::reserve_external(const QString& task_id) {
    if (busy() || task_id.isEmpty()) return false;
    m_active_id = task_id;
    m_cancel_requested = std::make_shared<std::atomic_bool>(false);
    return true;
}

void TaskController::finish_external(const QString& task_id, const Outcome& outcome) {
    if (!owns(task_id)) return;
    // An external reservation never reuses its token. Keep old observers
    // revoked before publishing completion; reserve_external creates a new one.
    m_cancel_requested->store(true);
    m_cancel_requested = std::make_shared<std::atomic_bool>(false);
    m_active_id.clear();
    emit finished(task_id, outcome);
}

void TaskController::request_cancel(const QString& task_id) {
    if (m_active_id.isEmpty() || m_active_id != task_id) {
        // A cancel for another task must not stop the task that is running.
        return;
    }
    m_cancel_requested->store(true);
}

void TaskController::report_progress(int percent, const QString& detail) {
    emit progress_changed(m_active_id, percent, detail);
}

void TaskController::report_stage(const TaskStage& stage, TaskStageState state,
                                  const QString& detail) {
    emit stage_changed(m_active_id, stage.id, state, detail);
}

TaskController::Outcome TaskController::run(const QString& task_id, const QString& title,
                                            const std::vector<TaskStage>& stages,
                                            const std::function<TaskStepResult(TaskStage&)>& step) {
    Outcome outcome;
    if (!m_active_id.isEmpty()) {
        outcome.ok = false;
        outcome.error = QStringLiteral("已有任务正在运行，请等待其结束。");
        outcome.result_text = outcome.error;
        return outcome;
    }
    if (task_id.isEmpty()) {
        outcome.ok = false;
        outcome.error = QStringLiteral("任务缺少标识，无法开始。");
        outcome.result_text = outcome.error;
        return outcome;
    }

    m_active_id = task_id;
    m_title = title;
    if (!m_shared_cancellation) m_cancel_requested->store(false);

    const int total = static_cast<int>(stages.size());
    emit started(task_id, title, total);

    std::vector<TaskStage> working = stages;
    bool cancelled = false;
    bool failed = false;
    QString failure_detail;

    for (int index = 0; index < total; ++index) {
        TaskStage& stage = working[static_cast<std::size_t>(index)];
        if (cancel_requested()) {
            cancelled = true;
        }

        if (cancelled) {
            stage.state = TaskStageState::kCancelled;
            report_stage(stage, TaskStageState::kCancelled, QStringLiteral("任务已取消。"));
            for (int rest = index + 1; rest < total; ++rest) {
                TaskStage& later = working[static_cast<std::size_t>(rest)];
                later.state = TaskStageState::kSkipped;
                report_stage(later, TaskStageState::kSkipped, skipped_text());
            }
            break;
        }

        stage.state = TaskStageState::kRunning;
        report_stage(stage, TaskStageState::kRunning, QString());
        report_progress(total > 0 ? (index * 100) / total : 0, stage.title);

        TaskStepResult result;
        try {
            result = step(stage);
        } catch (const std::exception& error) {
            result.ok = false;
            result.error = QStringLiteral("阶段执行时发生异常：") +
                           QString::fromUtf8(error.what()) + QStringLiteral("。");
        } catch (...) {
            result.ok = false;
            result.error = QStringLiteral("阶段执行时发生未知异常。");
        }

        if (result.cancelled) {
            stage.state = TaskStageState::kCancelled;
            report_stage(stage, TaskStageState::kCancelled, QStringLiteral("任务已取消。"));
            for (int rest = index + 1; rest < total; ++rest) {
                TaskStage& later = working[static_cast<std::size_t>(rest)];
                later.state = TaskStageState::kSkipped;
                report_stage(later, TaskStageState::kSkipped, skipped_text());
            }
            cancelled = true;
            break;
        }

        if (!result.ok) {
            // One failing step stops the task: later steps depend on it.
            stage.state = TaskStageState::kFailed;
            failure_detail = result.error.isEmpty() ? QStringLiteral("阶段失败，没有提供原因。")
                                                    : result.error;
            stage.detail = failure_detail;
            report_stage(stage, TaskStageState::kFailed, failure_detail);
            for (int rest = index + 1; rest < total; ++rest) {
                TaskStage& later = working[static_cast<std::size_t>(rest)];
                later.state = TaskStageState::kSkipped;
                report_stage(later, TaskStageState::kSkipped,
                             QStringLiteral("前序阶段失败，未执行该阶段。"));
            }
            failed = true;
            break;
        }

        stage.state = TaskStageState::kSucceeded;
        stage.detail = result.detail;
        report_stage(stage, TaskStageState::kSucceeded, result.detail);
        report_progress(total > 0 ? ((index + 1) * 100) / total : 100, stage.title);
    }

    if (cancelled) {
        outcome.ok = false;
        outcome.cancelled = true;
        outcome.result_text = QStringLiteral("任务已取消。");
    } else if (failed) {
        outcome.ok = false;
        outcome.error = failure_detail;
        outcome.result_text = QStringLiteral("任务失败，已停止后续阶段。");
    } else {
        outcome.ok = true;
        outcome.result_text = QStringLiteral("任务已完成。");
        report_progress(100, title);
    }

    // The identity is released before the result is announced, so a slot may
    // start the next task from the finished() handler.
    const QString finished_id = m_active_id;
    m_active_id.clear();
    m_title.clear();
    if (!m_shared_cancellation) m_cancel_requested->store(false);
    emit finished(finished_id, outcome);
    return outcome;
}

TaskController::Outcome TaskController::run_single(const QString& task_id, const QString& title,
                                                   const std::function<TaskStepResult()>& step) {
    std::vector<TaskStage> stages;
    TaskStage stage;
    stage.id = task_id;
    stage.title = title;
    stages.push_back(stage);
    return run(task_id, title, stages, [&step](TaskStage&) { return step(); });
}

}  // namespace stsync::desktop
