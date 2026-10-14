#pragma once

#include <QString>

#include "pages/page.hpp"

class QLabel;

namespace stsync::desktop {

// Tavern page: directory, version, process, service address and recent tasks.
class TavernPage : public Page {
    Q_OBJECT

public:
    explicit TavernPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QStringLiteral("酒馆"); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("tavern"); }
    QWidget* primaryAction() override { return m_startButton; }
    QVector<QWidget*> secondaryActions() override;
    void activate() override { refresh(); }

signals:
    // The window turns this into a task entry so the task area is exercised.
    void taskRequested(const QString& id, const QString& title, const QString& detail);

private:
    void refresh();
    void startProcess();
    void stopProcess();

    QWidget* m_body = nullptr;
    EmptyState* m_empty = nullptr;
    QWidget* m_details = nullptr;
    Label* m_pathValue = nullptr;
    Label* m_versionValue = nullptr;
    Label* m_addressValue = nullptr;
    Label* m_processDetail = nullptr;
    StatusPill* m_profilePill = nullptr;
    StatusPill* m_processPill = nullptr;
    Button* m_startButton = nullptr;
    Button* m_stopButton = nullptr;
    Button* m_openButton = nullptr;
    bool m_running = false;
};

}  // namespace stsync::desktop