#pragma once

#include <QString>
#include <QVector>

#include <cstdint>

#include "engine/archive_package.hpp"
#include "engine/install_plan.hpp"
#include "engine/profile.hpp"
#include "engine/tavern_config.hpp"
#include "pages/page.hpp"
#include "runtime/task_controller.hpp"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QSpinBox;
class QStackedWidget;

namespace stsync::desktop {

class InstallController;
class TavernRunner;

// One row of the install stage list: the stage, its state pill and the detail the
// controller reported for it.
struct InstallStepRow {
    InstallStage stage{InstallStage::kDetectDirectory};
    QLabel* detail = nullptr;
    StatusPill* pill = nullptr;
};

// Install page: directory and install method, source and version, and the real
// install stages.
//
// The steps are driven by InstallController, which runs the plan built by the
// frozen engine rules: missing tools become blockers instead of failed commands,
// a cancel ends the process tree the task started, and a failure names its stage
// and whether that stage can be run again. Nothing that has not passed its gate is
// presented as available.
class InstallPage : public Page {
    Q_OBJECT

public:
    explicit InstallPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QString(); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("install"); }
    QWidget* primaryAction() override { return hasInstallationContext() ? m_installButton : nullptr; }
    bool primaryActionInContent() const override { return true; }
    void activate() override;

    // Window wiring: the profile describes the material space, the controllers
    // perform the work. InstallController also needs a TaskController.
    void setProfile(const stsync::desktop::Profile& profile);
    void setControllers(TaskController* tasks, InstallController* install);
    void setRunner(TavernRunner* runner);
    void cancelForWindowClose();
    void resumeAfterCancelledClose() { m_closing = false; refresh(); }
    void beginFirstInstall(const QString& data_space_root);
    void beginPeerInstall(const QString& instance_directory);
    void beginArchiveInstall(const QString& archive_file = QString(),
                             const QString& install_root = QString());
    void beginUpdateExisting();
    void beginReconfigure();
    void confirmFirstInstallProfileStored(bool stored, const QString& error = QString());

    // Read-only hooks for the interactive check run.
    bool installRunning() const { return m_running; }
    int blockedCount() const { return m_blockedCount; }
    QString blockersText() const { return m_blockersText; }
    QString planSummary() const { return m_planSummary; }
    // Index into install_stage_order(), -1 when no stage failed or can be resumed.
    int failedStageIndex() const { return m_failedStage; }
    int resumableStageIndex() const { return m_resumableStage; }
    InstallSource selectedSource() const;

signals:
    void setupContextChanged();
    // Reserved for the window's task area; real stages come from the controller.
    void taskRequested(const QString& id, const QString& title, const QString& detail);
    // The window owns the single profile writer.
    void profileSaveRequested(const stsync::desktop::Profile& profile);
    // Navigate to Settings -> Network & download source.
    void networkSettingsRequested();
    // Open the in-window wizard to replace or reinstall SillyTavern.
    void replaceTavernRequested();

private:
    void buildRuntimeCard(QWidget* container, QVBoxLayout* content);
    void refreshRuntimeTools();
    void startPrepareMissingTools();
    void buildLockedCard(QWidget* container, QVBoxLayout* content);
    void buildConfigEntryCard(QWidget* container, QVBoxLayout* content);
    void buildConfigSubpage();
    void openConfigSubpage();
    void showRootView();
    std::filesystem::path activeConfigYamlPath() const;
    void loadConfigIntoUi();
    void saveVisualConfig();
    void saveRawConfig();
    void triggerRestartAfterConfig();
    void buildReconfigureCard(QWidget* container, QVBoxLayout* content);
    void chooseFolder();
    void chooseArchiveFile();
    void inspectSelectedArchive();
    bool isArchiveMode() const;
    void startArchiveImport();
    void startLockedUpdate();
    void beginCreateBackup();
    void runCreateBackupFlow();
    void startInstall();
    void startPreparedInstall(const InstallRequest& request, const QString& native_root);
    void cancelInstall();
    void refresh();
    bool hasInstallationContext() const;
    bool isLockedView() const;
    void resetStepStates();
    void setStepState(int index, TaskStageState state, const QString& detail);
    void setBlockers(const InstallPlan& plan);
    void handleFinished(bool ok, bool cancelled, const QString& error, InstallStage failed_stage,
                        const TavernInstance& instance, const std::string& commit,
                        const std::string& version, bool dependencies_ready);
    void showStageDetail(const QString& stage_id, const QString& detail);
    int index_for_stage_id(const QString& stage_id) const;
    void updateSourceVisibility();
    QString restoreServiceAfterMaintenance(bool updateSucceeded);

    QStackedWidget* m_stack = nullptr;
    QWidget* m_rootView = nullptr;
    QWidget* m_configView = nullptr;
    QWidget* m_configEntryCard = nullptr;

    // 管理 › 酒馆配置 (config.yaml) editor widgets
    SegmentedControl* m_cfgModeSwitch = nullptr;
    QStackedWidget* m_cfgModeStack = nullptr;
    Label* m_configPathLabel = nullptr;

    // 1. 扩展与插件
    Switch* m_cfgExtensionsEnabled = nullptr;
    Switch* m_cfgExtensionsAutoUpdate = nullptr;
    Switch* m_cfgExtensionsModelsAutoDownload = nullptr;
    Switch* m_cfgEnableServerPlugins = nullptr;
    Switch* m_cfgEnableServerPluginsAutoUpdate = nullptr;
    SegmentedControl* m_cfgGitBackend = nullptr;

    // 2. 访问与网络
    QSpinBox* m_cfgPort = nullptr;
    Switch* m_cfgListen = nullptr;
    Switch* m_cfgBrowserLaunchEnabled = nullptr;
    Switch* m_cfgEnableKeepAlive = nullptr;
    Switch* m_cfgEnableCorsProxy = nullptr;
    Switch* m_cfgRequestProxyEnabled = nullptr;
    QWidget* m_cfgRequestProxyUrlRow = nullptr;
    QLineEdit* m_cfgRequestProxyUrl = nullptr;
    Switch* m_cfgSslEnabled = nullptr;
    QWidget* m_cfgSslCertRow = nullptr;
    QLineEdit* m_cfgSslCertPath = nullptr;
    QWidget* m_cfgSslKeyRow = nullptr;
    QLineEdit* m_cfgSslKeyPath = nullptr;

    // 3. 安全与账号
    Switch* m_cfgWhitelistMode = nullptr;
    Switch* m_cfgEnableForwardedWhitelist = nullptr;
    Switch* m_cfgBasicAuthMode = nullptr;
    QWidget* m_cfgBasicAuthUserRow = nullptr;
    QLineEdit* m_cfgBasicAuthUsername = nullptr;
    QWidget* m_cfgBasicAuthPassRow = nullptr;
    QLineEdit* m_cfgBasicAuthPassword = nullptr;
    Switch* m_cfgEnableUserAccounts = nullptr;
    Switch* m_cfgEnableDiscreetLogin = nullptr;
    QSpinBox* m_cfgSessionTimeout = nullptr;
    Switch* m_cfgAllowKeysExposure = nullptr;

    // 4. 性能与缩略图
    Switch* m_cfgLazyLoadCharacters = nullptr;
    Switch* m_cfgUseDiskCache = nullptr;
    QLineEdit* m_cfgMemoryCacheCapacity = nullptr;
    Switch* m_cfgRequestCompressionEnabled = nullptr;
    Switch* m_cfgThumbnailsEnabled = nullptr;
    QWidget* m_cfgThumbnailsQualityRow = nullptr;
    QSpinBox* m_cfgThumbnailsQuality = nullptr;
    QWidget* m_cfgThumbnailsFormatRow = nullptr;
    SegmentedControl* m_cfgThumbnailsFormat = nullptr;

    // 5. 自动备份
    Switch* m_cfgAllowFullDataBackup = nullptr;
    QSpinBox* m_cfgNumberOfBackups = nullptr;
    Switch* m_cfgChatBackupEnabled = nullptr;
    Switch* m_cfgChatBackupCheckIntegrity = nullptr;
    QSpinBox* m_cfgChatBackupMaxTotal = nullptr;

    // 6. AI 接口专项
    Switch* m_cfgClaudeSystemPromptCache = nullptr;
    QSpinBox* m_cfgClaudeCachingAtDepth = nullptr;
    Switch* m_cfgClaudeExtendedTtl = nullptr;
    Switch* m_cfgClaudeAdaptiveThinking = nullptr;
    SegmentedControl* m_cfgGeminiApiVersion = nullptr;
    Switch* m_cfgGeminiThoughtSignatures = nullptr;
    Switch* m_cfgGeminiSystemPromptCache = nullptr;
    Switch* m_cfgOpenAiRandomizeUserId = nullptr;
    Switch* m_cfgMistralEnablePrefix = nullptr;
    QSpinBox* m_cfgOllamaKeepAlive = nullptr;

    // 7. 日志与系统
    Switch* m_cfgLoggingAccessLog = nullptr;
    SegmentedControl* m_cfgLoggingMinLevel = nullptr;
    Switch* m_cfgSkipContentCheck = nullptr;
    Switch* m_cfgEnableDownloadableTokenizers = nullptr;

    // Raw YAML page
    QPlainTextEdit* m_cfgRawEdit = nullptr;
    Button* m_cfgSaveButton = nullptr;
    QWidget* m_cfgRestartBanner = nullptr;
    Button* m_cfgRestartButton = nullptr;
    TavernConfigValues m_cfgBaseline{};
    bool m_restartingAfterConfig = false;

    QWidget* m_lockedCard = nullptr;
    Label* m_lockedTitle = nullptr;
    Label* m_lockedSubtitle = nullptr;
    QWidget* m_lockedPathRow = nullptr;
    Label* m_lockedPathValue = nullptr;
    Label* m_lockedNetworkValue = nullptr;
    std::function<void(const QString&)> m_setNetworkTrailing;
    Button* m_updateButton = nullptr;
    QAbstractButton* m_createBackupButton = nullptr;
    QAbstractButton* m_reconfigureButton = nullptr;
    Button* m_lockedCancelButton = nullptr;

    QWidget* m_reconfigureCard = nullptr;
    Label* m_reconfigureTitle = nullptr;
    QWidget* m_networkSummaryRow = nullptr;
    Label* m_reconfigureNetworkValue = nullptr;
    Button* m_cancelReconfigureButton = nullptr;

    std::optional<bool> m_presentedContext;
    bool m_reconfigureMode = false;
    QLineEdit* m_pathEdit = nullptr;
    QComboBox* m_modeBox = nullptr;
    QLineEdit* m_archiveEdit = nullptr;
    QLineEdit* m_branchEdit = nullptr;
    FormField* m_pathField = nullptr;
    FormField* m_modeField = nullptr;
    FormField* m_archiveField = nullptr;
    FormField* m_branchField = nullptr;
    Label* m_archiveMetaLabel = nullptr;
    ArchiveManifestInfo m_archiveInfo;
    Label* m_nodePath = nullptr;
    Label* m_gitPath = nullptr;
    Label* m_defaultInstallDirValue = nullptr;
    Button* m_prepareToolsBtn = nullptr;
    Label* m_prepareToolsStatus = nullptr;
    bool m_preparingTools = false;
    StatusPill* m_detectionPill = nullptr;
    Label* m_blockers = nullptr;
    Label* m_resultText = nullptr;
    Button* m_installButton = nullptr;
    Button* m_chooseButton = nullptr;
    Button* m_chooseArchiveButton = nullptr;
    Button* m_cancelButton = nullptr;
    QVector<InstallStepRow> m_steps;

    Profile m_profile;
    TaskController* m_tasks = nullptr;
    InstallController* m_install = nullptr;
    TavernRunner* m_runner = nullptr;
    InstallPlan m_plan;
    std::optional<InstallRequest> m_recoveryRequest;
    bool m_running = false;
    int m_activeStep = -1;
    int m_failedStage = -1;
    int m_resumableStage = -1;
    int m_blockedCount = 0;
    QString m_blockersText;
    QString m_planSummary;
    bool m_updating = false;
    bool m_firstInstallPending = false;
    bool m_installAwaitingProfileSave = false;
    std::optional<InstallRequest> m_waitingForStop;
    QString m_waitingRoot;
    bool m_closing = false;
    bool m_maintenanceHeld = false;
    bool m_restoringService = false;
    bool m_serviceWasRunning = false;
    std::uint64_t m_maintenanceIntentVersion = 0;
};

}  // namespace stsync::desktop
