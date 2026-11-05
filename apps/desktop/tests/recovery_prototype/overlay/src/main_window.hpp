#pragma once

#include <QMainWindow>
#include <QByteArray>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>
#include <string>

#include "app/spring.hpp"
#include "engine/recovery_job.hpp"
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

class QGraphicsOpacityEffect;
class QSplitter;
class QStackedWidget;
class QTimer;
class QPushButton;

namespace stsync::desktop {
class SetupDialog;

// Main window: left navigation with the fixed profile and connection footer,
// the context toolbar, the page stack with a light fade between pages, and the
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
    bool requestRecovery(const QString& root);
    bool retryRecovery();
    void showRecoveryDiagnostics();
    void openOnboardingIfNeeded();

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

    // Starts asynchronous transaction recovery. Returns only the latest notes;
    // callers needing completion observe recoveryPending/recoveryNotes. Writes
    // remain blocked until a consistent result is published on the GUI thread.
    QStringList recoverSyncTransactions();
    bool recoveryPending() const { return m_recoveryJob && m_recoveryJob->running(); }
    QStringList recoveryNotes() const { return m_recoveryNotes; }

    // Preparation of the runner from the active instance: the caller decides which
    // executable and port to use. `status` describes what was prepared.
    QString prepareRunnerForActiveInstance(const QString& node_executable, quint16 port);
    // Runs the stored run intent against what is actually running.
    ReconciledRun recoverRunIntent();

    void switchToPage(int index, bool animate);
    void cycleTheme();
    void refreshProfileFooter();
    // Runs the current page's primary action (Ctrl+R), so the keyboard reaches
    // the same action as the visible button.
    void activatePrimaryAction();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildUi();
    bool stageRecoveredProfile(const Profile& candidate, bool save_after);
    void pollRecovery();
    void finishSetupCommit(bool success, const QString& error = {});
    void setRecoveryBlockedUi(bool blocked);
    bool animationEnabled() const;
    void applyPageContext(int index);
    void refreshConnectionStatus();
    void updateTaskProgress(const QString& id, int progress);
    void registerPage(Page* page);
    void applyProfileToPages();
    void wireTaskController();
    void wireInstallController();

    QSplitter* m_splitter = nullptr;
    SidebarNav* m_sidebar = nullptr;
    ContextToolbar* m_toolbar = nullptr;
    QStackedWidget* m_stack = nullptr;
    TaskCenter* m_tasks = nullptr;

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

    bool m_closeAfterInstall{false};
    bool m_closeAfterRunner{false};
    bool m_runnerCloseConnected{false};
    bool m_runnerReconfigurePending{false};
    TaskController* m_taskController = nullptr;
    InstallController* m_installController = nullptr;
    TavernRunner* m_runner = nullptr;
    SyncController* m_syncController = nullptr;
    // Data space whose unfinished transactions were already recovered, so the
    // recovery pass runs once per loaded profile instead of once per reload.
    QString m_recoveredDataSpace;
    std::unique_ptr<RecoveryJob> m_recoveryJob;
    Profile m_pendingRecoveryProfile;
    QString m_pendingProfileFile;
    QByteArray m_recoveryProfileBaseline;
    bool m_recoveryProfileExisted{false};
    bool m_recoverySaveAfter{false};
    bool m_closeAfterRecovery{false};
    bool m_recoveryCloseDrained{false};
    bool m_onboardingAfterRecovery{false};
    QTimer* m_recoveryTimer{nullptr};
    QPushButton* m_recoveryDetails{nullptr};
    QPushButton* m_recoveryRetry{nullptr};
    QPushButton* m_recoveryExit{nullptr};
    QStringList m_recoveryNotes;
    QPointer<SetupDialog> m_setupCommitDialog;
    quint64 m_setupCommitGeneration{0};
    std::uint64_t m_setupRecoveryGeneration{0};

    SpringAnimator* m_pageFade = nullptr;
    QGraphicsOpacityEffect* m_pageEffect = nullptr;
    QVector<QTimer*> m_taskTimers;
    bool m_demoLoaded = false;
};

}  // namespace stsync::desktop
