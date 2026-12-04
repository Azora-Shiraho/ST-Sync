#pragma once

#include <QObject>
#include <QPointer>
#include <QSystemTrayIcon>
#include <functional>
#include <memory>

class QAction;
class QMenu;
class QMessageBox;
class QWidget;

namespace stsync::desktop {

// Owns presentation lifetime only. Services stay owned by the same live window.
// Actual shutdown is delegated to the existing window/controller drain path.
class DesktopLifecycle final : public QObject {
    Q_OBJECT
public:
    explicit DesktopLifecycle(QWidget& window, QObject* parent = nullptr,
        std::function<bool()> trayAvailable = QSystemTrayIcon::isSystemTrayAvailable);
    ~DesktopLifecycle() override;
    bool exitPending() const { return m_exitPending; }
    void showWindow();
    void requestExit();
    void exitRejected();
    void exitFinished();
    void setTrayState(bool tavernRunning, const QIcon& activeIcon = QIcon());

signals:
    void shutdownRequested();
    void shutdownFinished();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QWidget& m_window;
    std::function<bool()> m_trayAvailable;
    QSystemTrayIcon m_tray;
    std::unique_ptr<QMenu> m_menu;
    QPointer<QMessageBox> m_confirmation;
    QAction* m_exitAction = nullptr;
    bool m_exitPending = false;
    bool m_exitFinished = false;
    bool m_windowWasEnabled = true;
    bool m_hintShown = false;
    bool m_tavernRunning = false;
    QIcon m_defaultIcon;
};

}  // namespace stsync::desktop
