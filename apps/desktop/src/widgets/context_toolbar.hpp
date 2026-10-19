#pragma once

#include <QString>
#include <QVector>
#include <QWidget>

#include "widgets/primitives.hpp"

class QHBoxLayout;
class QPaintEvent;

namespace stsync::desktop {
class FlowLayout;

// Top context bar: the current page title, its primary action and the global
// controls that must stay reachable from every page. The title and the primary
// action are visible at all times, and the preview data entry is deliberately
// separate from the business pages.
class ContextToolbar : public QWidget {
    Q_OBJECT

public:
    explicit ContextToolbar(QWidget* parent = nullptr);

    void setPage(const QString& title, const QString& subtitle);
    void setPrimaryAction(QWidget* action);
    void setSecondaryActions(const QVector<QWidget*>& actions);
    void setConnectionSummary(const QString& text, StatusPill::Tone tone);

    int primaryActionCount() const;
    QString titleText() const;

    // Opens the preview data menu. Also used by the evidence run so the menu
    // reveal can be captured from the real window.
    void popupDemoMenu();
    SpringMenu* demoMenu() const { return m_demoMenu; }

signals:
    void demoDataRequested();
    void demoDataCleared();
    void themeQuickSwitchRequested();
    void tasksToggleRequested();
    void onboardingRequested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    Label* m_title = nullptr;
    Label* m_subtitle = nullptr;
    StatusPill* m_status = nullptr;
    QHBoxLayout* m_primarySlot = nullptr;
    FlowLayout* m_secondarySlot = nullptr;
    QWidget* m_primary = nullptr;
    QVector<QWidget*> m_secondary;
    Button* m_demoButton = nullptr;
    SpringMenu* m_demoMenu = nullptr;
    Button* m_themeButton = nullptr;
    Button* m_taskButton = nullptr;
    Button* m_setupButton = nullptr;
};

}  // namespace stsync::desktop
