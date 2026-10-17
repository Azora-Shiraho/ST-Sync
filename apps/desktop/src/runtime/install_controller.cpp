// Install controller: runs an install plan and reports its stages.
//
// The plan comes from engine/install_plan.hpp and is executed stage by stage
// through the task controller, so the task area shows the same stages the plan
// declares and one install can never overlap another operation. The controller
// never writes the profile: it reports the instance it validated and the caller
// stores it.
//
// Cancellation is cooperative. The task controller is told to cancel, a running
// command polls that request and ends the process tree it started, and every
// later stage is skipped. The plan marks the stages that can be repeated, so a
// stopped stage is retried instead of restarting the whole install.

#include "runtime/install_controller.hpp"

#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <QString>
#include <QTimer>
#include <QVariant>

#include "engine/toolchain.hpp"

namespace stsync::desktop {

namespace {

namespace fs = std::filesystem;

// A controller has no member for "cancel arrived before the plan started", so
// the request is kept as a dynamic property of the object. The deferred plan
// reads and clears it; nothing else uses the property.
constexpr const char* kCancelProperty = "stsync_install_cancel_requested";

QString from_utf8(const std::string& text) { return QString::fromUtf8(text); }

std::string trim(std::string text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

bool read_text_file(const fs::path& file, std::string* text) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return false;
    }
    std::string buffer((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    if (stream.bad()) {
        return false;
    }
    *text = std::move(buffer);
    return true;
}

// First string value of a JSON key. A package file names its version near the
// top, so the first match is the version of the instance itself.
std::string read_json_string_field(const std::string& text, const std::string& key) {
    const std::string needle = "\"" + key + "\"";
    std::size_t position = text.find(needle);
    while (position != std::string::npos) {
        std::size_t cursor = text.find(':', position + needle.size());
        if (cursor != std::string::npos) {
            ++cursor;
            while (cursor < text.size() &&
                   (text[cursor] == ' ' || text[cursor] == '\t' || text[cursor] == '\n' ||
                    text[cursor] == '\r')) {
                ++cursor;
            }
            if (cursor < text.size() && text[cursor] == '"') {
                const std::size_t end = text.find('"', cursor + 1);
                if (end != std::string::npos) {
                    return text.substr(cursor + 1, end - cursor - 1);
                }
            }
        }
        position = text.find(needle, position + needle.size());
    }
    return {};
}

std::string instance_version_hint(const fs::path& instance_directory) {
    std::string text;
    if (!read_text_file(instance_directory / "package.json", &text)) {
        return {};
    }
    return read_json_string_field(text, "version");
}

InstallStage stage_of_blocker(const std::string& tool) {
    if (tool == "instance_directory") {
        return InstallStage::kDetectDirectory;
    }
    if (tool == "instance_id") {
        return InstallStage::kRecordProfile;
    }
    return InstallStage::kCheckTools;
}

std::string stage_text(InstallStage stage) { return to_string(stage); }

// Failure text of one command stage: the stage names itself, and the first
// available reason is used so the interface can show something actionable.
QString command_failure_text(const InstallStep& step, const CommandResult& command) {
    std::string text = step.title.empty() ? std::string("命令阶段") : step.title;
    text += "失败";
    if (!command.failure.empty()) {
        text += "：" + command.failure;
    } else if (!command.standard_error.empty()) {
        text += "：" + trim(command.standard_error);
    } else if (command.timed_out) {
        text += "：命令执行超时。";
    } else if (!command.started) {
        text += "：命令没有启动。";
    } else {
        text += "：命令返回非零退出码（" + std::to_string(command.exit_code) + "）。";
    }
    if (!text.empty() && text.back() != '。') {
        text += "。";
    }
    return from_utf8(text);
}

}  // namespace

InstallController::InstallController(TaskController* tasks, QObject* parent)
    : QObject(parent), m_tasks(tasks) {}

bool InstallController::start(const InstallRequest& request) {
    if (m_running) {
        return false;
    }
    if (m_tasks == nullptr) {
        return false;
    }
    if (m_tasks->busy()) {
        // One long task at a time: the caller must wait for the running one.
        return false;
    }

    m_request = request;
    m_read_commit.clear();
    m_running = true;
    setProperty(kCancelProperty, false);

    // The plan is executed on the next event loop turn so start() returns
    // immediately and the interface stays responsive while it is prepared.
    QTimer::singleShot(0, this, [this]() {
        InstallOutcome outcome;
        outcome.failed_stage = InstallStage::kDetectDirectory;

        const auto finish = [this](InstallOutcome& result) -> void {
            m_running = false;
            emit finished(result);
        };

        if (property(kCancelProperty).toBool()) {
            setProperty(kCancelProperty, false);
            outcome.ok = false;
            outcome.cancelled = true;
            finish(outcome);
            return;
        }

        const QString task_id =
            QStringLiteral("install:") + from_utf8(m_request.instance_id);

        std::error_code code;
        const bool existing_repository =
            fs::is_directory(m_request.instance_directory / ".git", code) && !code;
        const bool dependencies_present = has_dependency_tree(m_request.instance_directory);
        const InstallTools tools = locate_install_tools(m_request);
        const InstallPlan plan =
            plan_install(m_request, tools, existing_repository, dependencies_present);

        // A required blocker stops the install before any stage runs, and the
        // stage it belongs to is named in the result.
        for (const InstallBlocker& blocker : plan.blockers) {
            if (blocker.requirement == ToolRequirement::kRequired) {
                outcome.ok = false;
                outcome.failed_stage = stage_of_blocker(blocker.tool);
                outcome.error = from_utf8("安装无法开始：" + blocker.detail);
                finish(outcome);
                return;
            }
        }
        for (const InstallBlocker& blocker : plan.blockers) {
            if (blocker.requirement == ToolRequirement::kOptional) {
                emit stage_detail(from_utf8(stage_text(stage_of_blocker(blocker.tool))),
                                  from_utf8(blocker.detail));
            }
        }

        std::vector<TaskStage> stages;
        std::map<std::string, const InstallStep*> step_by_id;
        for (const InstallStep& step : plan.steps) {
            TaskStage stage;
            stage.id = from_utf8(stage_text(step.stage));
            stage.title = from_utf8(step.title);
            stages.push_back(stage);
            step_by_id[stage_text(step.stage)] = &step;
        }

        TavernInstance instance;
        InstallStage current_stage = InstallStage::kDetectDirectory;
        bool completed = false;

        // A running command polls this between reads, so a cancel ends the
        // process tree the command started instead of waiting for its timeout.
        const std::function<bool()> wait_for_cancel = [this]() {
            return m_tasks != nullptr && m_tasks->cancel_requested();
        };

        const auto step = [&](TaskStage& stage) -> TaskStepResult {
            TaskStepResult result;
            const auto found = step_by_id.find(stage.id.toStdString());
            if (found == step_by_id.end()) {
                result.ok = false;
                result.error = QStringLiteral("安装计划缺少该阶段，无法继续。");
                return result;
            }
            const InstallStep& plan_step = *found->second;
            current_stage = plan_step.stage;

            if (plan_step.kind == InstallStepKind::kInternal) {
                if (m_tasks->cancel_requested()) {
                    result.cancelled = true;
                    return result;
                }
            }
            emit stage_detail(stage.id, from_utf8(plan_step.title));

            switch (plan_step.stage) {
                case InstallStage::kDetectDirectory: {
                    if (m_request.instance_directory.empty()) {
                        result.ok = false;
                        result.error = QStringLiteral("尚未选择要安装或接管的目录。");
                        return result;
                    }
                    if (m_request.source == InstallSource::kExistingDirectory &&
                        !fs::is_directory(m_request.instance_directory, code)) {
                        result.ok = false;
                        result.error =
                            QStringLiteral("要接管的目录不存在或不是目录：") +
                            from_utf8(path_to_utf8(m_request.instance_directory)) +
                            QStringLiteral("。");
                        return result;
                    }
                    if (!fs::is_directory(m_request.instance_directory, code)) {
                        fs::create_directories(m_request.instance_directory.parent_path(), code);
                        if (code) {
                            result.ok = false;
                            result.error = QStringLiteral("无法创建实例目录的父目录：") +
                                           from_utf8(path_to_utf8(
                                               m_request.instance_directory.parent_path())) +
                                           QStringLiteral("。");
                            return result;
                        }
                    }
                    result.detail = QStringLiteral("目录可用。");
                    return result;
                }
                case InstallStage::kCheckTools: {
                    if (m_request.source != InstallSource::kExistingDirectory && !tools.git.ok()) {
                        result.ok = false;
                        result.error = QStringLiteral("未找到 Git，无法获取程序源码。");
                        return result;
                    }
                    result.detail = QStringLiteral("已核对可用组件。");
                    return result;
                }
                case InstallStage::kPrepareDependencies: {
                    if (plan_step.kind == InstallStepKind::kInternal) {
                        // Without npm the stage is not skipped silently: the
                        // instance can still be recorded, but it cannot run.
                        result.detail = QStringLiteral("未找到 npm，本次未准备依赖。");
                        return result;
                    }
                    const CommandResult command = run_install_step(plan_step, wait_for_cancel);
                    if (!command.ok()) {
                        if (wait_for_cancel()) {
                            result.cancelled = true;
                            return result;
                        }
                        result.ok = false;
                        result.error = command_failure_text(plan_step, command);
                        return result;
                    }
                    result.detail = QStringLiteral("依赖已准备。");
                    return result;
                }
                case InstallStage::kFetchLauncher:
                case InstallStage::kFetchSource:
                case InstallStage::kCheckoutVersion: {
                    if (plan_step.stage == InstallStage::kCheckoutVersion) {
                        const WorkspaceState workspace = inspect_git_workspace(m_request, tools.git);
                        emit stage_detail(stage.id, from_utf8(summarize_workspace_state(workspace)));
                        if (!workspace.inspected || workspace.has_local_changes()) {
                            result.ok = false;
                            result.error = QStringLiteral("版本对齐已暂停，请先核对并保留本地修改和未跟踪内容。");
                            return result;
                        }
                    }
                    const CommandResult command = run_install_step(plan_step, wait_for_cancel);
                    if (!command.ok()) {
                        if (wait_for_cancel()) {
                            result.cancelled = true;
                            return result;
                        }
                        result.ok = false;
                        result.error = command_failure_text(plan_step, command);
                        return result;
                    }
                    if (plan_step.stage == InstallStage::kCheckoutVersion) {
                        m_read_commit = trim(command.standard_output);
                    }
                    result.detail = QStringLiteral("命令已成功执行。");
                    return result;
                }
                case InstallStage::kValidate: {
                    if (m_request.install_launcher ||
                        m_request.source == InstallSource::kLauncherInstall) {
#if defined(_WIN32)
                        const fs::path launcher_entry = m_request.launcher_directory / "Launcher.bat";
#else
                        const fs::path launcher_entry = m_request.launcher_directory / "launcher.sh";
#endif
                        if (!fs::is_regular_file(launcher_entry, code)) {
                            result.ok = false;
                            result.error = QStringLiteral("Launcher 入口校验失败，未写入安装档案。");
                            return result;
                        }
                    }
                    const fs::path entry = m_request.instance_directory /
                                           path_from_utf8(m_request.entry_relative_path);
                    if (m_request.entry_relative_path.empty()) {
                        result.ok = false;
                        result.error = QStringLiteral("尚未确定实例入口，无法校验。");
                        return result;
                    }
                    if (!fs::exists(entry, code)) {
                        result.ok = false;
                        result.error = QStringLiteral("实例入口不存在：") +
                                       from_utf8(path_to_utf8(entry)) + QStringLiteral("。");
                        return result;
                    }
                    const bool validated_repository =
                        fs::exists(m_request.instance_directory / ".git", code) && !code;
                    if (validated_repository && tools.git.ok()) {
                        // The version identity of a checkout is its commit.
                        const InstallStep read_back = plan_rev_parse(m_request, tools.git);
                        const CommandResult command =
                            run_install_step(read_back, wait_for_cancel);
                        if (command.ok()) {
                            m_read_commit = trim(command.standard_output);
                        } else if (wait_for_cancel()) {
                            result.cancelled = true;
                            return result;
                        }
                    }
                    instance.instance_id = m_request.instance_id;
                    instance.display_name = path_to_utf8(m_request.instance_directory.filename());
                    const std::optional<std::string> relative =
                        relative_inside(path_to_utf8(m_request.data_space_root),
                                        path_to_utf8(m_request.instance_directory));
                    instance.relative_path = relative.has_value() ? *relative
                                                                  : path_to_utf8(
                                                                        m_request.instance_directory
                                                                            .filename());
                    instance.entry_relative_path = m_request.entry_relative_path;
                    instance.branch = m_request.branch;
                    instance.commit = m_read_commit;
                    instance.version_hint = instance_version_hint(m_request.instance_directory);
                    instance.sync_method = validated_repository ? SyncMethod::kGitSource
                                                               : SyncMethod::kFileSync;
                    instance.active = true;
                    if (!m_request.launcher_directory.empty()) {
                        const auto launcher_relative = relative_inside(
                            path_to_utf8(m_request.data_space_root),
                            path_to_utf8(m_request.launcher_directory));
                        if (launcher_relative) instance.launcher_relative_path = *launcher_relative;
                    }
                    completed = true;
                    result.detail = QStringLiteral("入口与依赖已校验。");
                    return result;
                }
                case InstallStage::kRecordProfile:
                    // The controller never writes the profile: the caller stores
                    // the instance it received in the result.
                    result.detail = QStringLiteral("档案由调用方写入。");
                    return result;
            }
            result.ok = false;
            result.error = QStringLiteral("安装计划包含未知阶段，无法执行。");
            return result;
        };

        const TaskController::Outcome task_outcome =
            m_tasks->run(task_id, QStringLiteral("安装酒馆实例"), stages, step);

        outcome.ok = task_outcome.ok;
        outcome.cancelled = task_outcome.cancelled;
        outcome.error = task_outcome.error;
        outcome.failed_stage = current_stage;
        outcome.commit = m_read_commit;
        outcome.dependencies_ready = has_dependency_tree(m_request.instance_directory);
        if (completed) {
            outcome.version = instance.version_hint;
            outcome.instance = instance;
        } else if (!task_outcome.ok && !task_outcome.cancelled) {
            // Name the stage that owns the failed work and whether it can be
            // repeated instead of restarting the whole install.
            const auto found = step_by_id.find(stage_text(current_stage));
            const bool resumable =
                found != step_by_id.end() && found->second->resumable;
            const QString suffix = resumable ? QStringLiteral("该阶段可以重试。")
                                             : QStringLiteral("该阶段需要重新开始。");
            outcome.error = outcome.error.isEmpty()
                                ? suffix
                                : outcome.error + suffix;
        }
        finish(outcome);
    });
    return true;
}

void InstallController::cancel() {
    if (!m_running) {
        return;
    }
    if (m_tasks != nullptr) {
        const QString task_id =
            QStringLiteral("install:") + from_utf8(m_request.instance_id);
        if (m_tasks->owns(task_id)) {
            m_tasks->request_cancel(task_id);
            return;
        }
    }
    // The plan has not reached the task controller yet: remember the request so
    // the deferred plan stops before its first stage.
    setProperty(kCancelProperty, true);
}

}  // namespace stsync::desktop
