#pragma once

#include <QString>
#include <functional>
#include <optional>
#include <QVector>

#include "engine/profile.hpp"
#include "pages/page.hpp"
#include "runtime/tavern_runner.hpp"

class QLabel;
class QHideEvent;
class QNetworkAccessManager;
class QProgressBar;
class QShowEvent;
class QTimer;

namespace stsync::desktop {

// Tavern page: the instance directory, version, process state, the service
// address and whether the service answers.
//
// Every displayed fact comes from the profile and from TavernRunner: the runner
// owns the user intent, the launch generation and the process receipt, so the
// page never guesses a state. Start and stop call the runner; a stop is a manual
// stop, which advances the intent version so a pending automatic restart stays
// cancelled. Without a configured instance the guide state is kept.
class TavernPage : public Page {
    Q_OBJECT

public:
    explicit TavernPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QStringLiteral("主页"); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("tavern"); }
    QWidget* primaryAction() override { return m_onboardingReady ? m_startButton : nullptr; }
    bool primaryActionInContent() const override { return true; }
    QVector<QWidget*> secondaryActions() override;
    void activate() override;

    // Window wiring: the profile is the stored description, the runner performs
    // the platform work.
    void setProfile(const stsync::desktop::Profile& profile);
    void setRunner(TavernRunner* runner);
    void setOnboardingReady(bool ready);
    void setLaunchPreparer(std::function<QString(bool)> prepare) { m_prepareLaunch=std::move(prepare); }

    // Read-only hooks for the interactive check run.
    InstanceState instanceState() const { return m_state; }
    bool startPending() const { return m_startPending; }
    bool stopPending() const { return m_stopPending; }
    bool serviceReachable() const { return m_serviceReachable; }
    QString serviceAddress() const { return m_address; }
    QString instanceDirectory() const { return m_instanceDirectory; }
    QString processDetail() const { return m_processDetailText; }
    QString lastError() const { return m_lastError; }

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

signals:
    // The window turns this into a task entry so the task area is exercised.
    void taskRequested(const QString& id, const QString& title, const QString& detail);
    // The window opens the system browser for the running service.
    void openServiceRequested(const QString& url);
    // The user clicked the update banner/button to update SillyTavern on the Manage page.
    void updateRequested();
    // The user clicked one of the 4 inline source cards in the uninitialized state
    // (kExisting=0, kGithub=1, kPeer=2, kArchive=3).
    void setupBranchRequested(int branch);

private:
    void refresh();
    void checkForUpdate(bool userInitiated);
    void updateVersionActionVisibility();
    void startProcess(bool managed = false);
    void stopProcess();
    void applyStatus(const TavernStatus& status);
    void showError(const QString& message);

    bool m_onboardingReady = false;
    QWidget* m_empty = nullptr;
    QWidget* m_details = nullptr;
    Label* m_pathValue = nullptr;
    Label* m_versionValue = nullptr;
    Label* m_addressValue = nullptr;
    Label* m_processDetail = nullptr;
    Label* m_identityDetail = nullptr;
    Label* m_errorLabel = nullptr;
    Label* m_userError = nullptr;
    QString m_versionDetails;
    StatusPill* m_profilePill = nullptr;
    StatusPill* m_processPill = nullptr;
    StatusPill* m_servicePill = nullptr;
    Button* m_startButton = nullptr;
    Button* m_managedStart = nullptr;
    std::function<QString(bool)> m_prepareLaunch;
    Button* m_stopButton = nullptr;
    Button* m_openButton = nullptr;
    QWidget* m_addressRow = nullptr;
    Button* m_addressCopyButton = nullptr;
    Button* m_checkUpdateButton = nullptr;
    Button* m_updateAvailableButton = nullptr;
    QProgressBar* m_activityProgress = nullptr;

    QNetworkAccessManager* m_net = nullptr;
    QString m_currentVersion;
    QString m_latestVersion;
    bool m_checkingUpdate = false;
    bool m_autoCheckedOnce = false;

    Profile m_profile;
    TavernRunner* m_runner = nullptr;
    InstanceState m_state = InstanceState::kUnconfigured;
    bool m_startPending = false;
    bool m_stopPending = false;
    bool m_serviceReachable = false;
    std::optional<bool> m_lastRunningVisual;
    std::optional<bool> m_lastAddressVisual;
    QString m_address;
    QString m_instanceDirectory;
    QString m_processDetailText;
    QString m_lastError;
    QTimer* m_statusPoll = nullptr;
};

}  // namespace stsync::desktop
