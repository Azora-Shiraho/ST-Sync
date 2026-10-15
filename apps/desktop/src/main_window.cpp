#include "main_window.hpp"

#include <QCloseEvent>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "onboarding/setup_dialog.hpp"

namespace stsync::desktop {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle(QStringLiteral("ST-Sync 电脑端 · P1 界面样机"));
    const Theme& theme = Theme::instance();
    setMinimumSize(theme.scaled(940.0), theme.scaled(620.0));
    resize(theme.scaled(1200.0), theme.scaled(800.0));
    buildUi();
}

void MainWindow::buildUi() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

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
    m_toolbar->setFixedHeight(theme.scaled(t.toolbarHeight));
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
    m_splitter->setSizes({theme.scaled(t.sidebarWidth), theme.scaled(1000.0)});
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
        const ThemeTokens& tokens = current.tokens();
        m_toolbar->setFixedHeight(current.scaled(tokens.toolbarHeight));
        m_splitter->setHandleWidth(current.scaled(3.0));
        m_splitter->setSizes({current.scaled(tokens.sidebarWidth),
                              qMax(current.scaled(400.0), width() - current.scaled(tokens.sidebarWidth))});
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
        connect(tavern, &TavernPage::taskRequested, this, &MainWindow::enqueuePreviewTask);
    } else if (auto* install = qobject_cast<InstallPage*>(page)) {
        connect(install, &InstallPage::taskRequested, this, &MainWindow::enqueuePreviewTask);
    } else if (auto* sync = qobject_cast<SyncPage*>(page)) {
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
    if (!animationEnabled() || !animate) {
        pageAt(index)->activate();
        return;
    }
    QWidget* page = m_stack->currentWidget();
    m_pageEffect = new QGraphicsOpacityEffect(page);
    m_pageEffect->setOpacity(0.0);
    page->setGraphicsEffect(m_pageEffect);
    m_pageFade->setResponse(theme.tokens().motionPageFade);
    m_pageFade->setDampingRatio(theme.tokens().dampingDefault);
    m_pageFade->setImmediate(false);
    m_pageFade->jumpTo(0.0);
    m_pageFade->animateTo(1.0);
    pageAt(index)->activate();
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
    connect(&dialog, &SetupDialog::completed, this, [this](const QString&) {
        refreshProfileFooter();
        m_settings->activate();
        m_install->activate();
        m_tavern->activate();
    });
    dialog.exec();
}

void MainWindow::openOnboardingIfNeeded() {
    if (!AppSettings::instance().onboardingCompleted()) {
        openSetupDialog();
    }
}

void MainWindow::refreshProfileFooter() {
    const AppSettings& settings = AppSettings::instance();
    m_sidebar->setProfile(settings.profileName(), settings.profilePath());
}

void MainWindow::refreshConnectionStatus() {
    const AppSettings& settings = AppSettings::instance();
    const QString state = settings.connectionState();
    if (state == QLatin1String("connected")) {
        m_sidebar->setConnection(QStringLiteral("已连接"), StatusPill::Tone::kSuccess);
        m_toolbar->setConnectionSummary(QStringLiteral("已连接"), StatusPill::Tone::kSuccess);
    } else if (state == QLatin1String("unpaired")) {
        m_sidebar->setConnection(QStringLiteral("未配对"), StatusPill::Tone::kWarning);
        m_toolbar->setConnectionSummary(QStringLiteral("未配对"), StatusPill::Tone::kWarning);
    } else {
        m_sidebar->setConnection(m_demoLoaded ? QStringLiteral("预览数据") : QStringLiteral("未连接"),
                                 m_demoLoaded ? StatusPill::Tone::kWarning : StatusPill::Tone::kNeutral);
        m_toolbar->setConnectionSummary(m_demoLoaded ? QStringLiteral("预览数据")
                                                     : QStringLiteral("未连接"),
                                        m_demoLoaded ? StatusPill::Tone::kWarning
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

void MainWindow::closeEvent(QCloseEvent* event) {
    // Explicit exit stops application-managed preview tasks.
    for (QTimer* timer : m_taskTimers) {
        timer->stop();
    }
    event->accept();
}

}  // namespace stsync::desktop