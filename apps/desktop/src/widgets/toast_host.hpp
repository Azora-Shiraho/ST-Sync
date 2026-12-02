#pragma once

#include <QString>
#include <QVector>
#include <QWidget>

namespace stsync::desktop {

enum class ToastTone {
    kInfo,
    kSuccess,
    kWarning,
    kDanger,
};

// Floating bottom-right notification card stack attached to MainWindow.
// Any widget in the window can call ToastHost::show(this, title, detail, tone)
// to present operation results as clean transient cards instead of inline text.
class ToastHost : public QWidget {
    Q_OBJECT

public:
    explicit ToastHost(QWidget* parent);

    void notify(const QString& title, const QString& detail = QString(),
                ToastTone tone = ToastTone::kInfo);

    void setBottomOffset(int pixels);
    void reposition();

    static void show(QWidget* context, const QString& title, const QString& detail = QString(),
                     ToastTone tone = ToastTone::kInfo);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class ToastCard;
    void removeCard(ToastCard* card);

    QVector<ToastCard*> m_cards;
    int m_bottomOffset = 60;
};

}  // namespace stsync::desktop
