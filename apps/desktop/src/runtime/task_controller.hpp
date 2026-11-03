#pragma once

// Task controller: one running long task at a time, with stages and cancellation.
//
// Scanning, installing, updating and starting are long operations that must be
// observable, cancellable and mutually exclusive per target directory. The
// controller owns their common bookkeeping: identity, stage list, progress,
// result text and the cancel request, so pages and the task area show the same
// state instead of each keeping its own flag.
//
// Cancellation is cooperative: work runs in steps between event loop turns, asks
// is_cancelled() and stops at the next boundary. Anything a step started is
// stopped by that step before it returns.

#include <QObject>
#include <QString>

#include <atomic>
#include <memory>
#include <cstdint>
#include <functional>
#include <vector>

namespace stsync::desktop {

enum class TaskStageState : std::uint8_t {
    kPending = 0,
    kRunning,
    kSucceeded,
    kFailed,
    kCancelled,
    kSkipped,
};

const char* to_string(TaskStageState state);
QString task_stage_state_label(TaskStageState state);

struct TaskStage {
    QString id;
    QString title;  // Simplified Chinese
    TaskStageState state{TaskStageState::kPending};
    QString detail;
};

// Result of one step: an empty error means success.
struct TaskStepResult {
    bool ok{true};
    bool cancelled{false};
    QString error;
    QString detail;
};

class TaskController : public QObject {
    Q_OBJECT

public:
    struct Outcome {
        bool ok{false};
        bool cancelled{false};
        QString error;
        QString result_text;
    };

    using CancelToken = std::shared_ptr<std::atomic_bool>;
    explicit TaskController(QObject* parent = nullptr, CancelToken cancellation = {});

    // GUI-owned reservation while an external worker runs a private controller.
    bool reserve_external(const QString& task_id);
    void finish_external(const QString& task_id, const Outcome& outcome);
    CancelToken cancellation_token() const { return m_cancel_requested; }

    // Identity of the currently running task, empty when none runs.
    QString active_task_id() const { return m_active_id; }
    bool busy() const { return !m_active_id.isEmpty(); }
    // True when a task with this identity runs.
    bool owns(const QString& task_id) const { return m_active_id == task_id; }
    // Cooperative cancellation of the running task; a request for another task
    // is ignored.
    void request_cancel(const QString& task_id);
    bool cancel_requested() const { return m_cancel_requested->load(); }

    // Runs `stages` in order. `step` performs one stage and is called on the
    // event loop, so it may start a child process and wait with a bounded loop
    // that calls is_cancelled(). Emits exactly one finished() per start.
    Outcome run(const QString& task_id, const QString& title, const std::vector<TaskStage>& stages,
                const std::function<TaskStepResult(TaskStage&)>& step);

    // Convenience for a one stage task, for example a directory scan.
    Outcome run_single(const QString& task_id, const QString& title,
                       const std::function<TaskStepResult()>& step);

signals:
    void started(const QString& task_id, const QString& title, int stage_count);
    void stage_changed(const QString& task_id, const QString& stage_id, TaskStageState state,
                       const QString& detail);
    void progress_changed(const QString& task_id, int percent, const QString& detail);
    void finished(const QString& task_id, const TaskController::Outcome& outcome);

private:
    void report_progress(int percent, const QString& detail);
    void report_stage(const TaskStage& stage, TaskStageState state, const QString& detail);

    QString m_active_id;
    QString m_title;
    CancelToken m_cancel_requested;
    bool m_shared_cancellation{false};
};

}  // namespace stsync::desktop
