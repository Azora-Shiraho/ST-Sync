#pragma once

#include <QString>
#include <QVector>

#include "pages/page.hpp"

class QComboBox;
class QLineEdit;

namespace stsync::desktop {

// Install page: directory detection, install steps, dependencies and updates.
class InstallPage : public Page {
    Q_OBJECT

public:
    explicit InstallPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QStringLiteral("安装"); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("install"); }
    QWidget* primaryAction() override { return m_installButton; }
    void activate() override;

signals:
    void taskRequested(const QString& id, const QString& title, const QString& detail);

private:
    void chooseFolder();
    void startInstall();
    void cancelInstall();
    void refresh();

    QLineEdit* m_pathEdit = nullptr;
    QComboBox* m_modeBox = nullptr;
    QComboBox* m_sourceBox = nullptr;
    FormField* m_pathField = nullptr;
    FormField* m_modeField = nullptr;
    StatusPill* m_detectionPill = nullptr;
    Button* m_installButton = nullptr;
    Button* m_chooseButton = nullptr;
    Button* m_cancelButton = nullptr;
    QVector<QPair<QString, StatusPill*>> m_steps;
    bool m_running = false;
};

}  // namespace stsync::desktop