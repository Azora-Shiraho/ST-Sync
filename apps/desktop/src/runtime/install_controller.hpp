#pragma once

// Install controller: runs an install plan and reports its stages.
//
// It drives TaskController with the stages of install_plan.hpp: locating the
// tools, fetching or updating the source, preparing dependencies, validating the
// instance and recording the profile. Each external program runs as one child
// process with a bounded timeout; a cancel stops the running process tree and
// leaves the instance in a recoverable state (the stage that owns the partial
// work is marked resumable).
//
// The controller never writes the profile itself: it reports the instance it
// validated and the caller stores it.

#include <QObject>
#include <QString>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>
#include <utility>

#include "engine/install_plan.hpp"
#include "engine/profile.hpp"
#include "runtime/task_controller.hpp"

class QThread;

namespace stsync::desktop {

struct InstallOutcome {
    bool ok{false};
    bool cancelled{false};
    QString error;
    InstallStage failed_stage{InstallStage::kDetectDirectory};
    std::string commit;         // read back after a checkout when available
    std::string version;        // version hint of the installed instance
    bool dependencies_ready{false};
    TavernInstance instance;    // filled on success, ready to store
};

class InstallController : public QObject {
    Q_OBJECT

public:
    explicit InstallController(TaskController* tasks, QObject* parent = nullptr);
    ~InstallController() override;

    // Starts installing. Returns immediately; the outcome arrives through
    // finished(). A second call while a task runs is refused.
    bool start(const InstallRequest& request);
    void cancel();

    bool running() const { return m_running; }
    const InstallRequest& request() const { return m_request; }

    // Opt-in storage, supplied by the window (tests use an isolated file).
    void set_journal_file(const QString& file) { m_journal_file = file; }
    std::optional<InstallRequest> pending_request(QString* error = nullptr) const;
    bool acknowledge_profile_saved(QString* error = nullptr);
    using StepRunner = std::function<CommandResult(const InstallStep&, const std::function<bool()>&)>;
    // Enables deterministic process faults in isolated acceptance tests.
    void set_step_runner(StepRunner runner) { m_run_step = std::move(runner); }

signals:
    void running_changed(bool running);
    void finished(const InstallOutcome& outcome);
    void stage_detail(const QString& stage_id, const QString& detail);

private:
    void execute();
    QThread* m_worker = nullptr;
    TaskController* m_tasks = nullptr;
    InstallRequest m_request;
    bool m_running{false};
    std::string m_read_commit;
    QString m_journal_file;
    bool save_pending(InstallStage stage, QString* error);
    StepRunner m_run_step = run_install_step;
};

// The command runner of one plan step is declared in engine/install_plan.hpp,
// which this header includes: the engine owns the plan and its execution.

}  // namespace stsync::desktop
