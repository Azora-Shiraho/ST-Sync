#include "app/desktop_lifecycle.hpp"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QMenu>
#include <QMessageBox>
#include <QIcon>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

namespace stsync::desktop {
namespace {
QIcon applicationIcon() {
    QIcon icon;
    for (const int size : {16, 20, 24, 32, 40, 48, 64, 96, 128, 256, 512}) {
        icon.addFile(QStringLiteral(":/stsync/icons/stsync-%1.png").arg(size), QSize(size, size));
    }
    return icon;
}
}

DesktopLifecycle::DesktopLifecycle(QWidget& window, QObject* parent,
    std::function<bool()> trayAvailable)
    : QObject(parent), m_window(window), m_trayAvailable(std::move(trayAvailable)),
      m_menu(std::make_unique<QMenu>()) {
    m_window.installEventFilter(this);
    qApp->installEventFilter(this);
    auto* availability = new QTimer(this);
    availability->setInterval(1000);
    connect(availability, &QTimer::timeout, this, [this] {
        if (!m_window.isVisible() && !m_exitPending && !m_trayAvailable()) showWindow();
    });
    availability->start();
    m_defaultIcon = applicationIcon();
    QApplication::setWindowIcon(m_defaultIcon);
    m_window.setWindowIcon(m_defaultIcon);
    m_tray.setIcon(m_defaultIcon);
    m_tray.setToolTip(QStringLiteral("ST-Sync（酒馆未运行）"));
    auto* show = m_menu->addAction(QStringLiteral("显示 ST-Sync"));
    show->setObjectName(QStringLiteral("trayShowWindow"));
    connect(show, &QAction::triggered, this, &DesktopLifecycle::showWindow);
    m_menu->addSeparator();
    m_exitAction = m_menu->addAction(QStringLiteral("退出 ST-Sync…"));
    m_exitAction->setObjectName(QStringLiteral("trayExitApplication"));
    connect(m_exitAction, &QAction::triggered, this, &DesktopLifecycle::requestExit);
    m_tray.setContextMenu(m_menu.get());
    connect(&m_tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) showWindow();
    });
    // Qt restores the icon if the desktop tray becomes available later.
    m_tray.show();
}

DesktopLifecycle::~DesktopLifecycle() {
    m_window.removeEventFilter(this);
    qApp->removeEventFilter(this);
    m_tray.hide();
    m_tray.setContextMenu(nullptr);
}

void DesktopLifecycle::showWindow() {
    if (m_window.isMinimized()) m_window.showNormal();
    else m_window.show();
    m_window.raise();
    m_window.activateWindow();
    if (!m_window.isActiveWindow()) QApplication::alert(&m_window, 3000);
    // Do not hide or bypass a pending setup, transfer or confirmation dialog.
    if (auto* modal = QApplication::activeModalWidget()) {
        modal->show();
        modal->raise();
        modal->activateWindow();
    }
}

bool DesktopLifecycle::eventFilter(QObject* watched, QEvent* event) {
    // Native Quit (including macOS Cmd-Q/Dock Quit) must not skip task/runner
    // cleanup merely because no main window is visible.
    if (watched == qApp && event->type() == QEvent::Quit && !m_exitFinished) {
        event->ignore();
        QTimer::singleShot(0, this, &DesktopLifecycle::requestExit);
        return true;
    }
    if (watched != &m_window || event->type() != QEvent::Close || m_exitPending) {
        return QObject::eventFilter(watched, event);
    }
    static_cast<QCloseEvent*>(event)->ignore();
    if (m_trayAvailable() && m_tray.isVisible()) {
        m_window.hide();
        if (!m_hintShown) {
            m_hintShown = true;
            m_tray.showMessage(QStringLiteral("ST-Sync 仍在运行"),
                QStringLiteral("连接、任务和酒馆继续运行。点击托盘图标显示窗口；通过托盘菜单明确退出。"),
                QSystemTrayIcon::Information, 5000);
        }
    } else {
        // Never strand a running application without an accessible window.
        QTimer::singleShot(0, this, &DesktopLifecycle::requestExit);
    }
    return true;
}

void DesktopLifecycle::requestExit() {
    showWindow();
    if (m_exitPending) return;
    if (m_confirmation) {
        m_confirmation->raise();
        m_confirmation->activateWindow();
        return;
    }
    if (auto* modal = QApplication::activeModalWidget(); modal && modal != &m_window) {
        // A deployment may be inside a nested event loop. Resolve its dialog
        // before shutdown so its controller/transaction cannot be destroyed.
        m_tray.showMessage(QStringLiteral("请先完成当前操作"),
            QStringLiteral("请先完成或取消当前对话框中的操作，再退出 ST-Sync。"),
            QSystemTrayIcon::Information, 5000);
        return;
    }
    const QString prefix = m_trayAvailable() ? QString() : QStringLiteral("当前系统不支持托盘图标。\n\n");
    auto* message = new QMessageBox(QMessageBox::Question, QStringLiteral("退出 ST-Sync？"),
        prefix + QStringLiteral("退出后会停止当前由 ST-Sync 启动的酒馆，并断开手机连接。"),
        QMessageBox::NoButton, &m_window);
    message->setObjectName(QStringLiteral("desktopExitConfirmation"));
    message->setAttribute(Qt::WA_DeleteOnClose);
    auto* cancel = message->addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    auto* exit = message->addButton(QStringLiteral("退出"), QMessageBox::AcceptRole);
    message->setDefaultButton(cancel);
    message->setEscapeButton(cancel);
    m_confirmation = message;
    connect(message, &QMessageBox::finished, this, [this, message, exit](int) {
        const bool accepted = message->clickedButton() == exit;
        m_confirmation = nullptr;
        if (!accepted) return;
        m_exitPending = true;
        m_windowWasEnabled = m_window.isEnabled();
        m_window.setEnabled(false);
        m_exitAction->setEnabled(false);
        m_tray.setToolTip(QStringLiteral("ST-Sync（正在安全退出）"));
        // Let the confirmation close before controllers inspect modal state.
        QTimer::singleShot(0, this, [this] { emit shutdownRequested(); });
    });
    message->open();
}

void DesktopLifecycle::exitRejected() {
    m_exitPending = false;
    m_window.setEnabled(m_windowWasEnabled);
    m_exitAction->setEnabled(true);
    m_tray.setToolTip(m_tavernRunning ? QStringLiteral("ST-Sync（酒馆运行中）")
                                      : QStringLiteral("ST-Sync（酒馆未运行）"));
    showWindow();
}

void DesktopLifecycle::setTrayState(bool tavernRunning, const QIcon& activeIcon) {
    m_tavernRunning = tavernRunning;
    m_tray.setIcon((tavernRunning && !activeIcon.isNull()) ? activeIcon : m_defaultIcon);
    if (!m_exitPending) {
        m_tray.setToolTip(tavernRunning ? QStringLiteral("ST-Sync（酒馆运行中）")
                                        : QStringLiteral("ST-Sync（酒馆未运行）"));
    }
}

void DesktopLifecycle::exitFinished() {
    m_exitFinished = true;
    m_tray.hide();
    emit shutdownFinished();
}

}  // namespace stsync::desktop
