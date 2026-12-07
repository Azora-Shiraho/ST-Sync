#pragma once

#include <QHash>
#include <QString>
#include <QVector>
#include <functional>

#include "engine/profile.hpp"
#include "pages/page.hpp"

class QComboBox;
class QLineEdit;
class QStackedWidget;
class QVBoxLayout;

namespace stsync::desktop {

// One editable mapping: the stored range plus the controls that carry it. The
// identity is kept while the relation exists, so editing a path does not create
// a second mapping.
struct MappingRow {
    QWidget* row = nullptr;
    QLineEdit* device = nullptr;
    QLineEdit* source = nullptr;
    QLineEdit* target = nullptr;
    Switch* enabled = nullptr;
    QString mapping_id;
};

// Settings page: appearance, accessibility, the directory profile and network.
//
// The directory area edits the profile that the window loaded; validation uses
// the frozen profile rules (including core::validate_mappings), so blocking and
// advisory mapping issues are shown before anything is written. Saving is a
// request to the window, which owns the single ProfileStore writer.
class SettingsPage : public Page {
    Q_OBJECT

public:
    explicit SettingsPage(QWidget* parent = nullptr, const QString& profile_file = QString());

    QString pageTitle() const override { return QString(); }
    QString pageSubtitle() const override { return QString(); }
    QString pageKey() const override { return QStringLiteral("settings"); }
    QWidget* primaryAction() override { return m_onboardingReady ? m_saveButton : nullptr; }
    bool primaryActionInContent() const override { return true; }
    void activate() override;
    void setOnboardingReady(bool ready);
    void openCategory(const QString& key);
    void showRoot();

    // The window owns the loaded profile and is the only writer.
    void setProfile(const stsync::desktop::Profile& profile);
    // A refusal from the writer; shown next to the archive fields.
    void setProfileSaveError(const QString& message);
    QString profileSaveError() const { return m_profileSaveError; }

    // Read-only hooks for the interactive check run.
    int mappingCount() const { return m_mappingRows.size(); }
    int blockingIssueCount() const { return m_blockingCount; }
    int advisoryIssueCount() const { return m_advisoryCount; }
    QString validationReport() const { return m_validationText; }
    // The profile the page would request to save right now.
    Profile editedProfile();

signals:
    void profileSaveRequested(const stsync::desktop::Profile& profile);
    void logsRequested();
    void reconfigureTavernRequested();
    void importArchiveRequested();

private:
    void buildAppearanceCard(QWidget* container, QVBoxLayout* content);
    void buildProfileCard(QWidget* container, QVBoxLayout* content);
    void buildNetworkCard(QWidget* container, QVBoxLayout* content);
    void buildArchiveCard(QWidget* container, QVBoxLayout* content);
    void refreshLocalBackups();
    void buildClearDataCard(QWidget* container, QVBoxLayout* content);
    void buildAdvancedCard(QWidget* container, QVBoxLayout* content);
    void buildAboutCard(QWidget* container, QVBoxLayout* content);
    void buildLicensesPage(QWidget* container, QVBoxLayout* content);
    QWidget* createSubpage(const QString& key, const QString& title,
                           QVBoxLayout** contentOut, QWidget** containerOut,
                           const QString& parentKey = QString(),
                           const QString& parentTitle = QString());
    void exportArchiveInteractive();
    void saveProfile();
    bool saveNetworkSettings();
    void updateSourceVisibility();
    void testConnection();
    void loadCachedMirrors();
    bool applyMirrorsJson(const QByteArray& raw);
    void refreshMirrorsOnline();
    void syncFromSettings();
    void loadStoredProfile();
    void refreshProfileEditors();
    void rebuildMappingRows();
    void rebuildExtraRows();
    void addMappingRow(const ProfileMapping& mapping);
    void addExtraRow(const QString& relative_path);
    void applyScopeVisibility();
    void computeProfile();
    void showValidation();
    void clearValidation();

    QStackedWidget* m_stack = nullptr;
    QWidget* m_rootPage = nullptr;
    QHash<QString, QWidget*> m_categoryPages;

    std::function<void(int)> m_setColorPresetIndex;
    SegmentedControl* m_themeControl = nullptr;
    SegmentedControl* m_motionControl = nullptr;
    SegmentedControl* m_transparencyControl = nullptr;
    SegmentedControl* m_textScaleControl = nullptr;
    SegmentedControl* m_contrastControl = nullptr;
    Switch* m_strictLanSwitch = nullptr;
    Switch* m_fullUnfilteredSyncSwitch = nullptr;

    bool m_onboardingReady = false;
    QWidget* m_profileCard = nullptr;
    QWidget* m_setupCard = nullptr;
    Label* m_setupHint = nullptr;
    Label* m_setupError = nullptr;
    Button* m_setupButton = nullptr;
    Button* m_networkSaveButton = nullptr;
    Button* m_refreshMirrorsButton = nullptr;
    Button* m_exportArchiveButton = nullptr;
    Button* m_importArchiveButton = nullptr;
    QWidget* m_localBackupsBox = nullptr;
    QVBoxLayout* m_localBackupsLayout = nullptr;
    QLineEdit* m_gitAddressEdit = nullptr;
    QWidget* m_gitAddressRow = nullptr;
    QComboBox* m_npmBox = nullptr;
    QLineEdit* m_npmAddressEdit = nullptr;
    QWidget* m_npmAddressRow = nullptr;
    Label* m_networkError = nullptr;

    // Directory profile.
    QLineEdit* m_profileNameEdit = nullptr;
    QLineEdit* m_profilePathEdit = nullptr;
    Label* m_profilePathError = nullptr;
    QWidget* m_activeInstanceRow = nullptr;
    QComboBox* m_activeInstanceBox = nullptr;
    Label* m_activeInstanceHint = nullptr;
    SegmentedControl* m_scopeControl = nullptr;
    Label* m_scopeDescription = nullptr;
    QWidget* m_extrasBox = nullptr;
    QVBoxLayout* m_extrasLayout = nullptr;
    QWidget* m_detectedExtrasBox = nullptr;
    QVBoxLayout* m_detectedExtrasLayout = nullptr;
    QVector<QPair<QString, Switch*>> m_detectedExtraSwitches;
    QWidget* m_mappingsBox = nullptr;
    QVBoxLayout* m_mappingsLayout = nullptr;
    Label* m_validationBlocking = nullptr;
    Label* m_validationAdvisory = nullptr;
    Label* m_saveStatus = nullptr;
    QVector<MappingRow*> m_mappingRows;
    QVector<QWidget*> m_extraRows;

    Profile m_profile;
    QString m_profileFile;
    bool m_profileInjected = false;
    bool m_saveRequested = false;
    QString m_profileSaveError;
    QString m_validationText;
    int m_blockingCount = 0;
    int m_advisoryCount = 0;

    QComboBox* m_sourceBox = nullptr;
    QLineEdit* m_proxyEdit = nullptr;
    StatusPill* m_connectionPill = nullptr;
    Button* m_saveButton = nullptr;
    Button* m_testButton = nullptr;
    bool m_updating = false;
};

}  // namespace stsync::desktop
