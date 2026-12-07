#pragma once

#include <QMainWindow>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <string>

#include "app/spring.hpp"
#include "engine/profile.hpp"
#include "engine/profile_store.hpp"
#include "pages/install_page.hpp"
#include "pages/logs_page.hpp"
#include "pages/page.hpp"
#include "pages/settings_page.hpp"
#include "pages/sync_page.hpp"
#include "pages/tavern_page.hpp"
#include "runtime/install_controller.hpp"
#include "runtime/sync_controller.hpp"
#include "runtime/tavern_runner.hpp"
#include "runtime/task_controller.hpp"
#include "widgets/context_toolbar.hpp"
#include "widgets/nav_sidebar.hpp"
#include "widgets/task_center.hpp"
#include "widgets/toast_host.hpp"

class QGraphicsOpacityEffect;
class QDialog;
class QSplitter;
class QStackedWidget;
class QTimer;

namespace stsync::desktop {
class NativeConnectionCoordinator;

// Main window: left navigation with the fixed profile and connection footer,
// the context toolbar with a light fade, an immediately readable page stack, and the
// expandable bottom task area.
//
// The window is also the owner of the directory profile: it is the only writer,
// so a page requests a save instead of touching the file, and every page receives
// the same loaded profile. It owns the task controller, the tavern runner and the
// install controller, and turns their signals into task area entries.
class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr, const QString& profile_file = QString());

    ~MainWindow() override;

    void showPageByKey(const QString& key);
    void loadDemoData(bool load);
    void openSetupDialog();
    void openSetupDialogForBranch(int branch);
    void openOnboardingIfNeeded(bool allowDialog = true);

    // Replaces the profile file the window loads and writes. Used by the
    // verification entries so a check run never touches the user's own profile.
    void setProfileFile(const QString& path);
    QString profileFile() const;

    // Preview tasks keep the task area exercised without claiming real results.
    void enqueuePreviewTask(const QString& id, const QString& title, const QString& detail);

    // Hooks used by the interactive check run.
    SidebarNav* sidebar() const { return m_sidebar; }
    ContextToolbar* toolbar() const { return m_toolbar; }
    TaskCenter* taskCenter() const { return m_tasks; }
    QStackedWidget* pageStack() const { return m_stack; }
    QSplitter* splitter() const { return m_splitter; }
    int pageCount() const;
    Page* pageAt(int index) const;
    int currentPageIndex() const;
    TavernPage* tavernPage() const { return m_tavern; }
    InstallPage* installPage() const { return m_install; }
    SyncPage* syncPage() const { return m_sync; }
    SettingsPage* settingsPage() const { return m_settings; }
    LogsPage* logsPage() const { return m_logs; }

    // Profile and controllers, for the check and verification entries.
    const Profile& profile() const { return m_profile; }
    bool reloadProfile();
    // Validates and stores `profile`; a refusal keeps the previous profile and
    // reports the reason through the settings page.
    bool saveProfile(const Profile& profile);
    TaskController* taskController() const { return m_taskController; }
    InstallController* installController() const { return m_installController; }
    TavernRunner* tavernRunner() const { return m_runner; }
    SyncController* syncController() const { return m_syncController; }
    NativeConnectionCoordinator* connectionCoordinator() const { return m_connections; }

    // Read-only transaction inspection. Unfinished records remain untouched and
    // block activation until an independently protected recovery resolves them.
    QStringList recoverSyncTransactions();

    // Preparation of the runner from the active instance: the caller decides which
    // executable and port to use. `status` describes what was prepared.
    QString prepareRunnerForActiveInstance(const QString& node_executable, quint16 port, bool managed = false);
    // Runs the stored run intent against what is actually running.
    ReconciledRun recoverRunIntent();

    void switchToPage(int index, bool animate);
    void cycleTheme();
    void refreshProfileFooter();
    // Runs the current page's primary action (Ctrl+R), so the keyboard reaches
    // the same action as the visible button.
    void activatePrimaryAction();

signals:
    void pageActivationProfiled(int index, qint64 nanoseconds);
    void shutdownAccepted();
    void shutdownBlocked();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildUi();
    bool onboardingReady() const;
    void refreshOnboardingUi();
    bool animationEnabled() const;
    void applyPageContext(int index);
    void refreshConnectionStatus();
    void updateTaskProgress(const QString& id, int progress);
    void registerPage(Page* page);
    void applyProfileToPages();
    bool activateProfile(const Profile& candidate, bool save, const QString& profileFile = QString());
    void publishRecoveryNotes(const QStringList& notes);
    void wireTaskController();
    void wireInstallController();
    void queueShutdownRetry();
    void cancelShutdown();

    QSplitter* m_splitter = nullptr;
    SidebarNav* m_sidebar = nullptr;
    ContextToolbar* m_toolbar = nullptr;
    QStackedWidget* m_stack = nullptr;
    TaskCenter* m_tasks = nullptr;
    ToastHost* m_toasts = nullptr;

    TavernPage* m_tavern = nullptr;
    InstallPage* m_install = nullptr;
    SyncPage* m_sync = nullptr;
    SettingsPage* m_settings = nullptr;
    LogsPage* m_logs = nullptr;
    QVector<Page*> m_pages;

    Profile m_profile;
    std::unique_ptr<ProfileStore> m_profileStore;
    QString m_profileFile;
    QString m_profileLoadError;

    bool m_shutdownInProgress{false};
    bool m_nativeShutdownPollPending{false};
    quint64 m_shutdownGeneration{0};
    bool m_closeAfterInstall{false};
    bool m_closeAfterRunner{false};
    bool m_closeAfterSync{false};
    bool m_closeAfterTask{false};
    bool m_runnerCloseConnected{false};
    TaskController* m_taskController = nullptr;
    InstallController* m_installController = nullptr;
    TavernRunner* m_runner = nullptr;
    SyncController* m_syncController = nullptr;
    NativeConnectionCoordinator* m_connections = nullptr;
    // Only a fully checked and published root may skip the activation scan.
    QString m_checkedDataSpace;
    bool m_profileActivationInProgress{false};

    quint64 m_pageActivationGeneration{0};
    SpringAnimator* m_pageFade = nullptr;
    QGraphicsOpacityEffect* m_pageEffect = nullptr;
    QVector<QTimer*> m_taskTimers;
    bool m_demoLoaded = false;
    QPointer<QDialog> m_setupDialog;
};

}  // namespace stsync::desktop
