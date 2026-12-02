#pragma once

#include <QString>
#include <QVector>
#include <QWidget>

#include "widgets/primitives.hpp"

class QHBoxLayout;
class QMenu;
class QPaintEvent;
class QResizeEvent;
class QVBoxLayout;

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

    void setContext(const QString& title, const QString& subtitle,
                    QWidget* primary, const QVector<QWidget*>& secondary);
    void setPage(const QString& title, const QString& subtitle);
    void setPrimaryAction(QWidget* action);
    void setSecondaryActions(const QVector<QWidget*>& actions);
    // Reflects the preview-data state on the single preview entry instead of
    // repeating it as another badge or button.
    void setDemoActive(bool active);

    int primaryActionCount() const;
    QString titleText() const;
    QWidget* titleSurface() const { return m_titleSurface; }
    // Global tools menu contents, exposed so the check run can verify that every
    // global action is reachable with a visible label.
    bool globalToolsVisible() const;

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
    void resizeEvent(QResizeEvent* event) override;

private:
    void updateHeight();
    bool m_updatingContext = false;
    QVBoxLayout* m_root = nullptr;
    QHBoxLayout* m_topRow = nullptr;
    QWidget* m_actionHost = nullptr;
    QWidget* m_parkingHost = nullptr;
    QHBoxLayout* m_toolRow = nullptr;
    Label* m_title = nullptr;
    QWidget* m_titleSurface = nullptr;
    Label* m_subtitle = nullptr;
    QHBoxLayout* m_primarySlot = nullptr;
    FlowLayout* m_secondarySlot = nullptr;
    QWidget* m_primary = nullptr;
    QVector<QWidget*> m_secondary;
    Button* m_demoButton = nullptr;
    SpringMenu* m_demoMenu = nullptr;
    Button* m_moreButton = nullptr;
    SpringMenu* m_moreMenu = nullptr;
};

}  // namespace stsync::desktop
