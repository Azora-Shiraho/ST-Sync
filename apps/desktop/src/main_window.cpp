#include "main_window.hpp"
#include "runtime/verified_managed_candidate.hpp"

#include <QCloseEvent>
#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QScopedValueRollback>
#include <QSplitter>
#include <QStackedWidget>
#include "runtime/app_state_paths.hpp"
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>

#include "app/settings.hpp"
#include "app/native_connection_coordinator.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "onboarding/setup_dialog.hpp"
#include "widgets/modal_sheet.hpp"
#include "pages/native_connection_dialog.hpp"
#include "pages/legacy_receive_dialog.hpp"
#include "engine/transaction.hpp"
#include "runtime/deployment_controller.hpp"
#include "runtime/managed_process_probe.hpp"
#include "runtime/verification_policy.hpp"

namespace stsync::desktop {
namespace {

// The profile lives in the platform user data directory, next to the application
// settings. Only this window writes it.
QString default_profile_file() {
    const QString directory = app_state_directory(QStandardPaths::AppDataLocation);
    return QDir(directory).filePath(QStringLiteral("profile.json"));
}

QString default_run_store_directory() {
    const QString isolated = qEnvironmentVariable("STSYNC_RUN_STORE_DIR");
    if (!isolated.isEmpty()) {
        return isolated;
    }
    const QString directory = app_state_directory(QStandardPaths::AppDataLocation);
    return QDir(directory).filePath(QStringLiteral("run"));
}

// Keep status probes and launched instances on the same port as their selected
// data root. SillyTavern stores this as a top-level integer in config.yaml.
quint16 instance_port(const Profile& profile) {
    const TavernInstance* instance = profile.active_instance();
    if (instance == nullptr || profile.data_space_root.empty() ||
        instance->data_relative_path.empty() ||
        !is_safe_relative_path(instance->data_relative_path)) {
        return 8000;
    }
    const std::filesystem::path config_path = path_from_utf8(resolve_relative(
        resolve_relative(profile.data_space_root, instance->data_relative_path), "config.yaml"));
    std::ifstream config(config_path, std::ios::binary);
    std::string line;
    while (std::getline(config, line)) {
        const std::size_t key_start = line.find_first_not_of(" \t");
        if (key_start == std::string::npos || line.compare(key_start, 5, "port:") != 0) {
            continue;
        }
        std::string value = line.substr(key_start + 5);
        const std::size_t comment = value.find('#');
        if (comment != std::string::npos) value.erase(comment);
        const std::size_t value_start = value.find_first_not_of(" \t\r\n");
        if (value_start == std::string::npos) continue;
        value.erase(0, value_start);
        while (!value.empty() &&
               (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' ||
                value.back() == '\n')) {
            value.pop_back();
        }
        if (value.size() >= 2 &&
            ((value.front() == '\'' && value.back() == '\'') ||
             (value.front() == '"' && value.back() == '"'))) {
            value = value.substr(1, value.size() - 2);
        }
        unsigned int parsed = 0;
        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
        if (result.ec == std::errc{} && result.ptr == value.data() + value.size() && parsed > 0 &&
            parsed <= 65535) {
            return static_cast<quint16>(parsed);
        }
    }
    return 8000;
}

// Activation is deliberately read-only. Legacy recovery can write roots from a
// journal and has no application-wide writer lease. Do not run it while changing
// a profile: unfinished, unreadable or linked metadata requires explicit repair.
QString inspect_activation_root(const std::filesystem::path& root) {
    namespace fs = std::filesystem;
    std::error_code error;
    fs::path directory = root;
    for (const char* component : {".stsync", "transactions"}) {
        directory /= component;
        const auto status = fs::symlink_status(directory, error);
        if (error == std::errc::no_such_file_or_directory) return {};
        if (error || fs::is_symlink(status) || !fs::is_directory(status)) {
            return QStringLiteral("事务目录不可安全读取，未激活资料空间：%1。请保留记录和备份，核对权限或链接路径。")
                .arg(QString::fromStdString(path_to_utf8(directory)));
        }
    }
    fs::directory_iterator cursor(directory, error), end;
    if (error) return QStringLiteral("事务目录无法枚举，未激活资料空间。请检查目录权限。");
    std::size_t inspected = 0;
    std::uintmax_t total_bytes = 0;
    for (; cursor != end; cursor.increment(error)) {
        if (error) break;
        const auto path = cursor->path();
        if (path.extension() != ".jsonl") continue;
        const auto status = cursor->symlink_status(error);
        if (error || !fs::is_regular_file(status))
            return QStringLiteral("事务日志不是可安全读取的普通文件：%1。未激活资料空间。")
                .arg(QString::fromStdString(path_to_utf8(path)));
        const auto bytes = cursor->file_size(error);
        // Bound synchronous activation work; never truncate and then approve.
        if (error || ++inspected > 4096 || bytes > 16 * 1024 * 1024 ||
            (total_bytes += bytes) > 64 * 1024 * 1024)
            return QStringLiteral("事务记录无法在安全限额内完整核对，未激活资料空间。请保留记录并进行专项恢复核对。");
        const auto record = read_tx_journal(path);
        if (!record || record->header.task_id.empty() || record->corrupted ||
            record->truncated_tail_bytes || !record->finished)
            return QStringLiteral("上次同步记录异常（%1），暂未加载酒馆目录。请先保留备份并检查目录权限后重试。")
                .arg(QString::fromStdString(path_to_utf8(path.filename())));
    }
    if (error) return QStringLiteral("事务目录枚举中断，未激活资料空间。请保留记录并检查目录权限。");
    return {};
}

bool same_runner_binding(const Profile& left, const Profile& right) {
    const auto* a = left.active_instance();
    const auto* b = right.active_instance();
    if (!a || !b) return !a && !b && left.data_space_root == right.data_space_root;
    return left.data_space_root == right.data_space_root && a->instance_id == b->instance_id &&
        a->relative_path == b->relative_path && a->entry_relative_path == b->entry_relative_path &&
        a->data_relative_path == b->data_relative_path;
}

struct PreparedRunnerSpec {
    TavernLaunchSpec spec;
    QString failure;
    QString warning;
};

PreparedRunnerSpec prepare_runner_spec(const Profile& profile, const QString& nodeExecutable,
                                       quint16 port) {
    PreparedRunnerSpec result;
    const auto* instance = profile.active_instance();
    if (!instance || profile.data_space_root.empty()) {
        result.failure = QStringLiteral("档案没有活动实例或资料空间，无法准备运行。");
        return result;
    }
    // Use the exact runtime path contract before persistence, even when the
    // broader profile schema accepted a portable-looking path (for example ':').
    if (!is_safe_relative_path(instance->relative_path) ||
        !is_safe_relative_path(instance->entry_relative_path) ||
        (!instance->data_relative_path.empty() && !is_safe_relative_path(instance->data_relative_path))) {
        result.failure = QStringLiteral("活动实例的程序、入口或资料根路径无效，未保存或激活档案。");
        return result;
    }
    result.spec.instance_id = instance->instance_id;
    result.spec.instance_directory = path_from_utf8(resolve_relative(
        profile.data_space_root, instance->relative_path));
    result.spec.arguments = {instance->entry_relative_path};
    result.spec.entry_relative_path = instance->entry_relative_path;
    result.spec.port = port == 0 ? instance_port(profile) : port;
    if (!instance->data_relative_path.empty())
        result.spec.data_directory = path_from_utf8(resolve_relative(
            profile.data_space_root, instance->data_relative_path));

    ToolQuery query;
    query.kind = ToolKind::kNode;
    if (!nodeExecutable.isEmpty()) query.explicit_path = nodeExecutable.toStdString();
    const ToolInfo node = locate_tool(query);
    result.spec.executable = node.executable;
    // A missing runtime prevents launch, not managing or syncing this profile.
    // The structural spec still binds the new directory, never the previous one.
    if (!node.ok()) result.warning = QStringLiteral("未找到 Node.js，实例状态仍可核对，但无法启动。");
    return result;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent, const QString& profile_file) : QMainWindow(parent) {
    setWindowTitle(QStringLiteral("ST-Sync 电脑端"));
    const Theme& theme = Theme::instance();
    setMinimumSize(theme.scaled(940.0), theme.scaled(620.0));
    resize(theme.scaled(1200.0), theme.scaled(800.0));
    m_profileFile = profile_file.isEmpty() ? default_profile_file() : profile_file;
    m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(m_profileFile.toStdString()));
    m_taskController = new TaskController(this);
    m_runner = new TavernRunner(RunStore(path_from_utf8(default_run_store_directory().toStdString())),
                                this);
    m_installController = new InstallController(m_taskController, this);
    m_installController->set_journal_file(
        QDir(default_run_store_directory()).filePath(QStringLiteral("install-task.json")));
    // The sync controller runs the engine on its own worker thread and owns the
    // baseline of the current mapping; the window only creates it and forwards
    // what it reports.
    m_syncController = new SyncController(this);
    m_connections = new NativeConnectionCoordinator(*this, this);
    m_connections->setTaskController(m_taskController);
    m_connections->setBootstrapStoppedProvider(
        [this]() {
            const auto status = m_runner->status();
            return m_runner->spec() && !m_runner->lifecycle_busy() && !m_runner->start_pending() &&
                !m_runner->stop_pending() && !m_runner->maintenance() &&
                status.state == InstanceState::kStopped && !status.process_live && !status.service_reachable;
        },
        [this]() {
            const auto* active = m_profile.active_instance();
            return active != nullptr ? QString::fromStdString(active->display_name) : QString();
        },
        [this]() {
            const auto* active = m_profile.active_instance();
            if (active == nullptr || m_profile.data_space_root.empty() ||
                !is_safe_relative_path(active->relative_path)) {
                return std::filesystem::path{};
            }
            return path_from_utf8(resolve_relative(m_profile.data_space_root, active->relative_path));
        });
    buildUi();
    m_sync->setConnectionCoordinator(m_connections);
    m_connections->setPairedSyncPage(m_sync);
    connect(m_connections, &NativeConnectionCoordinator::bootstrapApprovalRequested, this,
            [this](const BootstrapApprovalRequest& req) {
                if (isMinimized()) {
                    showNormal();
                }
                raise();
                activateWindow();
                QApplication::alert(this, 0);

                QMessageBox box(this);
                box.setWindowTitle(QStringLiteral("发送酒馆数据到手机？"));
                box.setWindowFlag(Qt::WindowStaysOnTopHint, true);
                box.setIcon(QMessageBox::Question);
                box.setText(QStringLiteral("「%1」请求获取本机酒馆「%2」的全部数据。")
                                .arg(req.peerName.isEmpty() ? req.peerId : req.peerName,
                                     req.instanceName.isEmpty() ? QStringLiteral("默认酒馆") : req.instanceName));
                box.setInformativeText(
                    QStringLiteral("将包含聊天记录、角色卡与配置。请确认这是你自己的设备。"));
                auto* allowBtn = box.addButton(QStringLiteral("允许发送"), QMessageBox::AcceptRole);
                auto* rejectBtn = box.addButton(QStringLiteral("拒绝"), QMessageBox::RejectRole);
                box.setDefaultButton(allowBtn);
                connect(m_connections, &NativeConnectionCoordinator::bootstrapFinished, &box,
                        [&box, jobId = req.jobId](const QString& finishedJobId, bool, const QString&,
                                                  const QString&) {
                            if (finishedJobId == jobId && box.isVisible()) {
                                box.reject();
                            }
                        });
                QTimer::singleShot(0, &box, [&box] {
                    box.raise();
                    box.activateWindow();
                    QApplication::alert(&box, 0);
                });
                box.exec();
                if (box.clickedButton() == allowBtn) {
                    m_connections->approveBootstrap(req.requestId);
                } else {
                    Q_UNUSED(rejectBtn);
                    m_connections->rejectBootstrap(req.requestId);
                }
            });
    connect(m_connections, &NativeConnectionCoordinator::bootstrapStateChanged, this,
            [this](const BootstrapRunState& state) {
                if (state.jobId.isEmpty() || state.phase == QStringLiteral("idle")) return;
                const QString taskId = QStringLiteral("bootstrap:%1").arg(state.jobId);
                auto localizePhase = [](const QString& phase) -> QString {
                    if (phase == QStringLiteral("waiting_desktop_approval")) return QStringLiteral("等待电脑确认");
                    if (phase == QStringLiteral("capturing")) return QStringLiteral("正在扫描与打包酒馆资料");
                    if (phase == QStringLiteral("transferring")) return QStringLiteral("正在传输到手机");
                    if (phase == QStringLiteral("complete") || phase == QStringLiteral("completed"))
                        return QStringLiteral("初始化完成");
                    if (phase == QStringLiteral("cancelled")) return QStringLiteral("已取消");
                    if (phase == QStringLiteral("failed")) return QStringLiteral("初始化失败");
                    return phase;
                };
                const bool isNew = m_tasks->findEntry(taskId) == nullptr;
                TaskEntry entry;
                entry.id = taskId;
                entry.title = QStringLiteral("向手机初始化酒馆");
                entry.detail = state.message.isEmpty() ? localizePhase(state.phase) : state.message;
                entry.state = (state.phase == QStringLiteral("complete") || state.phase == QStringLiteral("completed"))
                                  ? TaskState::kSucceeded
                              : state.phase == QStringLiteral("cancelled") ? TaskState::kCancelled
                              : state.phase == QStringLiteral("failed")    ? TaskState::kFailed
                                                                           : TaskState::kRunning;
                entry.progress = state.progress >= 0 ? state.progress : (entry.state == TaskState::kRunning ? -1 : 0);
                if (isNew) {
                    entry.stages = {
                        {QStringLiteral("waiting_desktop_approval"), QStringLiteral("等待电脑确认"), TaskState::kQueued, {}},
                        {QStringLiteral("capturing"), QStringLiteral("扫描与打包酒馆资料"), TaskState::kQueued, {}},
                        {QStringLiteral("transferring"), QStringLiteral("传输资料到手机"), TaskState::kQueued, {}},
                        {QStringLiteral("complete"), QStringLiteral("完成校验"), TaskState::kQueued, {}},
                    };
                    m_tasks->addTask(entry);
                }
                m_tasks->updateTask(taskId, entry.state, entry.progress, entry.detail);

                if (state.phase == QStringLiteral("waiting_desktop_approval")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("waiting_desktop_approval"), {}, TaskState::kRunning, entry.detail);
                } else if (state.phase == QStringLiteral("capturing")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("waiting_desktop_approval"), {}, TaskState::kSucceeded);
                    m_tasks->updateTaskStage(taskId, QStringLiteral("capturing"), {}, TaskState::kRunning, entry.detail);
                } else if (state.phase == QStringLiteral("transferring")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("waiting_desktop_approval"), {}, TaskState::kSucceeded);
                    m_tasks->updateTaskStage(taskId, QStringLiteral("capturing"), {}, TaskState::kSucceeded);
                    m_tasks->updateTaskStage(taskId, QStringLiteral("transferring"), {}, TaskState::kRunning, entry.detail);
                } else if (state.phase == QStringLiteral("complete") || state.phase == QStringLiteral("completed")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("waiting_desktop_approval"), {}, TaskState::kSucceeded);
                    m_tasks->updateTaskStage(taskId, QStringLiteral("capturing"), {}, TaskState::kSucceeded);
                    m_tasks->updateTaskStage(taskId, QStringLiteral("transferring"), {}, TaskState::kSucceeded);
                    m_tasks->updateTaskStage(taskId, QStringLiteral("complete"), {}, TaskState::kSucceeded, entry.detail);
                } else if (state.phase == QStringLiteral("failed")) {
                    QString failedStep = QStringLiteral("扫描与打包酒馆资料");
                    if (const TaskEntry* cur = m_tasks->findEntry(taskId)) {
                        for (const TaskStageEntry& s : cur->stages) {
                            if (s.state == TaskState::kRunning) {
                                failedStep = s.title;
                                m_tasks->updateTaskStage(taskId, s.id, {}, TaskState::kFailed, entry.detail);
                                break;
                            }
                        }
                    }
                    m_tasks->setTaskError(taskId, failedStep, QStringLiteral("ST-E4100"), entry.detail);
                }
            });
    connect(m_connections, &NativeConnectionCoordinator::bootstrapFinished, this,
            [this](const QString& jobId, bool ok, const QString& errorCode, const QString& message) {
                const QString taskId = QStringLiteral("bootstrap:%1").arg(jobId);
                const TaskState st = ok ? TaskState::kSucceeded
                                        : (errorCode == QStringLiteral("cancelled") ? TaskState::kCancelled : TaskState::kFailed);
                const QString summary = ok ? QStringLiteral("已完成")
                                           : (st == TaskState::kCancelled ? QStringLiteral("已取消")
                                                                          : (message.isEmpty() ? QStringLiteral("初始化失败") : message));
                if (!ok && st == TaskState::kFailed) {
                    QString failedStep = QStringLiteral("扫描与打包酒馆资料");
                    if (const TaskEntry* cur = m_tasks->findEntry(taskId)) {
                        for (const TaskStageEntry& s : cur->stages) {
                            if (s.state == TaskState::kRunning || s.state == TaskState::kFailed) {
                                failedStep = s.title;
                                m_tasks->updateTaskStage(taskId, s.id, {}, TaskState::kFailed, message);
                                break;
                            }
                        }
                    }
                    const QString code = errorCode.isEmpty() || errorCode == QStringLiteral("capture_failed")
                                             ? QStringLiteral("ST-E4100")
                                             : errorCode;
                    m_tasks->setTaskError(taskId, failedStep, code, message);
                }
                m_tasks->updateTask(taskId, st, ok ? 100 : -1, summary, message);
                if (m_toasts != nullptr) {
                    const ToastTone tone = ok ? ToastTone::kSuccess
                                              : (errorCode == QStringLiteral("cancelled") ? ToastTone::kWarning
                                                                                          : ToastTone::kDanger);
                    m_toasts->notify(ok ? QStringLiteral("手机初始化完成") : QStringLiteral("手机初始化未完成"),
                                     message, tone);
                }
            });
    connect(m_connections, &NativeConnectionCoordinator::pairedSyncTaskUpdated, this,
            [this](const QString& taskId, const QString& phase, const QString& message,
                   bool finished, bool ok, bool cancelled) {
                if (taskId.isEmpty()) return;
                if (m_tasks->findEntry(taskId) == nullptr) {
                    TaskEntry entry;
                    entry.id = taskId;
                    entry.title = QStringLiteral("与手机双向同步");
                    entry.detail = message.isEmpty() ? QStringLiteral("正在准备同步…") : message;
                    entry.state = TaskState::kRunning;
                    entry.progress = -1;
                    entry.stages = {
                        {QStringLiteral("stopping"), QStringLiteral("停止双端酒馆"), TaskState::kQueued, {}, 0},
                        {QStringLiteral("checking"), QStringLiteral("扫描与比对变更"), TaskState::kQueued, {}, 0},
                        {QStringLiteral("applying"), QStringLiteral("同步与写入文件"), TaskState::kQueued, {}, 0},
                        {QStringLiteral("complete"), QStringLiteral("完成校验与保存基线"), TaskState::kQueued, {}, 0},
                    };
                    m_tasks->addTask(entry);
                }
                if (phase == QStringLiteral("stopping")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("stopping"), {}, TaskState::kRunning, message);
                    m_tasks->updateTask(taskId, TaskState::kRunning, -1, message);
                } else if (phase == QStringLiteral("checking")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("stopping"), {}, TaskState::kSucceeded, QStringLiteral("已停止"));
                    m_tasks->updateTaskStage(taskId, QStringLiteral("checking"), {}, TaskState::kRunning, message);
                    m_tasks->updateTask(taskId, TaskState::kRunning, -1, message);
                } else if (phase == QStringLiteral("conflicts")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("checking"), {}, TaskState::kSucceeded, QStringLiteral("发现需要确认的冲突"));
                    m_tasks->updateTask(taskId, TaskState::kRunning, 50, message.isEmpty() ? QStringLiteral("等待确认冲突处理方式") : message);
                } else if (phase == QStringLiteral("applying")) {
                    m_tasks->updateTaskStage(taskId, QStringLiteral("stopping"), {}, TaskState::kSucceeded, QStringLiteral("已停止"));
                    m_tasks->updateTaskStage(taskId, QStringLiteral("checking"), {}, TaskState::kSucceeded, QStringLiteral("比对完成"));
                    m_tasks->updateTaskStage(taskId, QStringLiteral("applying"), {}, TaskState::kRunning, message);
                    m_tasks->updateTask(taskId, TaskState::kRunning, -1, message.isEmpty() ? QStringLiteral("正在同步文件…") : message);
                } else if (finished) {
                    const TaskState st = ok ? TaskState::kSucceeded
                                            : (cancelled ? TaskState::kCancelled : TaskState::kFailed);
                    if (ok) {
                        m_tasks->updateTaskStage(taskId, QStringLiteral("stopping"), {}, TaskState::kSucceeded, {});
                        m_tasks->updateTaskStage(taskId, QStringLiteral("checking"), {}, TaskState::kSucceeded, {});
                        m_tasks->updateTaskStage(taskId, QStringLiteral("applying"), {}, TaskState::kSucceeded, {});
                        m_tasks->updateTaskStage(taskId, QStringLiteral("complete"), {}, TaskState::kSucceeded, message);
                    } else if (!cancelled) {
                        QString failedStep = QStringLiteral("扫描与比对变更");
                        if (const TaskEntry* cur = m_tasks->findEntry(taskId)) {
                            for (const TaskStageEntry& s : cur->stages) {
                                if (s.state == TaskState::kRunning || s.state == TaskState::kFailed) {
                                    failedStep = s.title;
                                    m_tasks->updateTaskStage(taskId, s.id, {}, TaskState::kFailed, message);
                                    break;
                                }
                            }
                        }
                        m_tasks->setTaskError(taskId, failedStep, QStringLiteral("ST-E4200"), message);
                    }
                    m_tasks->updateTask(taskId, st, ok ? 100 : -1, message, message);
                }
            });
    wireTaskController();
    wireInstallController();
    // Always start collapsed so the bottom task bar stays unobtrusive by default.
    m_tasks->setExpanded(false, false);
    reloadProfile();
    refreshOnboardingUi();
}

void MainWindow::wireTaskController() {
    // Task progress and cancellation reach the task area, so a page never keeps
    // its own copy of a running task state.
    connect(m_taskController, &TaskController::started, this,
            [this](const QString& id, const QString& title, int stage_count) {
                TaskEntry entry;
                entry.id = id;
                entry.title = title;
                entry.detail = QStringLiteral("共 %1 个阶段").arg(stage_count);
                entry.state = TaskState::kRunning;
                entry.progress = 0;
                m_tasks->addTask(entry);
            });
    connect(m_taskController, &TaskController::progress_changed, this,
            [this](const QString& id, int percent, const QString& detail) {
                m_tasks->updateTask(id, TaskState::kRunning, percent, detail);
            });
    connect(m_taskController, &TaskController::stage_changed, this,
            [this](const QString& id, const QString& stage_id, TaskStageState state, const QString& detail) {
                const TaskState mapped = state == TaskStageState::kSucceeded  ? TaskState::kSucceeded
                                         : state == TaskStageState::kFailed   ? TaskState::kFailed
                                         : state == TaskStageState::kCancelled ? TaskState::kCancelled
                                                                               : TaskState::kRunning;
                auto stageLabel = [](const QString& key) -> QString {
                    if (key == QStringLiteral("detect_directory")) return QStringLiteral("检测目录与权限");
                    if (key == QStringLiteral("check_tools")) return QStringLiteral("核对运行组件");
                    if (key == QStringLiteral("fetch_launcher")) return QStringLiteral("更新 ST-Launcher");
                    if (key == QStringLiteral("fetch_source")) return QStringLiteral("获取程序源码");
                    if (key == QStringLiteral("checkout_version")) return QStringLiteral("对齐版本");
                    if (key == QStringLiteral("prepare_dependencies")) return QStringLiteral("安装依赖");
                    if (key == QStringLiteral("validate")) return QStringLiteral("校验酒馆");
                    if (key == QStringLiteral("record_profile")) return QStringLiteral("保存配置");
                    return key;
                };
                const QString title = stageLabel(stage_id);
                m_tasks->updateTaskStage(id, stage_id, title, mapped, detail);
                if (state == TaskStageState::kFailed || state == TaskStageState::kCancelled) {
                    if (state == TaskStageState::kFailed) {
                        m_tasks->setTaskError(id, title, QString(), detail);
                    }
                    m_tasks->updateTask(id, mapped, -1, detail);
                } else {
                    m_tasks->updateTask(id, TaskState::kRunning, -1, detail.isEmpty() ? title : detail);
                }
            });
    connect(m_taskController, &TaskController::finished, this,
            [this](const QString& id, const TaskController::Outcome& outcome) {
                const TaskState state = outcome.cancelled ? TaskState::kCancelled
                                        : outcome.ok      ? TaskState::kSucceeded
                                                          : TaskState::kFailed;
                m_tasks->updateTask(id, state, state == TaskState::kSucceeded ? 100 : -1,
                                    outcome.ok ? QStringLiteral("已完成")
                                               : QStringLiteral("未完成"),
                                    outcome.result_text.isEmpty() ? outcome.error
                                                                  : outcome.result_text);
                if (m_toasts != nullptr) {
                    const ToastTone tone = outcome.cancelled ? ToastTone::kWarning
                                           : outcome.ok      ? ToastTone::kSuccess
                                                             : ToastTone::kDanger;
                    const QString detail = outcome.result_text.isEmpty() ? outcome.error
                                                                         : outcome.result_text;
                    m_toasts->notify(outcome.cancelled ? QStringLiteral("任务已取消")
                                     : outcome.ok      ? QStringLiteral("任务已完成")
                                                       : QStringLiteral("任务未完成"),
                                     detail, tone);
                }
            });
    connect(m_tasks, &TaskCenter::cancelRequested, this, [this](const QString& id) {
        if (id.startsWith(QStringLiteral("bootstrap:"))) {
            if (m_connections != nullptr) {
                m_connections->cancelBootstrap(id.mid(QStringLiteral("bootstrap:").size()));
            }
            return;
        }
        if (m_taskController->owns(id)) {
            m_taskController->request_cancel(id);
            return;
        }
        // A preview task and any leftover timer keep the previous behaviour.
        for (QTimer* timer : m_taskTimers) {
            if (timer->objectName() == id) {
                timer->stop();
            }
        }
    });
}

void MainWindow::wireInstallController() {
    // Only the task area and window close remain actionable during installation.
    // Previously the blocked event loop accidentally prevented these concurrent
    // writes; making work asynchronous must not expose profile/run/sync races.
    connect(m_installController, &InstallController::running_changed, this, [this](bool running) {
        m_stack->setEnabled(!running);
        m_sidebar->setEnabled(!running);
        m_toolbar->setEnabled(!running);
    });
}

void MainWindow::setProfileFile(const QString& path) {
    if (path.isEmpty() || path == m_profileFile) return;
    if (m_profileActivationInProgress || m_shutdownInProgress) {
        m_settings->setProfileSaveError(QStringLiteral("档案提交或退出进行中，未更换档案文件。"));
        return;
    }
    ProfileStore candidateStore(path_from_utf8(path.toStdString()));
    StoreResult error;
    const auto loaded = candidateStore.load(&error);
    if (!loaded) {
        // Verification and first-run callers may select a new destination before
        // a profile exists. Never redirect an already active profile on failure.
        if (m_profile.data_space_root.empty() && error.error == StoreErrorKind::kMissing) {
            m_profileFile = path;
            m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(path.toStdString()));
        }
        m_settings->setProfileSaveError(QString::fromStdString(error.message));
        return;
    }
    if (activateProfile(loaded->profile, false, path) && !loaded->issues.empty())
        m_settings->setProfileSaveError(QString::fromStdString(loaded->issues.front()));
}

QString MainWindow::profileFile() const {
    return m_profileFile;
}

bool MainWindow::reloadProfile() {
    if (!m_profileStore) return false;
    StoreResult error;
    const auto loaded = m_profileStore->load(&error);
    if (!loaded) {
        m_profileLoadError = QString::fromStdString(error.message);
        m_settings->setProfileSaveError(m_profileLoadError);
        refreshProfileFooter();
        return false;
    }
    const bool activated = activateProfile(loaded->profile, false);
    if (activated && !loaded->issues.empty()) {
        m_profileLoadError = QString::fromStdString(loaded->issues.front());
        m_settings->setProfileSaveError(m_profileLoadError);
    }
    return activated;
}

void MainWindow::publishRecoveryNotes(const QStringList& notes) {
    if (m_sync) m_sync->setRecoveryNotes(notes);
    if (!m_logs || notes.isEmpty()) return;
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    QStringList lines;
    for (const auto& note : notes)
        lines.append(QStringLiteral("[%1] [同步] %2").arg(stamp, note.trimmed()));
    m_logs->appendLines(lines, true);
}

QStringList MainWindow::recoverSyncTransactions() {
    QStringList notes;
    if (m_profileActivationInProgress || m_shutdownInProgress || !m_syncController ||
        m_syncController->busy() || m_installController->running() || m_taskController->busy()) {
        notes.append(QStringLiteral("操作尚未排空，未检查或修改事务记录。"));
    } else if (m_profile.data_space_root.empty()) {
        notes.append(QStringLiteral("资料空间未设置，未执行事务恢复。"));
    } else {
        const QString problem = inspect_activation_root(path_from_utf8(m_profile.data_space_root));
        notes.append(problem.isEmpty()
            ? QStringLiteral("未发现未完成的事务日志，无需恢复。") : problem);
    }
    publishRecoveryNotes(notes);
    return notes;
}

bool MainWindow::saveProfile(const Profile& profile) {
    return activateProfile(profile, true);
}

bool MainWindow::activateProfile(const Profile& requested, bool save, const QString& profileFile) {
    const auto refuse = [this](const QString& reason) {
        m_settings->setProfileSaveError(reason);
        if (m_profile.data_space_root.empty()) {
            m_profileLoadError = reason;
            refreshProfileFooter();
        }
        return false;
    };
    if (m_profileActivationInProgress || m_shutdownInProgress ||
        (m_connections && m_connections->shuttingDown()))
        return refuse(QStringLiteral("档案提交或退出进行中，未应用档案更改。"));
    QScopedValueRollback<bool> activation(m_profileActivationInProgress, true);
    const ProfileReport report = validate_profile(requested);
    if (!report.ok()) {
        QStringList reasons;
        for (const auto& issue : report.blocking) reasons.append(QString::fromStdString(issue.detail));
        for (const auto& issue : report.mapping_blocking)
            reasons.append(QString::fromStdString(issue.detail.empty() ? issue.path : issue.detail));
        return refuse(reasons.join(QLatin1Char('\n')));
    }
    if (!m_profileStore || !m_syncController)
        return refuse(QStringLiteral("档案存储或同步控制器不可用，尚未写入任何内容。"));
    if (m_syncController->busy() || m_installController->running() || m_taskController->busy())
        return refuse(QStringLiteral("同步、安装或后台任务尚未结束，未应用档案更改。请等待或取消后重试。"));
    if (m_connections && m_connections->activeReceiveGeneration())
        return refuse(QStringLiteral("首次接收仍占用连接，未应用档案更改。请完成或取消接收后重试。"));
    for (const auto* connection : findChildren<NativeConnectionDialog*>()) {
        if (connection->operationBusy() || connection->receiveLeaseGeneration())
            return refuse(QStringLiteral("连接、接收或资料部署尚未结束，未应用档案更改。"));
    }
    for (const auto* receive : findChildren<LegacyReceiveDialog*>()) {
        if (receive->busy()) return refuse(QStringLiteral("兼容接收尚未结束，未应用档案更改。"));
    }

    Profile candidate = requested;
    std::error_code error;
    const auto root = std::filesystem::canonical(path_from_utf8(candidate.data_space_root), error);
    if (error || !std::filesystem::is_directory(root, error) || error)
        return refuse(QStringLiteral("资料空间不存在或不可访问，未应用档案更改。"));
    candidate.data_space_root = path_to_utf8(root);
    const QString dataSpace = QString::fromStdString(candidate.data_space_root);
    const bool runnerChanged = !same_runner_binding(m_profile, candidate);
    if (runnerChanged && !m_runner->can_reconfigure())
        return refuse(QStringLiteral("原实例仍在运行、维护或持有未排空的进程，请安全停止后再更换资料空间或实例。"));
    const RunStore runs(path_from_utf8(default_run_store_directory().toStdString()));
    const auto sameInstanceBinding = [&](const TavernInstance& old, const TavernInstance* next) {
        return next && m_profile.data_space_root == candidate.data_space_root &&
            old.relative_path == next->relative_path && old.entry_relative_path == next->entry_relative_path &&
            old.data_relative_path == next->data_relative_path;
    };
    for (const auto& instance : m_profile.instances) {
        if (sameInstanceBinding(instance, candidate.find_instance(instance.instance_id))) continue;
        std::string detail;
        const auto stored = runs.load(instance.instance_id, &detail);
        if (!detail.empty() || (stored.intent_present && stored.intent.wants_running()) ||
            (stored.record && probe_managed_process(stored.record->process) != ManagedProcessState::ProvenGone))
            return refuse(QStringLiteral("档案中的关联实例尚未安全停止或运行记录无法核对，未改变其目录绑定。"));
    }
    for (const auto& instance : candidate.instances) {
        const auto* old = m_profile.find_instance(instance.instance_id);
        if (old && sameInstanceBinding(*old, &instance)) continue;
        std::string detail;
        const auto stored = runs.load(instance.instance_id, &detail);
        if (!detail.empty()) return refuse(QStringLiteral("候选实例运行记录无法核对，未应用档案更改。"));
        const auto processState = stored.record ? probe_managed_process(stored.record->process)
                                               : ManagedProcessState::ProvenGone;
        if (stored.record && processState == ManagedProcessState::Unknown)
            return refuse(QStringLiteral("原酒馆似乎仍在运行，暂未切换配置。请先停止原酒馆后重试。"));
        const bool mayRun = (stored.intent_present && stored.intent.wants_running()) ||
            processState == ManagedProcessState::MatchingLive;
        if (!mayRun) continue;
        // A failed/interrupted launch may persist intent before it records a
        // process. Loading the existing startup profile must remain possible;
        // there is no process identity here to transplant to a new directory.
        // This exception never authorizes a save or a change of profile file.
        if (!stored.record && !save && profileFile.isEmpty() && m_profile.data_space_root.empty())
            continue;
        std::error_code recordError;
        const auto expected = std::filesystem::weakly_canonical(
            root / path_from_utf8(instance.relative_path), recordError);
        if (recordError || !stored.record || stored.record->entry_relative_path != instance.entry_relative_path)
            return refuse(QStringLiteral("检测到原酒馆运行记录异常，暂未切换配置。请先确认原酒馆已停止。"));
        const auto recorded = std::filesystem::weakly_canonical(
            path_from_utf8(stored.record->working_directory), recordError);
        if (recordError || recorded != expected)
            return refuse(QStringLiteral("候选实例的运行回执属于其他目录，未激活档案。请先安全停止原实例。"));
        if (!stored.record->data_directory.has_value()) {
            if (processState != ManagedProcessState::ProvenGone)
                return refuse(QStringLiteral("旧运行回执缺少资料目录身份，不能安全接管。请先在原配置中安全停止实例，再重试载入；不要删除回执绕过检查。"));
        } else {
            const auto& recordedData = *stored.record->data_directory;
            if (recordedData.empty() != instance.data_relative_path.empty())
                return refuse(QStringLiteral("运行回执与候选资料目录不一致，未激活档案。"));
            if (!recordedData.empty()) {
                const auto expectedData = std::filesystem::weakly_canonical(
                    root / path_from_utf8(instance.data_relative_path), recordError);
                if (recordError) return refuse(QStringLiteral("候选资料目录无法核对，未激活档案。"));
                const auto actualData = std::filesystem::weakly_canonical(path_from_utf8(recordedData), recordError);
                if (recordError || actualData != expectedData)
                    return refuse(QStringLiteral("运行回执与候选资料目录不一致，未激活档案。"));
            }
        }
    }

    const bool checkedNewRoot = runnerChanged || dataSpace != m_checkedDataSpace ||
        m_syncController->data_space() != dataSpace;
    if (checkedNewRoot) {
        const QString problem = inspect_activation_root(root);
        if (!problem.isEmpty()) {
            const auto detail = QStringLiteral("候选资料空间 %1：%2").arg(dataSpace, problem);
            publishRecoveryNotes({detail});
            return refuse(detail);
        }
    }
    std::optional<TavernLaunchSpec> preparedRunner;
    if (runnerChanged) {
        auto prepared = prepare_runner_spec(candidate, QString(), instance_port(candidate));
        if (!prepared.failure.isEmpty()) return refuse(prepared.failure);
        preparedRunner = std::move(prepared.spec);
    }
    // No event loop or outward signal runs between the idle check, persistence
    // and binding. Busy(false) is published only after SyncController commits
    // and releases the old job; reentrant window saves remain fenced above.
    if (save) {
        const auto result = m_profileStore->save(candidate);
        if (!result.ok) return refuse(QString::fromStdString(result.message));
    }
    if (!m_syncController->set_data_space(dataSpace))
        return refuse(QStringLiteral("同步控制器仍在提交任务，档案未激活。请等待后重新载入档案。"));
    m_profile = candidate;
    if (!profileFile.isEmpty()) {
        m_profileFile = profileFile;
        m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(profileFile.toStdString()));
    }
    m_checkedDataSpace = dataSpace;
    m_profileLoadError.clear();
    // Preparation cannot fail here: all runtime path checks and tool discovery
    // completed against the candidate before any durable or visible commit.
    if (preparedRunner) m_runner->set_spec(*preparedRunner, true);
    applyProfileToPages();
    if (checkedNewRoot) m_sync->setRecoveryNotes({QStringLiteral("当前资料空间未发现未完成事务，无需恢复。")});
    m_settings->setProfileSaveError(QString());
    refreshProfileFooter();
    return true;
}

void MainWindow::applyProfileToPages() {
    m_tavern->setProfile(m_profile);
    m_install->setProfile(m_profile);
    m_settings->setProfile(m_profile);
    m_sync->setProfile(m_profile);
    refreshOnboardingUi();
}

QString MainWindow::prepareRunnerForActiveInstance(const QString& node_executable, quint16 port, bool managed) {
    if (m_runner->lifecycle_busy() || m_runner->maintenance())
        return QStringLiteral("实例操作或维护进行中，请完成后再更换配置。");
    if(m_runner->status().process_live)
        return managed ? QStringLiteral("请先自行保存并停止当前实例；不会为切换模式自动停止服务。") : QString();
    auto prepared = prepare_runner_spec(m_profile, node_executable, port);
    if (!prepared.failure.isEmpty()) return prepared.failure;
    if(managed) {
#ifndef _WIN32
        return QStringLiteral("受管候选私有 IPC 当前仅支持 Windows。");
#else
        if(m_runner->status().process_live)
            return QStringLiteral("请先自行保存并停止当前实例；不会为切换模式自动停止服务。");
        const auto* instance=m_profile.active_instance();
        const auto root=QFileInfo(QString::fromStdString(resolve_relative(m_profile.data_space_root,instance->relative_path))).canonicalFilePath();
        const auto dataDir=QFileInfo(QString::fromStdString(resolve_relative(m_profile.data_space_root,instance->data_relative_path))).canonicalFilePath();
        if(instance->data_relative_path.empty()||dataDir.isEmpty()||dataDir.compare(root+"/data",Qt::CaseInsensitive)!=0)
            return QStringLiteral("受管完整捕获要求明确的实例内资料目录，外置资料未迁移。");
        prepared.spec.candidate_profile_id=m_profile.profile_id;
        if(prepared.spec.candidate_profile_id.empty())
            return QStringLiteral("受管候选缺少当前档案身份。");
        prepared.spec.private_windows_channel=true;
#if defined(STSYNC_ISOLATED_CONTINUITY_CANDIDATE)
        // Local startup output is limited to explicitly isolated candidate runs.
        if(qEnvironmentVariableIsSet("STSYNC_APP_STATE_DIR")) {
            const auto stateRoot=app_state_directory(QStandardPaths::AppLocalDataLocation);
            if(!QDir().mkpath(stateRoot))
                return QStringLiteral("无法准备隔离启动记录目录，未启动。");
            prepared.spec.log_file=path_from_utf8(QDir(stateRoot).filePath(
                QStringLiteral("tavern-startup.log")).toStdString());
        }
#endif
        prepared.spec.arguments={"server.js","--port",std::to_string(prepared.spec.port),"--listen","false",
            "--enableIPv6","false","--browserLaunchEnabled","false","--disableCsrf","false"};
        prepared.spec.environment={{"STSYNC_OFFLINE_SCOPED_DRAIN","1"},{"STSYNC_OFFLINE_SCOPED_COMMAND","1"},
            {"STSYNC_OFFLINE_PRIVATE_PARENT","1"},{"STSYNC_OFFLINE_CONTROL_TRANSPORT",""},
            {"STSYNC_OFFLINE_CONTROL_ORIGIN","http://127.0.0.1:"+std::to_string(prepared.spec.port)},
            {"NODE_OPTIONS",""},{"NODE_PATH",""}};
#endif
    }
    if (m_runner->busy()) {
        // A read-only background refresh is running. If the active launch spec is
        // unchanged, let request_start() queue immediately behind the refresh.
        const auto current = m_runner->spec();
        const bool sameSpec = current.has_value() &&
            current->instance_id == prepared.spec.instance_id &&
            current->instance_directory == prepared.spec.instance_directory &&
            current->executable == prepared.spec.executable &&
            current->arguments == prepared.spec.arguments &&
            current->environment == prepared.spec.environment &&
            current->port == prepared.spec.port &&
            current->entry_relative_path == prepared.spec.entry_relative_path &&
            current->data_directory == prepared.spec.data_directory &&
            current->log_file == prepared.spec.log_file &&
            current->private_windows_channel == prepared.spec.private_windows_channel &&
            current->candidate_profile_id == prepared.spec.candidate_profile_id;
        if (!sameSpec) {
            return QStringLiteral("正在刷新酒馆状态，请稍候再试。");
        }
        return prepared.warning;
    }
    m_runner->set_spec(prepared.spec, true);
    return prepared.warning;
}

ReconciledRun MainWindow::recoverRunIntent() {
    return m_runner->recover();
}

void MainWindow::buildUi() {
    const Theme& theme = Theme::instance();

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setHandleWidth(1);

    m_sidebar = new SidebarNav(m_splitter);
    m_sidebar->addItem(Icon::kTavern, QStringLiteral("主页"));
    m_sidebar->addItem(Icon::kSync, QStringLiteral("同步"));
    m_sidebar->addItem(Icon::kInstall, QStringLiteral("管理"));
    m_sidebar->addItem(Icon::kNavigationSettings, QStringLiteral("设置"));
    connect(m_sidebar, &SidebarNav::currentChanged, this, [this](int index) {
        const int targetPage = index == 0 ? 0 : (index == 1 ? 2 : (index == 2 ? 1 : 3));
        if (targetPage == m_stack->currentIndex()) {
            return;
        }
        switchToPage(targetPage, true);
    });
    auto updateLastSyncFooter = [this] {
        qint64 epoch = AppSettings::instance().lastSyncEpochSecs();
        // Also scan real persisted sync baselines on disk so previous syncs are reflected immediately.
        const QDir wholeRoot(QDir(app_state_directory(QStandardPaths::AppLocalDataLocation))
                                 .filePath(QStringLiteral("native/whole-sync")));
        if (wholeRoot.exists()) {
            const QFileInfoList mappings = wholeRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
            for (const QFileInfo& mappingDir : mappings) {
                const QDir baselinesDir(QDir(mappingDir.absoluteFilePath())
                                            .filePath(QStringLiteral(".stsync/baselines")));
                if (!baselinesDir.exists()) continue;
                const QFileInfoList files = baselinesDir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
                for (const QFileInfo& f : files) {
                    epoch = qMax(epoch, f.lastModified().toSecsSinceEpoch());
                }
            }
        }
        if (epoch <= 0) {
            m_sidebar->setLastSyncText(QStringLiteral("尚未同步"));
            return;
        }
        const QDateTime dt = QDateTime::fromSecsSinceEpoch(epoch);
        const QDate today = QDate::currentDate();
        QString label;
        if (dt.date() == today) {
            label = QStringLiteral("上次同步：今天 %1").arg(dt.toString(QStringLiteral("HH:mm")));
        } else if (dt.date() == today.addDays(-1)) {
            label = QStringLiteral("上次同步：昨天 %1").arg(dt.toString(QStringLiteral("HH:mm")));
        } else {
            label = QStringLiteral("上次同步：%1").arg(dt.toString(QStringLiteral("MM-dd HH:mm")));
        }
        m_sidebar->setLastSyncText(label);
    };
    connect(m_sidebar, &SidebarNav::lastSyncClicked, this, updateLastSyncFooter);
    connect(&AppSettings::instance(), &AppSettings::changed, this, updateLastSyncFooter);
    updateLastSyncFooter();
    m_splitter->addWidget(m_sidebar);

    auto* rightColumn = new QWidget(m_splitter);
    auto* rightLayout = new QVBoxLayout(rightColumn);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);

    m_toolbar = new ContextToolbar(rightColumn);
    connect(m_toolbar, &ContextToolbar::demoDataRequested, this, [this] {
        loadDemoData(true);
        showPageByKey(QStringLiteral("sync"));
        m_sync->showDirectoryComparison();
    });
    connect(m_toolbar, &ContextToolbar::demoDataCleared, this, [this] { loadDemoData(false); });
    connect(m_toolbar, &ContextToolbar::themeQuickSwitchRequested, this, &MainWindow::cycleTheme);
    connect(m_toolbar, &ContextToolbar::tasksToggleRequested, this,
            [this] { m_tasks->toggleExpanded(); });
    connect(m_toolbar, &ContextToolbar::onboardingRequested, this, &MainWindow::openSetupDialog);
    rightLayout->addWidget(m_toolbar);

    m_stack = new QStackedWidget(rightColumn);
    // The pages scroll internally, so the stack never forces the toolbar or the
    // task area below their own heights: without this the column is shorter than
    // its minimum and Qt squeezes the task bar, which clipped its captions.
    m_stack->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    m_tavern = new TavernPage(m_stack);
    m_install = new InstallPage(m_stack);
    m_sync = new SyncPage(m_stack);
    connect(m_sync, &SyncPage::nativeConnectionChanged, this, &MainWindow::refreshConnectionStatus);
    m_settings = new SettingsPage(m_stack, m_profileFile);
    connect(m_settings, &SettingsPage::logsRequested, this,
            [this] { showPageByKey(QStringLiteral("logs")); });
    m_logs = new LogsPage(m_stack);
    connect(m_logs, &LogsPage::backToSettingsRequested, this,
            [this] { showPageByKey(QStringLiteral("settings")); });
    registerPage(m_tavern);
    registerPage(m_install);
    registerPage(m_sync);
    registerPage(m_settings);
    registerPage(m_logs);
    rightLayout->addWidget(m_stack, 1);

    m_tasks = new TaskCenter(rightColumn);
    connect(m_tasks, &TaskCenter::cancelRequested, this, [this](const QString& id) {
        for (QTimer* timer : m_taskTimers) {
            if (timer->objectName() == id) {
                timer->stop();
            }
        }
        m_tasks->updateTask(id, TaskState::kCancelled, 0,
                            QStringLiteral("已取消"),
                            QStringLiteral("任务 %1 已取消。").arg(id));
    });
    // Float TaskCenter as a bottom overlay over rightColumn so expanding/collapsing
    // never relayouts the page stack or scroll areas above it.
    m_tasks->hide();

    m_splitter->addWidget(rightColumn);
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setSizes({theme.sidebarWidth(), theme.scaled(1000.0)});
    setCentralWidget(m_splitter);

    m_toasts = new ToastHost(this);
    m_toasts->setBottomAnchor(m_tasks);

    m_pageFade = new SpringAnimator(this);
    m_pageFade->setObjectName(QStringLiteral("desktopPageFade"));
    connect(m_pageFade, &SpringAnimator::valueChanged, this, [this](double value) {
        if (m_pageEffect != nullptr) {
            m_pageEffect->setOpacity(std::clamp(value, 0.0, 1.0));
        }
    });
    connect(m_pageFade, &SpringAnimator::finished, this, [this] {
        if (m_pageEffect != nullptr && m_pageEffect->opacity() > 0.99) {
            m_pageEffect = nullptr;
            // The large page subtree always paints plainly; only chrome fades.
            m_toolbar->titleSurface()->setGraphicsEffect(nullptr);
        }
    });

    // Keyboard navigation: Ctrl+1..4 match the visual sidebar order (主页·同步·管理·设置).
    constexpr int kShortcutPageMap[4] = {0, 2, 1, 3};
    for (int i = 0; i < 4; ++i) {
        const int targetPage = kShortcutPageMap[i];
        auto* shortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(i + 1)), this);
        connect(shortcut, &QShortcut::activated, this, [this, targetPage] {
            switchToPage(targetPage, true);
            m_sidebar->setFocus(Qt::ShortcutFocusReason);
        });
    }
    auto* tasksShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+T")), this);
    connect(tasksShortcut, &QShortcut::activated, this, [this] { m_tasks->toggleExpanded(); });
    // Ctrl+R reaches the primary action of the current page, which is 扫描差异
    // on the sync page.
    auto* refreshShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+R")), this);
    connect(refreshShortcut, &QShortcut::activated, this, &MainWindow::activatePrimaryAction);
    auto* themeShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+D")), this);
    connect(themeShortcut, &QShortcut::activated, this, &MainWindow::cycleTheme);
    auto* searchShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+K")), this);
    connect(searchShortcut, &QShortcut::activated, this, [this] {
        if (QWidget* page = m_stack->currentWidget()) {
            if (auto* edit = page->findChild<QLineEdit*>()) {
                edit->setFocus(Qt::ShortcutFocusReason);
                edit->selectAll();
            }
        }
    });
    auto* settingsShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+,")), this);
    connect(settingsShortcut, &QShortcut::activated, this,
            [this] { showPageByKey(QStringLiteral("settings")); });

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this,
            &MainWindow::refreshProfileFooter);
    connect(&AppSettings::instance(), &AppSettings::changed, this,
            &MainWindow::refreshConnectionStatus);
    connect(&AppSettings::instance(), &AppSettings::changed, this,
            &MainWindow::refreshOnboardingUi);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        const Theme& current = Theme::instance();
        m_splitter->setHandleWidth(current.scaled(3.0));
        m_splitter->setSizes({current.sidebarWidth(),
                              qMax(current.scaled(400.0), width() - current.sidebarWidth())});
        refreshProfileFooter();
        refreshConnectionStatus();
    });

    switchToPage(0, false);
    refreshProfileFooter();
    refreshConnectionStatus();
}

void MainWindow::registerPage(Page* page) {
    m_pages.append(page);
    m_stack->addWidget(page);
    connect(page, &Page::setupRequested, this, [this] {
        if (!onboardingReady()) {
            showPageByKey(QStringLiteral("tavern"));
            openOnboardingIfNeeded();
        } else {
            openSetupDialog();
        }
    });
    if (auto* tavern = qobject_cast<TavernPage*>(page)) {
        // The page reads the runner state; the task entry is reported by the task
        // controller, so the old preview hook is kept only for the demo path.
        tavern->setRunner(m_runner);
        tavern->setLaunchPreparer([this](bool managed) {
            return prepareRunnerForActiveInstance(QString(),instance_port(m_profile),managed);
        });
        connect(tavern, &TavernPage::openServiceRequested, this, [](const QString& url) {
            if (!verification::network_allowed()) return;
            QDesktopServices::openUrl(QUrl(url));
        });
        connect(tavern, &TavernPage::updateRequested, this, [this] {
            if (m_install != nullptr) {
                m_install->beginUpdateExisting();
            }
            showPageByKey(QStringLiteral("install"));
        });
        connect(tavern, &TavernPage::setupBranchRequested, this,
                &MainWindow::openSetupDialogForBranch);
    } else if (auto* install = qobject_cast<InstallPage*>(page)) {
        install->setControllers(m_taskController, m_installController);
        install->setRunner(m_runner);
        connect(install, &InstallPage::setupContextChanged, this, [this, install] {
            if (pageAt(currentPageIndex()) == install) applyPageContext(currentPageIndex());
        });
        connect(install, &InstallPage::profileSaveRequested, this,
                [this, install](const Profile& profile) {
                    const bool stored = saveProfile(profile);
                    install->confirmFirstInstallProfileStored(
                        stored, stored ? QString() : m_settings->profileSaveError());
                });
        connect(install, &InstallPage::networkSettingsRequested, this, [this] {
            showPageByKey(QStringLiteral("settings"));
            if (m_settings != nullptr) {
                m_settings->openCategory(QStringLiteral("network"));
            }
        });
        connect(install, &InstallPage::replaceTavernRequested, this, [this] {
            openSetupDialogForBranch(-2);
        });
    } else if (auto* settings = qobject_cast<SettingsPage*>(page)) {
        connect(settings, &SettingsPage::profileSaveRequested, this,
                [this](const Profile& profile) {
                    if (saveProfile(profile)) m_install->confirmFirstInstallProfileStored(true);
                });
        connect(settings, &SettingsPage::reconfigureTavernRequested, this, [this] {
            if (m_install != nullptr) {
                m_install->beginReconfigure();
            }
            showPageByKey(QStringLiteral("install"));
        });
        connect(settings, &SettingsPage::importArchiveRequested, this, [this] {
            if (m_install != nullptr) {
                m_install->beginArchiveInstall();
            }
            showPageByKey(QStringLiteral("install"));
        });
    } else if (auto* sync = qobject_cast<SyncPage*>(page)) {
        sync->setController(m_syncController);
        sync->setDeploymentRunner(m_runner);
        connect(sync, &SyncPage::taskRequested, this, &MainWindow::enqueuePreviewTask);
    }
}

int MainWindow::pageCount() const {
    return m_pages.size();
}

Page* MainWindow::pageAt(int index) const {
    return index >= 0 && index < m_pages.size() ? m_pages.at(index) : nullptr;
}

int MainWindow::currentPageIndex() const {
    return m_stack->currentIndex();
}

void MainWindow::applyPageContext(int index) {
    Page* page = pageAt(index);
    if (page == nullptr) {
        return;
    }
    m_toolbar->setContext(page->pageTitle(), page->pageSubtitle(),
                          page->primaryActionInContent() ? nullptr : page->primaryAction(),
                          page->secondaryActions());
}

void MainWindow::switchToPage(int index, bool animate) {
    if (index < 0 || index >= m_pages.size()) {
        return;
    }
    const quint64 activationGeneration = ++m_pageActivationGeneration;
    const Theme& theme = Theme::instance();
    if (m_toolbar->titleSurface()->graphicsEffect() != nullptr) {
        m_pageEffect = nullptr;
        m_toolbar->titleSurface()->setGraphicsEffect(nullptr);
    }
    const int prevIndex = m_stack->currentIndex();
    if (animate && animationEnabled() && prevIndex != index) {
        const PageTransition tr = (prevIndex == 3 && index == 4) ? PageTransition::kDrillPush
                                : (prevIndex == 4 && index == 3) ? PageTransition::kDrillPop
                                                                 : PageTransition::kTabFade;
        animateStackedSwitch(m_stack, index, tr);
    } else {
        m_stack->setCurrentIndex(index);
    }
    applyPageContext(index);
    // Paint the new page before scheduling any activation work. Never make it
    // completely transparent while a page is preparing its content.
    QTimer::singleShot(0, this, [this, index, activationGeneration] {
        // A return to the same page must not revive an older queued activation.
        if (activationGeneration != m_pageActivationGeneration ||
            m_stack->currentIndex() != index) return;
        if (!property("stsyncNavigationProfiling").toBool()) {
            pageAt(index)->activate();
            return;
        }
        pageAt(index)->setProperty("stsyncNavigationProfiling", true);
        QElapsedTimer activation;
        activation.start();
        pageAt(index)->activate();
        emit pageActivationProfiled(index, activation.nsecsElapsed());
    });
    const int sidebarIndex = index == 0 ? 0 : (index == 1 ? 2 : (index == 2 ? 1 : 3));
    if (m_sidebar->currentIndex() != sidebarIndex) m_sidebar->setCurrentIndex(sidebarIndex);
    if (!animationEnabled() || !animate) return;
    // Fading a page re-renders its entire table/form subtree on every frame.
    // Keep the spatial cue on lightweight chrome; new content is readable at once.
    m_pageEffect = new QGraphicsOpacityEffect(m_toolbar->titleSurface());
    m_pageEffect->setOpacity(0.85);
    m_toolbar->titleSurface()->setGraphicsEffect(m_pageEffect);
    setProperty("stsyncFadeSurface", QStringLiteral("context-title"));
    m_pageFade->setResponse(theme.tokens().motionPageFade);
    m_pageFade->setDampingRatio(theme.tokens().dampingDefault);
    m_pageFade->setImmediate(false);
    m_pageFade->jumpTo(0.85);
    m_pageFade->animateTo(1.0);
    if (m_sidebar->currentIndex() != sidebarIndex) {
        m_sidebar->setCurrentIndex(sidebarIndex);
    }
}

bool MainWindow::animationEnabled() const {
    return !Theme::instance().reduceMotion();
}

void MainWindow::activatePrimaryAction() {
    Page* page = pageAt(currentPageIndex());
    if (page == nullptr) {
        return;
    }
    QWidget* action = page->primaryAction();
    if (auto* button = qobject_cast<QAbstractButton*>(action)) {
        if (button->isEnabled()) {
            button->click();
        }
    }
}

void MainWindow::showPageByKey(const QString& key) {
    for (int i = 0; i < m_pages.size(); ++i) {
        if (m_pages.at(i)->pageKey() == key) {
            switchToPage(i, true);
            return;
        }
    }
}

void MainWindow::loadDemoData(bool load) {
    m_demoLoaded = load;
    m_sync->setDemoData(load);
    m_logs->setDemoData(load);
    if (!load) {
        m_sync->detailPanel()->closePanel(false);
    }
    refreshConnectionStatus();
}

bool MainWindow::onboardingReady() const {
    // A stored flag alone cannot substitute for an activated profile.
    return AppSettings::instance().onboardingCompleted() &&
           !m_profile.data_space_root.empty() && m_profile.active_instance() != nullptr;
}

void MainWindow::refreshOnboardingUi() {
    const bool ready = onboardingReady();
    if (m_tavern) m_tavern->setOnboardingReady(ready);
    if (m_settings) m_settings->setOnboardingReady(ready);
    if (m_sync) m_sync->setOnboardingReady(ready);
    if (m_stack && m_toolbar) applyPageContext(currentPageIndex());
}

void MainWindow::openSetupDialog() {
    openSetupDialogForBranch(-1);
}

void MainWindow::openSetupDialogForBranch(int branch) {
    if (m_setupDialog) {
        if (branch >= 0) {
            if (auto* existing = qobject_cast<SetupDialog*>(m_setupDialog)) {
                existing->openBranchConfig(branch);
            }
        }
        m_setupDialog->raise();
        m_setupDialog->activateWindow();
        return;
    }
    if (m_shutdownInProgress || m_profileActivationInProgress) return;
    if (!onboardingReady()) showPageByKey(QStringLiteral("tavern"));
    SetupDialog dialog(this);
    m_setupDialog = &dialog;
    dialog.setConnectionCoordinator(m_connections);
    dialog.setProfileFile(m_profileFile);
    dialog.setProfileCommitter([this](const Profile& profile, QString* error) {
        const bool saved = saveProfile(profile);
        if (!saved && error) *error = m_settings->profileSaveError();
        return saved;
    });
    if (branch == -2) {
        dialog.openSourceSelection();
    } else if (branch >= 0) {
        dialog.openBranchConfig(branch);
    }
    connect(&dialog, &SetupDialog::completed, this, [this, &dialog](const QString& path) {
        if (AppSettings::instance().profileOrigin() == QLatin1String("github")) {
            m_install->beginFirstInstall(path);
            showPageByKey(QStringLiteral("install"));
            return;
        }
        if (AppSettings::instance().profileOrigin() == QLatin1String("archive")) {
            m_install->beginArchiveInstall(dialog.archiveFilePath(), path);
            showPageByKey(QStringLiteral("install"));
            return;
        }
        reloadProfile();
        if (AppSettings::instance().profileOrigin() == QLatin1String("peer")) {
            const TavernInstance* active = m_profile.active_instance();
            if (active != nullptr) {
                const QString instancePath = QDir::toNativeSeparators(QString::fromStdString(
                    resolve_relative(m_profile.data_space_root, active->relative_path)));
                m_install->beginPeerInstall(instancePath);
                showPageByKey(QStringLiteral("install"));
                return;
            }
        }
        m_settings->activate();
        m_install->activate();
        m_tavern->activate();
    });
    dialog.execInWindow(this);
    m_setupDialog.clear();
    refreshOnboardingUi();
}

void MainWindow::openOnboardingIfNeeded(bool allowDialog) {
    if (m_setupDialog) {
        if (allowDialog) openSetupDialog();
        return;
    }
    refreshOnboardingUi();
    if (!onboardingReady()) {
        if (!AppSettings::instance().onboardingCompleted() && m_installController->pending_request()) {
            showPageByKey(QStringLiteral("install"));
            return;
        }
        if (!AppSettings::instance().onboardingCompleted() &&
            AppSettings::instance().profileOrigin() == QLatin1String("github") &&
            !AppSettings::instance().profilePath().trimmed().isEmpty()) {
            m_install->beginFirstInstall(AppSettings::instance().profilePath());
            showPageByKey(QStringLiteral("install"));
            return;
        }
        if (!AppSettings::instance().onboardingCompleted() &&
            AppSettings::instance().profileOrigin() == QLatin1String("peer")) {
            reloadProfile();
            const TavernInstance* active = m_profile.active_instance();
            if (active != nullptr) {
                const QString instancePath = QDir::toNativeSeparators(QString::fromStdString(
                    resolve_relative(m_profile.data_space_root, active->relative_path)));
                m_install->beginPeerInstall(instancePath);
                showPageByKey(QStringLiteral("install"));
                return;
            }
        }
        if (allowDialog) openSetupDialog();
    }
}

void MainWindow::refreshProfileFooter() {
    const AppSettings& settings = AppSettings::instance();
    if (m_profile.data_space_root.empty()) {
        if (!m_profileLoadError.isEmpty())
            m_sidebar->setProfile(QStringLiteral("档案未激活"), QStringLiteral("请在设置中查看原因"));
        else m_sidebar->setProfile(settings.profileName(), settings.profilePath());
        return;
    }
    QString name = QString::fromStdString(m_profile.display_name);
    if (name.isEmpty()) {
        name = QFileInfo(QString::fromStdString(m_profile.data_space_root)).fileName();
    }
    const TavernInstance* instance = m_profile.active_instance();
    const QString detail = instance != nullptr && !instance->version_hint.empty()
                               ? QStringLiteral("%1 · %2")
                                     .arg(QString::fromStdString(m_profile.data_space_root),
                                          QString::fromStdString(instance->version_hint))
                               : QString::fromStdString(m_profile.data_space_root);
    m_sidebar->setProfile(name, detail);
}

void MainWindow::refreshConnectionStatus() {
    if (m_toolbar != nullptr) {
        m_toolbar->setDemoActive(m_demoLoaded);
    }
    const auto native = m_sync ? m_sync->nativeConnectionSummary() : QString{};
    if (!native.isEmpty()) {
        const auto tone = native == QStringLiteral("已连接") ? StatusPill::Tone::kSuccess :
            native == QStringLiteral("未连接") ? StatusPill::Tone::kNeutral : StatusPill::Tone::kInfo;
        m_sidebar->setConnection(native, tone);
        return;
    }
    const QString state = AppSettings::instance().connectionState();
    if (state == QLatin1String("connected")) {
        m_sidebar->setConnection(QStringLiteral("已连接"), StatusPill::Tone::kSuccess);
    } else if (state == QLatin1String("unpaired")) {
        m_sidebar->setConnection(QStringLiteral("等待允许连接"), StatusPill::Tone::kWarning);
    } else {
        m_sidebar->setConnection(QStringLiteral("未连接"), StatusPill::Tone::kNeutral);
    }
}

void MainWindow::cycleTheme() {
    AppSettings& settings = AppSettings::instance();
    ThemeMode next = ThemeMode::kSystem;
    switch (settings.themeMode()) {
        case ThemeMode::kSystem:
            next = ThemeMode::kLight;
            break;
        case ThemeMode::kLight:
            next = ThemeMode::kDark;
            break;
        case ThemeMode::kDark:
        default:
            next = ThemeMode::kSystem;
            break;
    }
    settings.setThemeMode(next);
    refreshConnectionStatus();
}

void MainWindow::enqueuePreviewTask(const QString& id, const QString& title, const QString& detail) {
    TaskEntry entry;
    entry.id = id;
    entry.title = title;
    entry.detail = detail;
    entry.state = TaskState::kRunning;
    entry.progress = 0;
    m_tasks->addTask(entry);
    m_tasks->setExpanded(true, true);

    for (QTimer* existing : m_taskTimers) {
        if (existing->objectName() == id) {
            existing->stop();
            existing->deleteLater();
            m_taskTimers.removeAll(existing);
            break;
        }
    }
    auto* timer = new QTimer(this);
    timer->setObjectName(id);
    timer->setInterval(120);
    timer->setProperty("progress", 0);
    connect(timer, &QTimer::timeout, this, [this, timer, id] {
        const int value = timer->property("progress").toInt() + 7;
        timer->setProperty("progress", value);
        if (value >= 100) {
            timer->stop();
            m_tasks->updateTask(
                id, TaskState::kSucceeded, 100,
                QStringLiteral("完成：结果已保留，可在任务区查看"),
                QStringLiteral("演示任务 %1 已完成。").arg(id));
            return;
        }
        m_tasks->updateTask(id, TaskState::kRunning, value,
                            QStringLiteral("进行中 %1% · 阶段可观察，可取消").arg(value));
    });
    m_taskTimers.append(timer);
    timer->start();
}

MainWindow::~MainWindow() {
    // Join before QObject deletes the task controller and the UI children.
    delete m_installController;
    m_installController = nullptr;
}

void MainWindow::queueShutdownRetry() {
    const auto generation = m_shutdownGeneration;
    QTimer::singleShot(0, this, [this, generation] {
        if (m_shutdownInProgress && generation == m_shutdownGeneration) close();
    });
}

void MainWindow::cancelShutdown() {
    m_shutdownInProgress = false;
    ++m_shutdownGeneration;
    m_closeAfterInstall = false;
    m_closeAfterSync = false;
    m_closeAfterTask = false;
    m_closeAfterRunner = false;
    m_nativeShutdownPollPending = false;
    if (m_connections) m_connections->resumeAfterCancelledExit();
    for (auto* connection : findChildren<NativeConnectionDialog*>()) connection->resumeAfterCancelledExit();
    if (m_install) m_install->resumeAfterCancelledClose();
    emit shutdownBlocked();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (!m_shutdownInProgress) {
        m_shutdownInProgress = true;
        ++m_shutdownGeneration;
    }
    // A queued completion may have opened a new modal after exit was requested.
    // Never destroy an active transaction/setup dialog behind its event loop.
    if (auto* modal = QApplication::activeModalWidget(); modal && modal != this) {
        event->ignore();
        cancelShutdown();
        return;
    }
    // Invalidate deferred stop -> install / restart continuations before any
    // worker can complete. The controller may not have started yet.
    if (m_install) m_install->cancelForWindowClose();
    if (m_installController && m_installController->running()) {
        if (!m_closeAfterInstall) {
            m_closeAfterInstall = true;
            connect(m_installController, &InstallController::finished, this,
                    [this, generation = m_shutdownGeneration](const InstallOutcome&) {
                if (m_shutdownInProgress && generation == m_shutdownGeneration && m_closeAfterInstall) {
                    m_closeAfterInstall = false;
                    queueShutdownRetry();
                }
            }, Qt::SingleShotConnection);
        }
        m_installController->cancel();
        event->ignore();
        return;
    }
    if (m_connections) m_connections->beginApplicationExit();
    bool connectionsDrained = true;
    for (auto* connection : findChildren<NativeConnectionDialog*>()) {
        connection->beginApplicationExit();
        connectionsDrained = connection->applicationExitReady() && connectionsDrained;
    }
    if (!connectionsDrained) {
        if (!m_nativeShutdownPollPending) {
            m_nativeShutdownPollPending = true;
            const auto generation = m_shutdownGeneration;
            QTimer::singleShot(50, this, [this, generation] {
                if (!m_shutdownInProgress || generation != m_shutdownGeneration) return;
                m_nativeShutdownPollPending = false;
                queueShutdownRetry();
            });
        }
        event->ignore();
        return;
    }
    // Explicit exit stops application-managed work. Never end a foreign
    // listener; a managed process with a failed prior stop still needs a retry.
    for (QTimer* timer : m_taskTimers) {
        timer->stop();
    }
    if (m_syncController != nullptr && m_syncController->busy()) {
        if (!m_closeAfterSync) {
            m_closeAfterSync = true;
            connect(m_syncController, &SyncController::busyChanged, this,
                    [this, generation = m_shutdownGeneration](bool busy) {
                if (!busy && m_shutdownInProgress && generation == m_shutdownGeneration && m_closeAfterSync) {
                    m_closeAfterSync = false;
                    queueShutdownRetry();
                }
            }, Qt::SingleShotConnection);
        }
        m_syncController->cancel();
        event->ignore();
        return;
    }
    if (m_taskController != nullptr && m_taskController->busy()) {
        if (!m_closeAfterTask) {
            m_closeAfterTask = true;
            connect(m_taskController, &TaskController::finished, this,
                    [this, generation = m_shutdownGeneration](const QString&, const TaskController::Outcome&) {
                if (m_shutdownInProgress && generation == m_shutdownGeneration && m_closeAfterTask) {
                    m_closeAfterTask = false;
                    queueShutdownRetry();
                }
            }, Qt::SingleShotConnection);
        }
        m_taskController->request_cancel(m_taskController->active_task_id());
        event->ignore();
        return;
    }
    if (m_runner != nullptr && run_requires_shutdown(m_runner->status(), m_runner->intent(), m_runner->busy())) {
        if (!m_closeAfterRunner) {
            m_closeAfterRunner = true;
            if (!m_runnerCloseConnected) {
                m_runnerCloseConnected = true;
                connect(m_runner, &TavernRunner::operation_finished, this,
                    [this](const QString& operation, const QString& error) {
                    if (!m_closeAfterRunner || operation != QStringLiteral("stop") || m_runner->busy()) return;
                    m_closeAfterRunner = false;
                    if (error.isEmpty() || (!m_runner->status().process_live && !m_runner->intent().wants_running())) {
                        queueShutdownRetry();
                    } else if (m_install) {
                        // Keep the window usable after a failed stop. Another
                        // close retries while the managed process is still live.
                        cancelShutdown();
                        auto* message = new QMessageBox(QMessageBox::Warning,
                            QStringLiteral("酒馆尚未安全停止"),
                            error + QStringLiteral("\n窗口已保持打开。请检查运行状态，再通过退出操作重新尝试停止。"),
                            QMessageBox::Ok, this);
                        message->setAttribute(Qt::WA_DeleteOnClose);
                        message->open();
                    }
                });
            }
            // This queues a stop behind an in-flight probe/start. The window
            // stays alive and responsive until the owned process is settled.
            m_runner->request_stop(false);
        }
        event->ignore();
        return;
    }
    if (auto* overlay = OverlayHost::existingOf(this)) {
        overlay->abortAll();
    }
    event->accept();
    m_shutdownInProgress = false;
    ++m_shutdownGeneration;
    emit shutdownAccepted();
}

}  // namespace stsync::desktop
