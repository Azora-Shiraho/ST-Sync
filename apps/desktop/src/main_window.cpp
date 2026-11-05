#include "main_window.hpp"

#include <QCloseEvent>
#include <QApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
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
#include "pages/native_connection_dialog.hpp"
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
    m_connections = new NativeConnectionCoordinator(*this, this);
    buildUi();
    m_sync->setConnectionCoordinator(m_connections);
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
    if (path.isEmpty() || path == m_profileFile) {
        return;
    }
    m_profileFile = path;
    m_profileStore = std::make_unique<ProfileStore>(path_from_utf8(path.toStdString()));
    reloadProfile();
}

QString MainWindow::profileFile() const {
    return m_profileFile;
}

bool MainWindow::reloadProfile() {
    m_profileLoadError.clear();
    if (m_profileStore != nullptr) {
        StoreResult error;
        const std::optional<LoadedProfile> loaded = m_profileStore->load(&error);
        if (loaded.has_value()) {
            m_profile = loaded->profile;
            if (!loaded->issues.empty()) {
                m_profileLoadError = QString::fromStdString(loaded->issues.front());
            }
        } else {
            m_profile = Profile{};
            if (error.message.empty()) {
                m_profileLoadError = QStringLiteral("尚未保存目录档案。");
            } else {
                m_profileLoadError = QString::fromStdString(error.message);
            }
        }
    }
    applyProfileToPages();
    if (!m_profileLoadError.isEmpty()) {
        m_settings->setProfileSaveError(m_profileLoadError);
    }
    // The sync controller follows the loaded data space, and the unfinished
    // transactions of that space are recovered before any new task can write.
    const QString dataSpace = QString::fromStdString(m_profile.data_space_root);
    if (m_syncController != nullptr) {
        m_syncController->set_data_space(dataSpace);
        if (!dataSpace.isEmpty() && dataSpace != m_recoveredDataSpace) {
            recoverSyncTransactions();
        }
    }
    refreshProfileFooter();
    return !m_profile.data_space_root.empty();
}

QStringList MainWindow::recoverSyncTransactions() {
    if (m_syncController == nullptr) {
        return {};
    }
    const QString dataSpace = QString::fromStdString(m_profile.data_space_root);
    m_syncController->set_data_space(dataSpace);
    m_recoveredDataSpace = dataSpace;
    QStringList notes = m_syncController->recover_pending();
    const std::vector<DeploymentReceipt> deployment_recovery =
        recover_pending_deployments(path_from_utf8(dataSpace.toStdString()));
    for (const DeploymentReceipt& receipt : deployment_recovery) {
        if (receipt.status == DeploymentStatus::kRecovered) {
            notes.append(QStringLiteral(
                "上次资料写入事务已恢复核对。该任务仍未计为同步完成；请重新接收文件、核对目标后再同步。"));
        } else {
            notes.append(QStringLiteral(
                "上次资料写入需要人工核对。暂存仍保留；请查看同步页面的恢复提示并检查开发诊断。"));
        }
    }
    if (m_sync != nullptr) {
        m_sync->setRecoveryNotes(notes);
    }
    if (m_logs != nullptr && !notes.isEmpty()) {
        const QString stamp =
            QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        QStringList lines;
        lines.reserve(notes.size());
        for (const QString& note : notes) {
            // Long recovery reports are logged as warnings: they need a human.
            const bool needsAttention = note.contains(QStringLiteral("需要人工处理"));
            lines.append(QStringLiteral("[%1] [%2] [同步] %3")
                             .arg(stamp, needsAttention ? QStringLiteral("警告")
                                                        : QStringLiteral("信息"),
                                  note.trimmed()));
        }
        m_logs->appendLines(lines, true);
    }
    return notes;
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
    const StoreResult result = m_profileStore->save(profile);
    if (!result.ok) {
        m_settings->setProfileSaveError(QString::fromStdString(result.message));
        return false;
    }
    m_profile = profile;
    m_settings->setProfileSaveError(QString());
    applyProfileToPages();
    refreshProfileFooter();
    return true;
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
    SetupDialog dialog(this);
    dialog.setConnectionCoordinator(m_connections);
    // The dialog writes the same profile file the window owns, so a takeover
    // performed during first-run setup is visible here without a second copy.
    dialog.setProfileFile(m_profileFile);
    connect(&dialog, &SetupDialog::profileStored, this,
            [this](const Profile& profile) { saveProfile(profile); });
    connect(&dialog, &SetupDialog::completed, this, [this](const QString& path) {
        if (AppSettings::instance().profileOrigin() == QLatin1String("github")) {
            m_install->beginFirstInstall(path);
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
    dialog.exec();
}

void MainWindow::openOnboardingIfNeeded() {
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
    event->accept();
    m_shutdownInProgress = false;
    ++m_shutdownGeneration;
    emit shutdownAccepted();
}

}  // namespace stsync::desktop
