#pragma once

#include <QColor>
#include <QString>
#include <QVector>
#include <QWidget>

#include "app/icons.hpp"
#include "app/spring.hpp"
#include "widgets/primitives.hpp"

class QLabel;
class QVBoxLayout;
class QEnterEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;

namespace stsync::desktop {

// Left navigation plus the always-visible profile and connection footer.
//
// The list is painted directly so one interruptible spring can move the
// selection indicator: a page change that happens mid-flight redirects the
// indicator from the position currently on screen.
class SidebarNav : public QWidget {
    Q_OBJECT

public:
    explicit SidebarNav(QWidget* parent = nullptr);

    void addItem(Icon icon, const QString& title);
    int currentIndex() const { return m_current; }
    void setCurrentIndex(int index);
    int count() const { return m_items.size(); }
    QSize sizeHint() const override;

    void setProfile(const QString& name, const QString& path);
    void setConnection(const QString& text, StatusPill::Tone tone);
    void setLastSyncText(const QString& text);
    void refreshTheme();

signals:
    void currentChanged(int index);
    void connectionCheckRequested();
    void lastSyncClicked();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    struct Item {
        Icon icon = Icon::kSync;
        QString title;
        QRectF rect;
        SpringAnimator* hover = nullptr;
        double hoverAmount = 0.0;
    };

    void relayoutItems();
    int indexAt(const QPointF& position) const;
    double itemTop(int index) const;
    double indicatorTop(double position) const;
    void updateProfileElide();

    QVector<Item> m_items;
    int m_current = 0;
    int m_hover = -1;
    int m_pressed = -1;
    bool m_keyboardFocus = false;
    double m_indicatorIndex = 0.0;
    double m_pressAmount = 0.0;
    SpringAnimator m_indicator;
    SpringAnimator m_press;
    QWidget* m_header = nullptr;
    QWidget* m_footer = nullptr;
    Label* m_primaryGroup = nullptr;
    Label* m_preferencesGroup = nullptr;
    QAbstractButton* m_lastSyncButton = nullptr;
    Button* m_settingsButton = nullptr;
    QRectF m_itemArea;
};

}  // namespace stsync::desktop
