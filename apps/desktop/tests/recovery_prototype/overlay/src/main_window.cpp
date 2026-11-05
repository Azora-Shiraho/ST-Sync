#include "main_window.hpp"

#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QTimer>
#include <QStatusBar>
#include <QPushButton>
#include <QPlainTextEdit>
#include <QDialogButtonBox>
#include "runtime/service_probe.hpp"
#include "runtime/managed_process_probe.hpp"
#include "engine/executor.hpp"
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "onboarding/setup_dialog.hpp"
#include "runtime/deployment_controller.hpp"
#include "runtime/verification_policy.hpp"

namespace stsync::desktop {
namespace {

// The profile lives in the platform user data directory, next to the application
// settings. Only this window writes it.
QString default_profile_file() {
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QDir(directory).filePath(QStringLiteral("profile.json"));
}

QString default_run_store_directory() {
    const QString isolated = qEnvironmentVariable("STSYNC_RUN_STORE_DIR");
    if (!isolated.isEmpty()) {
        return isolated;
    }
    const QString directory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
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
    connect(m_runner, &TavernRunner::operation_finished, this,
            [this](const QString&, const QString&) {
        if (m_runnerReconfigurePending && !m_runner->busy() && !m_runner->maintenance()) {
            m_runnerReconfigurePending = false;
            prepareRunnerForActiveInstance(QString(), instance_port(m_profile));
        }
    });
    m_installController = new InstallController(m_taskController, this);
    m_installController->set_journal_file(
        QDir(default_run_store_directory()).filePath(QStringLiteral("install-task.json")));
    // The sync controller runs the engine on its own worker thread and owns the
    // baseline of the current mapping; the window only creates it and forwards
    // what it reports.
    m_syncController = new SyncController(this);
    buildUi();
    wireTaskController();
    wireInstallController();
    // The task area starts collapsed unless the user expanded it before; a task
    // starting still expands it automatically.
    m_tasks->setExpanded(AppSettings::instance().taskCenterExpanded(), false);
    connect(m_tasks, &TaskCenter::expandedChanged, this, [](bool expanded) {
        AppSettings::instance().setTaskCenterExpanded(expanded);
    });
    reloadProfile();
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
                m_tasks->setExpanded(true, true);
            });
    connect(m_taskController, &TaskController::progress_changed, this,
            [this](const QString& id, int percent, const QString& detail) {
                m_tasks->updateTask(id, TaskState::kRunning, percent, detail);
            });
    connect(m_taskController, &TaskController::stage_changed, this,
            [this](const QString& id, const QString&, TaskStageState state, const QString& detail) {
                const TaskState mapped = state == TaskStageState::kFailed   ? TaskState::kFailed
                                         : state == TaskStageState::kCancelled ? TaskState::kCancelled
                                                                               : TaskState::kRunning;
                if (state == TaskStageState::kFailed || state == TaskStageState::kCancelled) {
                    m_tasks->updateTask(id, mapped, -1, detail);
                } else {
                    m_tasks->updateTask(id, TaskState::kRunning, -1, detail);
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
            });
    connect(m_tasks, &TaskCenter::cancelRequested, this, [this](const QString& id) {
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
    if (m_recoveryJob || path.isEmpty() || path == m_profileFile) return;
    ProfileStore candidate_store(path_from_utf8(path.toStdString()));
    StoreResult error;
    const auto loaded = candidate_store.load(&error);
    if (!loaded) {
        if (m_profile.data_space_root.empty() && error.error == StoreErrorKind::kMissing) {
            m_profileFile = path;
            m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(path.toStdString()));
        } else m_settings->setProfileSaveError(QString::fromStdString(error.message));
        return;
    }
    const bool published = stageRecoveredProfile(loaded->profile, false);
    if (published) {
        m_profileFile = path;
        m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(path.toStdString()));
    } else if (m_recoveryJob) {
        // Commit the file destination together with the recovered profile.
        m_pendingProfileFile = path;
    }
}

QString MainWindow::profileFile() const {
    return m_profileFile;
}

bool MainWindow::reloadProfile() {
    if (m_recoveryJob) return false;
    m_profileLoadError.clear();
    if (!m_profileStore) return false;
    StoreResult error;
    const auto loaded = m_profileStore->load(&error);
    if (!loaded) {
        m_profileLoadError = QString::fromStdString(error.message);
        m_settings->setProfileSaveError(m_profileLoadError);
        return false;
    }
    return stageRecoveredProfile(loaded->profile, false);
}

void MainWindow::setRecoveryBlockedUi(bool blocked) {
    m_stack->setEnabled(!blocked);
    m_sidebar->setEnabled(!blocked);
    m_toolbar->setEnabled(!blocked);
    if (!m_recoveryDetails) {
        m_recoveryDetails = new QPushButton(QStringLiteral("恢复详情"), this);
        m_recoveryRetry = new QPushButton(QStringLiteral("安全重试"), this);
        m_recoveryExit = new QPushButton(QStringLiteral("安全退出"), this);
        m_recoveryDetails->setObjectName(QStringLiteral("recoveryDetails"));
        m_recoveryRetry->setObjectName(QStringLiteral("recoveryRetry"));
        m_recoveryExit->setObjectName(QStringLiteral("recoveryExit"));
        statusBar()->addPermanentWidget(m_recoveryDetails);
        statusBar()->addPermanentWidget(m_recoveryRetry);
        statusBar()->addPermanentWidget(m_recoveryExit);
        connect(m_recoveryDetails, &QPushButton::clicked, this, &MainWindow::showRecoveryDiagnostics);
        connect(m_recoveryRetry, &QPushButton::clicked, this, [this] { retryRecovery(); });
        connect(m_recoveryExit, &QPushButton::clicked, this, &QWidget::close);
    }
    for (auto* button : {m_recoveryDetails, m_recoveryRetry, m_recoveryExit}) button->setVisible(blocked);
    m_recoveryRetry->setEnabled(blocked && m_recoveryJob && m_recoveryJob->done() &&
                               !m_recoverySaveAfter && !m_closeAfterRecovery);
    m_recoveryRetry->setToolTip(m_recoverySaveAfter
        ? QStringLiteral("候选档案未保存。请安全退出后重新设置；不会用旧候选覆盖已变化的档案。")
        : QStringLiteral("修正诊断指出的问题后，重新读取同一资料空间并独占核对。"));
}

void MainWindow::showRecoveryDiagnostics() {
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("事务恢复诊断（只读）"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* text = new QPlainTextEdit(&dialog);
    text->setReadOnly(true);
    text->setPlainText(QStringLiteral("资料空间：%1\n档案：%2\n\n%3\n\n%4")
        .arg(QString::fromStdString(m_pendingRecoveryProfile.data_space_root),
             m_pendingProfileFile.isEmpty() ? m_profileFile : m_pendingProfileFile,
             m_recoveryNotes.isEmpty() ? QStringLiteral("正在读取事务记录并核对文件，请等待安全边界。") : m_recoveryNotes.join(QLatin1Char('\n')),
             m_recoverySaveAfter ? QStringLiteral("未提交的候选不会覆盖现有档案。请安全退出后重新设置。")
                 : QStringLiteral("写入已隔离。修正上述占用、权限或记录问题后可安全重试；无法确认时请安全退出，勿删除事务记录或备份来绕过检查。")));
    layout->addWidget(text);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(720, 420); dialog.exec();
}

bool MainWindow::retryRecovery() {
    if (!m_recoveryJob || !m_recoveryJob->done() || m_recoverySaveAfter || m_closeAfterRecovery) return false;
    if (m_runner->busy() || m_runner->maintenance() || m_installController->running() || m_syncController->busy() || m_taskController->busy()) {
        m_recoveryNotes = {QStringLiteral("后台任务尚未排空。请等待或取消后再安全重试，隔离保持。")};
        statusBar()->showMessage(m_recoveryNotes.front()); return false;
    }
    const QString destination = m_pendingProfileFile.isEmpty() ? m_profileFile : m_pendingProfileFile;
    const auto loaded = ProfileStore(path_from_utf8(destination.toStdString())).load();
    if (!loaded || loaded->profile.data_space_root != m_pendingRecoveryProfile.data_space_root) {
        m_recoveryNotes = {QStringLiteral("档案不可读取或已改指其他资料空间。未解除隔离，请安全退出后核对档案。")};
        statusBar()->showMessage(m_recoveryNotes.front()); return false;
    }
    if (!m_recoveryJob->discard_after_drain()) return false;
    m_recoveryJob.reset();
    m_recoveredDataSpace.clear();
    stageRecoveredProfile(loaded->profile, false);
    if (!m_recoveryJob) return false;
    if (destination != m_profileFile) m_pendingProfileFile = destination;
    return true;
}

bool MainWindow::requestRecovery(const QString& root) {
    const auto same_root = [&root](const std::string& expected) {
        if (root.isEmpty() || expected.empty()) return false;
        std::error_code error;
        return std::filesystem::equivalent(path_from_utf8(root.toStdString()), path_from_utf8(expected), error) && !error;
    };
    if (m_recoveryJob) {
        if (same_root(m_pendingRecoveryProfile.data_space_root)) return retryRecovery();
        return false;
    }
    if (!same_root(m_profile.data_space_root)) {
        m_recoveryNotes = {QStringLiteral("恢复目录与当前档案不一致，未启动恢复。请在主窗口载入对应资料空间。")};
        return false;
    }
    m_recoveryNotes.clear();
    recoverSyncTransactions();
    if (!m_recoveryJob) m_recoveryNotes = {QStringLiteral("仍有实例操作、接收或后台任务占用资料。未开始恢复，请等待或取消后重试。")};
    return m_recoveryJob != nullptr;
}

bool MainWindow::stageRecoveredProfile(const Profile& candidate, bool save_after) {
    if (m_recoveryJob) return false;
    const QString root = QString::fromStdString(candidate.data_space_root);
    if (root.isEmpty() || root == m_recoveredDataSpace) {
        const auto publication_lease = application_recovery_barrier().writer();
        if (!publication_lease || m_runner->maintenance() ||
            run_requires_shutdown(m_runner->status(), m_runner->intent(), m_runner->busy())) {
            m_settings->setProfileSaveError(QStringLiteral("资料恢复或实例操作尚未结束，未应用档案更改。"));
            return false;
        }
        if (save_after && !m_profileStore->save(candidate).ok) return false;
        m_profile = candidate;
        applyProfileToPages();
        m_syncController->set_data_space(root);
        refreshProfileFooter();
        return true;
    }
    if (m_runner->busy() || m_runner->maintenance() || m_installController->running() ||
        m_syncController->busy() || m_taskController->busy()) {
        m_settings->setProfileSaveError(QStringLiteral("操作尚未结束，未切换资料空间。"));
        return false;
    }
    // An old configured instance may still own descendants even after its main
    // process exits. Until that lifetime has a proved drain contract, refuse
    // cross-space switching instead of resetting its process handle.
    if (!m_profile.data_space_root.empty() && candidate.data_space_root != m_profile.data_space_root && m_runner->spec()) {
        m_settings->setProfileSaveError(QStringLiteral("已配置实例的资料空间不能在运行期更换。请安全退出后载入另一份档案。"));
        return false;
    }
    if (save_after) {
        QFile baseline(m_profileFile);
        m_recoveryProfileExisted = baseline.exists();
        m_recoveryProfileBaseline.clear();
        if (m_recoveryProfileExisted) {
            if (!baseline.open(QIODevice::ReadOnly)) return false;
            m_recoveryProfileBaseline = baseline.readAll();
            if (baseline.error() != QFileDevice::NoError) return false;
        }
    }
    auto job = std::make_unique<RecoveryJob>(application_recovery_barrier());
    const std::string run_directory = default_run_store_directory().toStdString();
    const bool started = job->start(root.toStdString(), [candidate, run_directory](const std::string& requested, const RecoveryJob::Cancelled& cancel) {
        RecoveryJob::Result result;
        std::error_code ec;
        const auto directory = std::filesystem::canonical(path_from_utf8(requested), ec);
        if (ec || !std::filesystem::is_directory(directory, ec))
            return RecoveryJob::Result{false, false, "资料空间不可用，未执行恢复。"};
        std::vector<std::filesystem::path> journals;
        auto journal_root = directory;
        bool absent = false;
        for (const char* component : {".stsync", "transactions"}) {
            journal_root /= component;
            const auto status = std::filesystem::symlink_status(journal_root, ec);
            if (ec == std::errc::no_such_file_or_directory) { ec.clear(); absent = true; break; }
            if (ec || std::filesystem::is_symlink(status) || !std::filesystem::is_directory(status))
                return RecoveryJob::Result{false, false, "事务目录不可安全读取，未执行恢复。"};
        }
        if (!absent) {
            std::filesystem::directory_iterator it(journal_root, ec), end;
            if (ec) return RecoveryJob::Result{false, false, "无法枚举事务目录，未执行恢复。"};
            while (it != end) {
                if (cancel()) return RecoveryJob::Result{false, true, "已停止读取事务目录。"};
                const auto entry = *it;
                if (entry.path().extension() == ".jsonl") {
                    const auto status = entry.symlink_status(ec);
                    if (ec || !std::filesystem::is_regular_file(status))
                        return RecoveryJob::Result{false, false, "事务日志不是普通文件，未执行恢复。"};
                    const auto record = read_tx_journal(entry.path());
                    if (!record || record->corrupted)
                        return RecoveryJob::Result{false, false, "事务日志损坏，保留现场并阻止写入。"};
                    if (!record->finished) {
                        // Recovery may write the roots embedded in the journal.
                        // Fail closed for cross-space or linked legacy journals;
                        // the current lease authorizes this selected space only.
                        const auto within_space = [&](const std::string& raw) {
                            if (raw.empty()) return false;
                            const auto path = path_from_utf8(raw);
                            if (!path.is_absolute()) return false;
                            std::error_code path_error;
                            const auto normalized = std::filesystem::weakly_canonical(path, path_error);
                            if (path_error) return false;
                            auto parent = directory.begin(); auto child = normalized.begin();
                            for (; parent != directory.end(); ++parent, ++child)
                                if (child == normalized.end() || *parent != *child) return false;
                            auto current = path.root_path();
                            for (const auto& part : path.relative_path()) {
                                current /= part;
                                const auto status = std::filesystem::symlink_status(current, path_error);
                                if (path_error == std::errc::no_such_file_or_directory) return true;
                                if (path_error || std::filesystem::is_symlink(status)) return false;
                            }
                            return true;
                        };
                        if (!within_space(record->header.source_root) || !within_space(record->header.target_root))
                            return RecoveryJob::Result{false, false, "事务涉及其他资料空间或链接路径，未自动恢复。"};
                        for (const auto& item : record->entries) {
                            if (item.phase == TxPhase::kFinished) continue;
                            if (!is_safe_relative_path(item.path) ||
                                (!item.backup_path.empty() && !within_space(item.backup_path)) ||
                                (!item.staged_path.empty() && !within_space(item.staged_path)) ||
                                !within_space(path_to_utf8(path_from_utf8(record->header.source_root) / path_from_utf8(item.path))) ||
                                !within_space(path_to_utf8(path_from_utf8(record->header.target_root) / path_from_utf8(item.path))))
                                return RecoveryJob::Result{false, false, "事务路径无法安全绑定当前资料空间，未自动恢复。"};
                        }
                        journals.push_back(entry.path());
                    }
                }
                it.increment(ec);
                if (ec) return RecoveryJob::Result{false, false, "事务枚举中断，未执行恢复。"};
            }
        }
        std::sort(journals.rbegin(), journals.rend());
        if (!journals.empty()) {
            // Never infer absence of an old process from a freshly configured
            // runner's initial Stopped label. Inspect persisted identity first.
            RunStore store(path_from_utf8(run_directory));
            std::string enumeration_error;
            const auto instances = store.instances(&enumeration_error);
            if (!enumeration_error.empty()) return RecoveryJob::Result{false, false, enumeration_error};
            for (const auto& id : instances) {
                std::string error;
                const auto stored = store.load(id, &error);
                if (!error.empty()) return RecoveryJob::Result{false, false, error};
                if (stored.intent.wants_running())
                    return RecoveryJob::Result{false, false, "实例 " + id + " 仍有启动意图。请先正常停止实例，再安全重试；未执行恢复。"};
                if (stored.record_present) {
                    if (!stored.intent_present || !stored.record ||
                        !stopped_run_record_matches_intent(id, stored.intent, *stored.record))
                        return RecoveryJob::Result{false, false, "实例 " + id + " 缺少可核对的停止回执或代次不一致。未把旧记录当作已停止，请核对运行状态或安全退出。"};
                    const auto observed = probe_managed_process(stored.record->process);
                    if (observed != ManagedProcessState::ProvenGone)
                        return RecoveryJob::Result{false, false, observed == ManagedProcessState::MatchingLive
                            ? "实例 " + id + " 的原进程仍存在。请正常停止后安全重试。"
                            : "实例 " + id + " 的进程身份无法确认（可能权限或平台不支持）。未执行恢复，请核对后安全重试或安全退出。"};
                    if (!stored.record->port || probe_port(stored.record->port).state != PortState::kFree)
                        return RecoveryJob::Result{false, false, "实例 " + id + " 的记录端口尚未确认为空闲。未执行恢复，请检查占用后安全重试。"};
                    return RecoveryJob::Result{false, false, "实例 " + id + " 有正常停止回执，原主进程已退出且端口空闲；但后代进程与 Job 的完整排空尚无可信证明，仍不能安全恢复。请保留记录并安全退出，不要删除回执绕过检查。"};
                }
                if (stored.intent.last_generation != 0)
                    return RecoveryJob::Result{false, false, "实例 " + id + " 存在启动代次记录，但当前缺少可确认创建结果及完整生命周期排空的回执。未执行恢复，请保留记录并安全退出。"};
            }
            if (candidate.active_instance() && probe_port(instance_port(candidate)).state != PortState::kFree)
                return RecoveryJob::Result{false, false, "实例端口尚未确认为空闲，未执行事务恢复。"};
        }
        std::string recovered_tasks;
        for (const auto& journal : journals) {
            if (cancel()) return RecoveryJob::Result{false, true, "已在事务边界停止恢复，记录与备份保留。"};
            const auto name = path_to_utf8(journal.filename());
            constexpr std::string_view suffix = "-deploy.jsonl";
            bool consistent = false;
            if (name.ends_with(suffix)) {
                const auto receipt = recover_deployment(directory, name.substr(0, name.size() - suffix.size()));
                consistent = receipt.status == DeploymentStatus::kRecovered;
            } else {
                const auto outcome = recover_transaction(directory, journal);
                consistent = outcome.consistent && outcome.finished;
            }
            if (!consistent) return RecoveryJob::Result{false, false, "事务 " + name + " 未能恢复到可证明的一致状态，记录与备份保留；写入仍被阻止。"};
            recovered_tasks += " " + name;
        }
        result.consistent = true;
        result.detail = journals.empty() ? "未发现未完成事务。" : "事务恢复核对完成，请重新预览后再同步。" + recovered_tasks;
        return result;
    });
    if (!started) {
        m_settings->setProfileSaveError(QStringLiteral("已有窗口或后台任务正在使用资料，未切换资料空间。"));
        return false;
    }
    m_recoveryNotes.clear();
    m_pendingRecoveryProfile = candidate;
    m_pendingProfileFile.clear();
    m_recoverySaveAfter = save_after;
    m_recoveryJob = std::move(job);
    setRecoveryBlockedUi(true);
    statusBar()->showMessage(QStringLiteral("正在后台核对事务恢复。暂不能修改资料；关闭会在安全事务边界停止。"));
    if (!m_recoveryTimer) {
        m_recoveryTimer = new QTimer(this);
        m_recoveryTimer->setInterval(30);
        connect(m_recoveryTimer, &QTimer::timeout, this, &MainWindow::pollRecovery);
    }
    m_recoveryTimer->start();
    return false; // Never report a profile committed while recovery is pending.
}

void MainWindow::finishSetupCommit(bool success, const QString& error) {
    const auto dialog = m_setupCommitDialog;
    const auto generation = m_setupCommitGeneration;
    m_setupCommitDialog.clear(); m_setupCommitGeneration = 0; m_setupRecoveryGeneration = 0;
    if (dialog && dialog->profileCommitPending(generation)) dialog->confirmProfileCommit(generation, success, error);
}

void MainWindow::pollRecovery() {
    if (!m_recoveryJob || !m_recoveryJob->done()) return;
    m_recoveryTimer->stop();
    setRecoveryBlockedUi(true);
    auto result = *m_recoveryJob->result();
    if (m_setupCommitGeneration && (!m_setupCommitDialog ||
        !m_setupCommitDialog->profileCommitPending(m_setupCommitGeneration) ||
        m_setupRecoveryGeneration != m_recoveryJob->generation())) {
        result.consistent = false; result.cancelled = true;
        result.detail = "设置提交已取消或代次失效，未保存或应用档案。";
    }
    m_recoveryNotes = {QString::fromStdString(result.detail)};
    m_sync->setRecoveryNotes(m_recoveryNotes);
    m_logs->appendLines({QStringLiteral("[事务恢复] ") + m_recoveryNotes.join(QLatin1Char('\n'))}, true);
    statusBar()->showMessage(m_recoveryNotes.join(QLatin1Char('\n')));
    if (m_closeAfterRecovery) {
        // Keep the barrier until window destruction: a queued second close
        // must not expose a gap where an existing dialog can start a writer.
        m_recoveryCloseDrained = true;
        QTimer::singleShot(0, this, &QWidget::close);
        return;
    }
    if (!result.consistent || result.cancelled) {
        // Failed recovery keeps its exclusive lease: no unrelated window may
        // start a write while this space still has an unresolved transaction.
        m_settings->setProfileSaveError(m_recoveryNotes.join(QLatin1Char('\n')));
        finishSetupCommit(false, m_recoveryNotes.join(QLatin1Char('\n')));
        return;
    }
    const auto candidate = m_pendingRecoveryProfile;
    const bool save_after = m_recoverySaveAfter;
    const QString profile_file = m_pendingProfileFile.isEmpty() ? m_profileFile : m_pendingProfileFile;
    if (!save_after) {
        const auto current = ProfileStore(path_from_utf8(profile_file.toStdString())).load();
        // Legacy profiles synthesize missing timestamps at each load. Compare
        // configuration, not those read-time defaults; no root/instance/mapping
        // or other operational field is excluded.
        const auto configuration = [](Profile value) {
            value.created_utc.clear(); value.updated_utc.clear();
            return protocol::write_canonical(profile_to_json(value));
        };
        if (!current || configuration(current->profile) != configuration(candidate)) {
            m_recoveryNotes = {QStringLiteral("恢复期间档案内容已变化，未应用旧结果。请关闭后重新载入核对。")};
            statusBar()->showMessage(m_recoveryNotes.front());
            m_sync->setRecoveryNotes(m_recoveryNotes);
            finishSetupCommit(false, m_recoveryNotes.front());
            return;
        }
    }
    if (save_after) {
        QFile current(profile_file);
        bool unchanged = current.exists() == m_recoveryProfileExisted;
        if (unchanged && m_recoveryProfileExisted) {
            unchanged = current.open(QIODevice::ReadOnly);
            if (unchanged) unchanged = current.readAll() == m_recoveryProfileBaseline && current.error() == QFileDevice::NoError;
        }
        if (!unchanged) {
            m_recoveryNotes = {QStringLiteral("恢复期间原档案已变化，未覆盖或应用新档案。请关闭后重新核对。")};
            statusBar()->showMessage(m_recoveryNotes.front());
            m_sync->setRecoveryNotes(m_recoveryNotes);
            finishSetupCommit(false, m_recoveryNotes.front());
            return;
        }
        // The capability retains the exclusive barrier through durable save.
        // Ordinary ProfileStore callers cannot bypass recovery exclusion.
        if (!m_profileStore->save(candidate, m_recoveryJob->lease()).ok) {
            m_settings->setProfileSaveError(QStringLiteral("恢复已完成，但档案保存失败；写入仍被阻止。"));
            finishSetupCommit(false, QStringLiteral("档案保存失败，写入仍被阻止。"));
            return;
        }
    }
    if (!m_recoveryJob->accept(m_recoveryJob->generation(), candidate.data_space_root)) return;
    m_recoveryJob.reset();
    m_recoveredDataSpace = QString::fromStdString(candidate.data_space_root);
    if (!m_pendingProfileFile.isEmpty()) {
        m_profileFile = m_pendingProfileFile;
        m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(m_profileFile.toStdString()));
        m_pendingProfileFile.clear();
    }
    m_profile = candidate;
    m_syncController->set_data_space(m_recoveredDataSpace);
    applyProfileToPages();
    refreshProfileFooter();
    setRecoveryBlockedUi(false);
    if (save_after && !m_setupCommitGeneration) m_install->confirmFirstInstallProfileStored(true);
    if (m_onboardingAfterRecovery) { m_onboardingAfterRecovery = false; QTimer::singleShot(0, this, &MainWindow::openOnboardingIfNeeded); }
    finishSetupCommit(true);
}

QStringList MainWindow::recoverSyncTransactions() {
    if (m_recoveryJob) return m_recoveryNotes;
    const QString previously_recovered = m_recoveredDataSpace;
    m_recoveredDataSpace.clear();
    stageRecoveredProfile(m_profile, false);
    if (!m_recoveryJob) m_recoveredDataSpace = previously_recovered;
    return m_recoveryNotes;
}

bool MainWindow::saveProfile(const Profile& profile) {
    const ProfileReport report = validate_profile(profile);
    if (!report.ok()) {
        QStringList reasons;
        for (const ProfileIssue& issue : report.blocking) {
            reasons.append(QString::fromStdString(issue.detail));
        }
        for (const core::MappingIssue& issue : report.mapping_blocking) {
            reasons.append(QString::fromStdString(issue.detail.empty() ? issue.path : issue.detail));
        }
        m_settings->setProfileSaveError(reasons.join(QLatin1Char('\n')));
        return false;
    }
    if (m_profileStore == nullptr) {
        m_settings->setProfileSaveError(QStringLiteral("档案存储不可用，尚未写入任何内容。"));
        return false;
    }
    return stageRecoveredProfile(profile, true);
}

void MainWindow::applyProfileToPages() {
    m_tavern->setProfile(m_profile);
    m_install->setProfile(m_profile);
    m_settings->setProfile(m_profile);
    // The sync page reads the scope and the mapping set from the same profile,
    // so what it offers to scan is what the profile actually manages.
    m_sync->setProfile(m_profile);
    if (m_profile.active_instance() != nullptr) {
        m_runnerReconfigurePending = m_runner->busy() || m_runner->maintenance();
        if (!m_runnerReconfigurePending)
            prepareRunnerForActiveInstance(QString(), instance_port(m_profile));
    }
}

QString MainWindow::prepareRunnerForActiveInstance(const QString& node_executable, quint16 port) {
    const TavernInstance* instance = m_profile.active_instance();
    if (instance == nullptr) {
        return QStringLiteral("档案没有活动实例，无法准备运行。");
    }
    if (m_profile.data_space_root.empty()) {
        return QStringLiteral("档案没有资料空间根目录，无法准备运行。");
    }

    ToolQuery query;
    query.kind = ToolKind::kNode;
    if (!node_executable.isEmpty()) {
        query.explicit_path = node_executable.toStdString();
    }
    const ToolInfo node = locate_tool(query);

    const std::string instance_directory =
        resolve_relative(m_profile.data_space_root, instance->relative_path);
    TavernLaunchSpec spec;
    spec.instance_id = instance->instance_id;
    spec.instance_directory = path_from_utf8(instance_directory);
    spec.executable = node.executable;
    // The official entry is invoked directly; the working directory is the
    // instance itself, so a relative data root resolves the same way the official
    // start script expects.
    spec.arguments = {instance->entry_relative_path.empty() ? std::string("server.js")
                                                            : instance->entry_relative_path};
    spec.entry_relative_path = instance->entry_relative_path;
    spec.port = port == 0 ? instance_port(m_profile) : port;
    if (!instance->data_relative_path.empty()) {
        if (!is_safe_relative_path(instance->data_relative_path)) {
            return QStringLiteral("活动酒馆资料根路径无效，无法安全准备运行。");
        }
        spec.data_directory = path_from_utf8(resolve_relative(
            m_profile.data_space_root, instance->data_relative_path));
    }
    if (m_runner->busy() || m_runner->maintenance()) return QStringLiteral("实例操作或维护进行中，请完成后再更换配置。");
    m_runner->set_spec(spec, true);
    return node.ok() ? QString()
                     : QStringLiteral("未找到 Node.js，实例状态仍可核对，但无法启动。");
}

ReconciledRun MainWindow::recoverRunIntent() {
    return m_runner->recover();
}

void MainWindow::buildUi() {
    const Theme& theme = Theme::instance();

    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setChildrenCollapsible(false);
    m_splitter->setHandleWidth(theme.scaled(3.0));

    m_sidebar = new SidebarNav(m_splitter);
    m_sidebar->addItem(Icon::kTavern, QStringLiteral("酒馆"));
    m_sidebar->addItem(Icon::kInstall, QStringLiteral("安装"));
    m_sidebar->addItem(Icon::kSync, QStringLiteral("同步"));
    m_sidebar->addItem(Icon::kSettings, QStringLiteral("设置"));
    m_sidebar->addItem(Icon::kLogs, QStringLiteral("日志"));
    connect(m_sidebar, &SidebarNav::currentChanged, this, [this](int index) {
        if (index == m_stack->currentIndex()) {
            return;
        }
        switchToPage(index, true);
    });
    connect(m_sidebar, &SidebarNav::connectionCheckRequested, this, [this] {
        m_sidebar->setConnection(QStringLiteral("检测中…"), StatusPill::Tone::kInfo);
        QTimer::singleShot(600, this, [this] { refreshConnectionStatus(); });
    });
    m_splitter->addWidget(m_sidebar);

    auto* rightColumn = new QWidget(m_splitter);
    auto* rightLayout = new QVBoxLayout(rightColumn);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(0);

    m_toolbar = new ContextToolbar(rightColumn);
    connect(m_toolbar, &ContextToolbar::demoDataRequested, this, [this] {
        loadDemoData(true);
        showPageByKey(QStringLiteral("sync"));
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
    m_settings = new SettingsPage(m_stack);
    m_logs = new LogsPage(m_stack);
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
                            QStringLiteral("已取消：清理自己创建的进程，未写入业务状态"),
                            QStringLiteral("任务 %1 已取消。\n未修改任何目录内容；可恢复阶段已保留。")
                                .arg(id));
    });
    rightLayout->addWidget(m_tasks);

    m_splitter->addWidget(rightColumn);
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 1);
    m_splitter->setSizes({theme.sidebarWidth(), theme.scaled(1000.0)});
    setCentralWidget(m_splitter);

    m_pageFade = new SpringAnimator(this);
    connect(m_pageFade, &SpringAnimator::valueChanged, this, [this](double value) {
        if (m_pageEffect != nullptr) {
            m_pageEffect->setOpacity(std::clamp(value, 0.0, 1.0));
        }
    });
    connect(m_pageFade, &SpringAnimator::finished, this, [this] {
        if (m_pageEffect != nullptr && m_pageEffect->opacity() > 0.99) {
            QWidget* page = m_stack->currentWidget();
            m_pageEffect = nullptr;
            if (page != nullptr) {
                // Removing the effect returns the page to plain painting.
                page->setGraphicsEffect(nullptr);
            }
        }
    });

    // Keyboard navigation: page shortcuts, task area, appearance and search.
    for (int i = 0; i < m_pages.size(); ++i) {
        auto* shortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(i + 1)), this);
        connect(shortcut, &QShortcut::activated, this, [this, i] {
            switchToPage(i, true);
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
    connect(page, &Page::setupRequested, this, &MainWindow::openSetupDialog);
    if (auto* tavern = qobject_cast<TavernPage*>(page)) {
        // The page reads the runner state; the task entry is reported by the task
        // controller, so the old preview hook is kept only for the demo path.
        tavern->setRunner(m_runner);
        connect(tavern, &TavernPage::openServiceRequested, this, [](const QString& url) {
            if (!verification::network_allowed()) return;
            QDesktopServices::openUrl(QUrl(url));
        });
    } else if (auto* install = qobject_cast<InstallPage*>(page)) {
        install->setControllers(m_taskController, m_installController);
        install->setRunner(m_runner);
        connect(install, &InstallPage::profileSaveRequested, this,
                [this, install](const Profile& profile) {
                    const bool stored = saveProfile(profile);
                    install->confirmFirstInstallProfileStored(
                        stored, stored ? QString() : m_settings->profileSaveError());
                });
    } else if (auto* settings = qobject_cast<SettingsPage*>(page)) {
        connect(settings, &SettingsPage::profileSaveRequested, this,
                [this](const Profile& profile) {
                    if (saveProfile(profile)) m_install->confirmFirstInstallProfileStored(true);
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
    m_toolbar->setPage(page->pageTitle(), page->pageSubtitle());
    m_toolbar->setPrimaryAction(page->primaryAction());
    m_toolbar->setSecondaryActions(page->secondaryActions());
}

void MainWindow::switchToPage(int index, bool animate) {
    if (index < 0 || index >= m_pages.size()) {
        return;
    }
    const Theme& theme = Theme::instance();
    if (QWidget* previous = m_stack->currentWidget()) {
        if (previous->graphicsEffect() != nullptr) {
            // Drop any fade that was still running so the page paints plainly.
            QWidget* stillPrevious = previous;
            m_pageEffect = nullptr;
            stillPrevious->setGraphicsEffect(nullptr);
        }
    }
    m_stack->setCurrentIndex(index);
    applyPageContext(index);
    // Paint the new page before scheduling any activation work. Never make it
    // completely transparent while a page is preparing its content.
    QTimer::singleShot(0, this, [this, index] {
        if (m_stack->currentIndex() == index) pageAt(index)->activate();
    });
    if (m_sidebar->currentIndex() != index) m_sidebar->setCurrentIndex(index);
    if (!animationEnabled() || !animate) return;
    QWidget* page = m_stack->currentWidget();
    m_pageEffect = new QGraphicsOpacityEffect(page);
    m_pageEffect->setOpacity(0.85);
    page->setGraphicsEffect(m_pageEffect);
    m_pageFade->setResponse(theme.tokens().motionPageFade);
    m_pageFade->setDampingRatio(theme.tokens().dampingDefault);
    m_pageFade->setImmediate(false);
    m_pageFade->jumpTo(0.85);
    m_pageFade->animateTo(1.0);
    if (m_sidebar->currentIndex() != index) {
        m_sidebar->setCurrentIndex(index);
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
            m_sidebar->setCurrentIndex(i);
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

void MainWindow::openSetupDialog() {
    if (m_recoveryJob) return;
    SetupDialog dialog(this);
    dialog.setProfileFile(m_profileFile);
    connect(&dialog, &SetupDialog::profileCommitRequested, this,
            [this, guarded = QPointer<SetupDialog>(&dialog)](const Profile& profile, quint64 generation) {
        if (!guarded || !guarded->profileCommitPending(generation)) return;
        if (m_recoveryJob || m_setupCommitGeneration) {
            guarded->confirmProfileCommit(generation, false, QStringLiteral("另一项恢复或设置提交尚未结束。")); return;
        }
        m_setupCommitDialog = guarded; m_setupCommitGeneration = generation;
        if (saveProfile(profile)) { finishSetupCommit(true); return; }
        if (m_recoveryJob) m_setupRecoveryGeneration = m_recoveryJob->generation();
        else finishSetupCommit(false, QStringLiteral("档案未提交，请检查实例状态和资料空间。"));
    });
    connect(&dialog, &SetupDialog::profileCommitCancelled, this, [this, guarded = QPointer<SetupDialog>(&dialog)](quint64 generation) {
        if (guarded == m_setupCommitDialog && generation == m_setupCommitGeneration && m_recoveryJob) m_recoveryJob->cancel();
    });
    connect(&dialog, &SetupDialog::completed, this, [this](const QString& path) {
        if (AppSettings::instance().profileOrigin() == QLatin1String("github")) {
            m_install->beginFirstInstall(path);
            showPageByKey(QStringLiteral("install"));
            return;
        }
        // Existing/peer completion follows successful publication, never reread an old profile.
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
    dialog.exec();
}

void MainWindow::openOnboardingIfNeeded() {
    if (m_recoveryJob) { m_onboardingAfterRecovery = true; return; }
    if (!AppSettings::instance().onboardingCompleted()) {
        if (m_installController->pending_request()) {
            showPageByKey(QStringLiteral("install"));
            return;
        }
        if (AppSettings::instance().profileOrigin() == QLatin1String("github") &&
            !AppSettings::instance().profilePath().trimmed().isEmpty()) {
            m_install->beginFirstInstall(AppSettings::instance().profilePath());
            showPageByKey(QStringLiteral("install"));
            return;
        }
        if (AppSettings::instance().profileOrigin() == QLatin1String("peer")) {
            if (m_profile.data_space_root.empty() && !reloadProfile()) {
                if (m_recoveryJob) m_onboardingAfterRecovery = true;
                return;
            }
            const TavernInstance* active = m_profile.active_instance();
            if (active != nullptr) {
                const QString instancePath = QDir::toNativeSeparators(QString::fromStdString(
                    resolve_relative(m_profile.data_space_root, active->relative_path)));
                m_install->beginPeerInstall(instancePath);
                showPageByKey(QStringLiteral("install"));
                return;
            }
        }
        openSetupDialog();
    }
}

void MainWindow::refreshProfileFooter() {
    const AppSettings& settings = AppSettings::instance();
    if (m_profile.data_space_root.empty()) {
        m_sidebar->setProfile(settings.profileName(), settings.profilePath());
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
        // The connection state lives in one fixed place: the sidebar footer. The
        // page context strip repeats it only where the page needs it.
        m_sidebar->setConnection(native, tone);
        m_sync->setConnectionState(native, tone); return;
    }
    const AppSettings& settings = AppSettings::instance();
    const QString state = settings.connectionState();
    // The sync page names its own connection state: with a peer directory chosen
    // it runs the local two-directory case, which is not "connected" yet.
    const bool peerConfigured = m_sync != nullptr && !m_sync->peerRoot().isEmpty();
    if (state == QLatin1String("connected")) {
        m_sidebar->setConnection(QStringLiteral("已连接"), StatusPill::Tone::kSuccess);
        m_sync->setConnectionState(QStringLiteral("已连接"), StatusPill::Tone::kSuccess);
    } else if (state == QLatin1String("unpaired")) {
        m_sidebar->setConnection(QStringLiteral("等待允许连接"), StatusPill::Tone::kWarning);
        m_sync->setConnectionState(QStringLiteral("等待允许连接"), StatusPill::Tone::kWarning);
    } else {
        // The connection strip states the business connection only; the single
        // preview entry in the toolbar states whether preview data is loaded.
        m_sidebar->setConnection(QStringLiteral("未连接"), StatusPill::Tone::kNeutral);
        m_sync->setConnectionState(peerConfigured ? QStringLiteral("本机对端目录")
                                                  : QStringLiteral("未连接"),
                                   peerConfigured ? StatusPill::Tone::kInfo
                                                  : StatusPill::Tone::kNeutral);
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
                QStringLiteral("任务 %1 完成（样机）。\n\n结果入口示例：\n"
                               "  目标：data/default-user/characters/白鹭与旧书店/白鹭与旧书店.png\n"
                               "  暂存：build/evidence/desktop/staging\n"
                               "  说明：真实任务在 P2/P3 接入后由平台适配器返回结果。\n"
                               "  路径与错误信息可以选择并复制。")
                    .arg(id));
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

void MainWindow::closeEvent(QCloseEvent* event) {
    if (m_recoveryJob && !m_recoveryCloseDrained) {
        m_closeAfterRecovery = true;
        m_recoveryJob->cancel();
        if (m_recoveryJob->done()) pollRecovery();
        else m_recoveryTimer->start();
        event->ignore();
        return;
    }
    // Invalidate deferred stop -> install / restart continuations before any
    // worker can complete. The controller may not have started yet.
    if (m_install) m_install->cancelForWindowClose();
    if (m_installController && m_installController->running()) {
        if (!m_closeAfterInstall) {
            m_closeAfterInstall = true;
            connect(m_installController, &InstallController::finished, this,
                    [this](const InstallOutcome&) { QTimer::singleShot(0, this, &QWidget::close); });
        }
        m_installController->cancel();
        event->ignore();
        return;
    }
    // Explicit exit stops application-managed work. Never end a foreign
    // listener; a managed process with a failed prior stop still needs a retry.
    for (QTimer* timer : m_taskTimers) {
        timer->stop();
    }
    if (m_taskController != nullptr && m_taskController->busy()) {
        m_taskController->request_cancel(m_taskController->active_task_id());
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
                        QTimer::singleShot(0, this, &QWidget::close);
                    } else if (m_install) {
                        // Keep the window usable after a failed stop. Another
                        // close retries while the managed process is still live.
                        m_install->resumeAfterCancelledClose();
                        auto* message = new QMessageBox(QMessageBox::Warning,
                            QStringLiteral("酒馆尚未安全停止"),
                            error + QStringLiteral("\n窗口已保持打开。请检查运行状态，再次关闭窗口会重新尝试停止。"),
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
    event->accept();
}

}  // namespace stsync::desktop
