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
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QUrl>
#include <QUuid>
#include <QThread>
#include <QVariant>

#include "engine/toolchain.hpp"
#include "runtime/component_prepare.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {

namespace {

namespace fs = std::filesystem;

// A controller has no member for "cancel arrived before the plan started", so
// the request is kept as a dynamic property of the object. The deferred plan
// reads and clears it; nothing else uses the property.


QString from_utf8(const std::string& text) { return QString::fromUtf8(text); }

// URL credentials and proxy settings are deliberately not persisted. Recovery
// is explicit and uses the current settings; no command runs on application load.
QString public_source(const std::string& source) {
    QUrl url(from_utf8(source));
    if (url.scheme().size() > 1) {
        return url.adjusted(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment).toString();
    }
    return from_utf8(source);
}

CommandResult fetch_into_staging(const InstallStep& step,
                                const std::function<bool()>& cancelled,
                                const InstallController::StepRunner& run) {
    if (step.arguments.empty() || step.arguments.front() != "clone") {
        return run(step, cancelled);
    }
    CommandResult failure;
    const fs::path target = path_from_utf8(step.arguments.back());
    const fs::path staging = target.parent_path() /
        (".stsync-download-" + core::sha256_hex(path_to_utf8(target)).substr(0, 20));
    std::error_code code;
    // Never merge a fresh download into unknown contents, or follow a link.
    if (fs::is_symlink(target, code) ||
        (fs::exists(target, code) && (!fs::is_directory(target, code) || !fs::is_empty(target, code)))) {
        failure.failure = "下载目标已有内容，已保留现场；请选择空目录或接管已有安装。";
        return failure;
    }
    // Preserve the interrupted attempt rather than deleting partial contents.
    if (fs::exists(staging, code) || fs::is_symlink(staging, code)) {
        fs::path retained = staging;
        retained += ".incomplete-" + QUuid::createUuid().toString(QUuid::Id128).toStdString();
        fs::rename(staging, retained, code);
        if (code) {
            failure.failure = "无法保留上次下载的暂存内容，未开始重试。";
            return failure;
        }
    }
    InstallStep download = step;
    download.arguments.back() = path_to_utf8(staging);
    CommandResult result = run(download, cancelled);
    if (!result.ok() || cancelled()) return result;
    InstallRequest verification;
    verification.instance_directory = staging;
    ToolInfo git;
    git.executable = step.executable;
    const CommandResult verified = run(plan_rev_parse(verification, git), cancelled);
    if (!verified.ok() || cancelled()) return verified;
    // Recheck immediately before publishing; remove only an empty directory.
    if (fs::exists(target, code)) {
        if (fs::is_symlink(target, code) || !fs::is_directory(target, code) ||
            !fs::is_empty(target, code) || !fs::remove(target, code)) {
            failure.failure = "下载目标已变化，已保留下载暂存和目标内容。";
            return failure;
        }
    }
    fs::rename(staging, target, code);
    if (code) {
        failure.failure = "下载完成但无法移入目标目录，暂存内容已保留。";
        return failure;
    }
    return result;
}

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
    const std::string diagnostic = command.failure + "\n" + command.standard_error + "\n" + command.standard_output;
    const auto has = [&](const char* value) { return diagnostic.find(value) != std::string::npos; };
    std::string reason;
    if (command.timed_out || has("ETIMEDOUT") || has("ECONNRESET")) {
        reason = "连接超时或中断，请检查网络、代理和下载源后重试。";
    } else if (has("EPERM") || has("-4048") || has("EACCES") || has("EBUSY")) {
        reason = "文件被占用或访问受限，请关闭正在使用该目录的酒馆进程，并检查目录权限后重试。";
    } else if (has("ENOENT") || has("-4058")) {
        reason = "所需文件或目录不存在，请检查酒馆目录中的 package.json、运行组件和依赖文件是否完整。";
    } else if (has("EUSAGE") || has("in sync") || has("Missing:") || has("Invalid:")) {
        reason = "依赖清单与锁定文件不一致，请核对 package.json 和 package-lock.json 是否来自同一版本后重试。";
    }
    std::string text = step.title.empty() ? std::string("命令阶段") : step.title;
    text += "失败";
    if (!reason.empty()) {
        text += "：" + reason;
    } else if (!command.failure.empty()) {
        text += "：" + command.failure;
    } else if (!command.standard_error.empty() || !command.standard_output.empty()) {
        text += "：命令未能完成，请检查运行组件、目录权限和下载源（退出码 " +
                std::to_string(command.exit_code) + "）。";
    } else if (command.timed_out) {
        text += "：命令执行超时。";
    } else if (!command.started) {
        text += "：命令没有启动。";
    } else {
        text += "：命令返回非零退出码（" + std::to_string(command.exit_code) + "）。";
    }
    if (!text.empty() && !text.ends_with("。")) {
        text += "。";
    }
    return from_utf8(text);
}

}  // namespace

InstallController::InstallController(TaskController* tasks, QObject* parent)
    : QObject(parent), m_tasks(tasks) {}

bool InstallController::save_pending(InstallStage stage, QString* error) {
    if (m_journal_file.isEmpty()) return true;
    const auto& r = m_request;
    QJsonObject object{
        {"schema", 1}, {"stage", from_utf8(to_string(stage))},
        {"source", from_utf8(to_string(r.source))},
        {"instance_id", from_utf8(r.instance_id)},
        {"instance_directory", from_utf8(path_to_utf8(r.instance_directory))},
        {"data_space_root", from_utf8(path_to_utf8(r.data_space_root))},
        {"repository_url", public_source(r.repository_url)},
        {"mirror_url", public_source(r.mirror_url)},
        {"branch", from_utf8(r.branch)}, {"target_commit", from_utf8(r.target_commit)},
        {"npm_registry", public_source(r.npm_registry)},
        {"git_mirror_prefix", public_source(r.git_mirror_prefix)},
        {"entry_relative_path", from_utf8(r.entry_relative_path)},
        {"install_launcher", r.install_launcher},
        {"launcher_directory", from_utf8(path_to_utf8(r.launcher_directory))},
        {"launcher_repository_url", public_source(r.launcher_repository_url)}};
    if (!QDir().mkpath(QFileInfo(m_journal_file).absolutePath())) {
        if (error) *error = QStringLiteral("无法创建安装任务记录目录，未执行后续阶段。");
        return false;
    }
    QSaveFile file(m_journal_file);
    const QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error) *error = QStringLiteral("无法保存安装任务记录，未执行后续阶段。");
        return false;
    }
    return true;
}

std::optional<InstallRequest> InstallController::pending_request(QString* error) const {
    if (error) error->clear();
    if (m_journal_file.isEmpty() || !QFileInfo::exists(m_journal_file)) return std::nullopt;
    QFile file(m_journal_file);
    QJsonParseError parse;
    if (!file.open(QIODevice::ReadOnly) || file.size() > 128 * 1024) {
        if (error) *error = QStringLiteral("安装任务记录无法读取，已保留原文件。");
        return std::nullopt;
    }
    const auto object = QJsonDocument::fromJson(file.readAll(), &parse).object();
    const auto text = [&](const char* key) { return object.value(QLatin1String(key)).toString().toStdString(); };
    const auto source = parse_install_source(text("source"));
    if (parse.error != QJsonParseError::NoError || object.value("schema").toInt() != 1 ||
        !source || text("instance_id").empty() || text("instance_directory").empty() ||
        text("data_space_root").empty() || text("entry_relative_path").empty()) {
        if (error) *error = QStringLiteral("安装任务记录无效，已保留原文件；请重新确认安装位置。");
        return std::nullopt;
    }
    InstallRequest r;
    r.source = *source;
    r.instance_id = text("instance_id");
    r.instance_directory = path_from_utf8(text("instance_directory"));
    r.data_space_root = path_from_utf8(text("data_space_root"));
    r.repository_url = text("repository_url");
    r.mirror_url = text("mirror_url");
    r.branch = text("branch");
    r.target_commit = text("target_commit");
    r.npm_registry = text("npm_registry");
    r.git_mirror_prefix = text("git_mirror_prefix");
    r.entry_relative_path = text("entry_relative_path");
    r.install_launcher = object.value("install_launcher").toBool();
    r.launcher_directory = path_from_utf8(text("launcher_directory"));
    r.launcher_repository_url = text("launcher_repository_url");
    return r;
}

bool InstallController::acknowledge_profile_saved(QString* error) {
    if (m_running) return false;
    if (m_journal_file.isEmpty() || !QFileInfo::exists(m_journal_file)) return true;
    if (QFile::remove(m_journal_file)) return true;
    if (error) *error = QStringLiteral("档案已保存，但安装任务记录未能清除；重开后请核对状态。");
    return false;
}

InstallController::~InstallController() {
    cancel();
    if (m_worker) {
        m_worker->wait();
        delete m_worker;
    }
    if (m_running && m_tasks) {
        TaskController::Outcome outcome;
        outcome.cancelled = true;
        m_tasks->finish_external(QStringLiteral("install:") + from_utf8(m_request.instance_id), outcome);
    }
}

bool InstallController::start(const InstallRequest& request) {
    if (m_running || !m_tasks || m_tasks->busy()) return false;
    const QString taskId = QStringLiteral("install:") + from_utf8(request.instance_id);
    if (!m_tasks->reserve_external(taskId)) return false;
    if (m_worker) {
        m_worker->wait();
        delete m_worker;
        m_worker = nullptr;
    }
    m_request = request;
    m_running = true;
    emit running_changed(true);
    const auto token = m_tasks->cancellation_token();
    const auto runner = m_run_step;
    const auto journal = m_journal_file;
    m_worker = QThread::create([this, request, runner, journal, token, taskId]() {
        TaskController tasks(nullptr, token);
        InstallController worker(&tasks);
        worker.m_request = request;
        worker.m_run_step = runner;
        worker.m_journal_file = journal;
        // All widgets and the shared task identity remain on the GUI thread.
        connect(&tasks, &TaskController::started, this,
                [this](const QString& id, const QString& title, int count) {
                    if (m_tasks->owns(id)) emit m_tasks->started(id, title, count);
                }, Qt::QueuedConnection);
        connect(&tasks, &TaskController::stage_changed, this,
                [this](const QString& id, const QString& stage, TaskStageState state, const QString& detail) {
                    if (m_tasks->owns(id)) emit m_tasks->stage_changed(id, stage, state, detail);
                }, Qt::QueuedConnection);
        connect(&tasks, &TaskController::progress_changed, this,
                [this](const QString& id, int percent, const QString& detail) {
                    if (m_tasks->owns(id)) emit m_tasks->progress_changed(id, percent, detail);
                }, Qt::QueuedConnection);
        connect(&worker, &InstallController::stage_detail, this,
                &InstallController::stage_detail, Qt::QueuedConnection);
        InstallOutcome result;
        connect(&worker, &InstallController::finished, &worker,
                [&result](const InstallOutcome& outcome) { result = outcome; }, Qt::DirectConnection);
        try {
            worker.execute();
        } catch (const std::exception& error) {
            result.error = QStringLiteral("安装执行异常：") + QString::fromUtf8(error.what());
        } catch (...) {
            result.error = QStringLiteral("安装执行发生未知异常，已保留恢复记录。");
        }
        QMetaObject::invokeMethod(this, [this, taskId, result]() {
            TaskController::Outcome taskResult;
            taskResult.ok = result.ok;
            taskResult.cancelled = result.cancelled;
            taskResult.error = result.error;
            taskResult.result_text = result.error;
            m_tasks->finish_external(taskId, taskResult);
            m_running = false;
            emit running_changed(false);
            emit finished(result);
        }, Qt::QueuedConnection);
    });
    m_worker->start();
    return true;
}

void InstallController::execute() {
    using RunnerFunction = CommandResult (*)(const InstallStep&, const std::function<bool()>&);
    const auto runner_function = m_run_step.target<RunnerFunction>();
    const bool real_process = runner_function && *runner_function == &run_install_step;
    InstallOutcome outcome;
    outcome.failed_stage = InstallStage::kDetectDirectory;

    const auto finish = [this](InstallOutcome& result) -> void {
        m_running = false;
        emit finished(result);
    };

    if (!save_pending(InstallStage::kDetectDirectory, &outcome.error)) {
        finish(outcome);
        return;
    }

    if (m_tasks->cancel_requested()) {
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
    InstallTools tools = locate_install_tools(m_request);
    InstallPlan plan =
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
    if (m_request.prepare_missing_tools) {
        outcome.failed_stage = InstallStage::kCheckTools;
        if (!save_pending(InstallStage::kCheckTools, &outcome.error)) { finish(outcome); return; }
        outcome.error = prepare_missing_components(m_request, &tools,
            [this]() { return m_tasks->cancel_requested(); },
            [this](const QString& detail) { emit stage_detail(QStringLiteral("check_tools"), detail); });
        if (!outcome.error.isEmpty()) {
            outcome.cancelled = m_tasks->cancel_requested();
            finish(outcome);
            return;
        }
        plan = plan_install(m_request, tools, existing_repository, dependencies_present);
    }
    for (const InstallBlocker& blocker : plan.blockers) {
        if (blocker.requirement == ToolRequirement::kRequired) {
            outcome.ok = false;
            outcome.failed_stage = stage_of_blocker(blocker.tool);
            outcome.error = from_utf8("安装无法开始：" + blocker.detail);
            finish(outcome);
            return;
        }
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

        if (!save_pending(current_stage, &result.error)) {
            result.ok = false;
            return result;
        }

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
                if (real_process && !fs::is_regular_file(m_request.instance_directory / "package.json", code)) {
                    result.ok = false;
                    result.error = QStringLiteral("酒馆目录缺少 package.json，请选择包含 server.js 和 package.json 的完整酒馆目录。");
                    return result;
                }
                if (plan_step.kind == InstallStepKind::kInternal) {
                    // Without npm the stage is not skipped silently: the
                    // instance can still be recorded, but it cannot run.
                    result.detail = QStringLiteral("未找到 npm，本次未准备依赖。");
                    return result;
                }
                // Plan again after checkout: a fresh clone may introduce a
                // lockfile, and an update may change the dependency set.
                InstallStep dependency_step = plan_step;
                dependency_step.arguments = dependency_arguments(has_package_lock(m_request.instance_directory));
                // Takeover preserves the installed tree, including user extensions.
                // Resolve the runtime entry without executing any dependency code.
                if (real_process && m_request.source == InstallSource::kExistingDirectory) {
                    if (dependencies_present && tools.node.ok()) {
                        InstallStep probe = plan_step;
                        probe.executable = tools.node.executable;
                        probe.arguments = {"-e", "require.resolve('./node_modules/express')"};
                        probe.timeout_ms = 10000;
                        const auto checked = m_run_step(probe, wait_for_cancel);
                        if (wait_for_cancel()) { result.cancelled = true; return result; }
                        if (checked.ok()) {
                            result.detail = QStringLiteral("已保留并核对现有运行依赖。");
                            return result;
                        }
                        result.ok = false;
                        result.error = QStringLiteral("现有依赖无法通过运行检查，已保留 node_modules。请在该酒馆目录修复运行依赖后重试。");
                        return result;
                    }
                    dependency_step.arguments = {"install", "--omit=dev", "--no-audit", "--no-fund"};
                }
                if (!real_process && m_request.source == InstallSource::kExistingDirectory && dependencies_present) {
                    dependency_step.arguments = {"ls", "--depth=0"};
                }
                const bool check_dependencies = dependency_step.arguments.front() == "ls";
#if defined(_WIN32)
                const auto npm_invocation = resolve_npm_invocation(tools.npm, tools.node, true);
                if (!npm_invocation.ok()) {
                    result.ok = false;
                    result.error = from_utf8(npm_invocation.error);
                    return result;
                }
                dependency_step.executable = npm_invocation.executable;
                dependency_step.arguments.insert(dependency_step.arguments.begin(),
                    npm_invocation.prefix_arguments.begin(), npm_invocation.prefix_arguments.end());
#endif
                CommandResult command = m_run_step(dependency_step, wait_for_cancel);
                if (!command.ok() && !wait_for_cancel() &&
                    check_dependencies) {
                    dependency_step.arguments = dependency_arguments(has_package_lock(m_request.instance_directory));
#if defined(_WIN32)
                    dependency_step.arguments.insert(dependency_step.arguments.begin(),
                        npm_invocation.prefix_arguments.begin(), npm_invocation.prefix_arguments.end());
#endif
                    command = m_run_step(dependency_step, wait_for_cancel);
                }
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
                    const WorkspaceState workspace = inspect_git_workspace(m_request, tools.git, wait_for_cancel);
                    if (wait_for_cancel()) { result.cancelled = true; return result; }
                    emit stage_detail(stage.id, from_utf8(summarize_workspace_state(workspace)));
                    if (!workspace.inspected || workspace.has_local_changes()) {
                        result.ok = false;
                        result.error = QStringLiteral("版本对齐已暂停，请先核对并保留本地修改和未跟踪内容。");
                        return result;
                    }
                }
                const CommandResult command = fetch_into_staging(plan_step, wait_for_cancel, m_run_step);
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
                if (!fs::is_regular_file(entry, code)) {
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
                        m_run_step(read_back, wait_for_cancel);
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
                auto launcher_directory = m_request.launcher_directory;
                if (launcher_directory.empty()) {
                    const auto detection = detect_tavern_directory(m_request.instance_directory);
                    if (detection.is_launcher_managed) launcher_directory = detection.launcher_directory;
                }
                if (!launcher_directory.empty()) {
                    const auto launcher_relative = relative_inside(
                        path_to_utf8(m_request.data_space_root),
                        path_to_utf8(launcher_directory));
                    if (launcher_directory.lexically_normal() == m_request.data_space_root.lexically_normal())
                        instance.launcher_relative_path = ".";
                    else if (launcher_relative) instance.launcher_relative_path = *launcher_relative;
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
}

void InstallController::cancel() {
    if (!m_running || !m_tasks) return;
    m_tasks->request_cancel(QStringLiteral("install:") + from_utf8(m_request.instance_id));
}

}  // namespace stsync::desktop
