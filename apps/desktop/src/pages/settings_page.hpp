#pragma once

#include <QString>

#include "pages/page.hpp"

class QComboBox;
class QLineEdit;

namespace stsync::desktop {

// Settings page: appearance, accessibility, directory profile and network.
class SettingsPage : public Page {
    Q_OBJECT

public:
    explicit SettingsPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QStringLiteral("设置"); }
    QString pageSubtitle() const override { return QStringLiteral("外观、辅助功能、目录与网络"); }
    QString pageKey() const override { return QStringLiteral("settings"); }
    QWidget* primaryAction() override { return m_saveButton; }
    void activate() override;

signals:
    void setupRequested();

private:
    void saveProfile();
    void testConnection();
    void refreshSystemFacts();
    void syncFromSettings();

    SegmentedControl* m_themeControl = nullptr;
    SegmentedControl* m_motionControl = nullptr;
    SegmentedControl* m_transparencyControl = nullptr;
    SegmentedControl* m_textScaleControl = nullptr;
    Switch* m_materialsSwitch = nullptr;
    Switch* m_contrastSwitch = nullptr;
    Label* m_systemFacts = nullptr;

    QLineEdit* m_profileNameEdit = nullptr;
    QLineEdit* m_profilePathEdit = nullptr;
    QComboBox* m_originBox = nullptr;
    FormField* m_profilePathField = nullptr;

    QComboBox* m_sourceBox = nullptr;
    QLineEdit* m_proxyEdit = nullptr;
    FormField* m_proxyField = nullptr;
    StatusPill* m_connectionPill = nullptr;
    Button* m_saveButton = nullptr;
    Button* m_testButton = nullptr;
    bool m_updating = false;
};

}  // namespace stsync::desktop