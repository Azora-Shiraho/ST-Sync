#pragma once

#include <QPointer>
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
// Self-painted cards avoid QGraphicsOpacityEffect offscreen overhead for 60fps animations,
// and an optional bottom anchor widget (e.g. TaskCenter) is tracked live on Show/Hide/Resize.
class ToastHost : public QWidget {
    Q_OBJECT

public:
    explicit ToastHost(QWidget* parent);

    void notify(const QString& title, const QString& detail = QString(),
                ToastTone tone = ToastTone::kInfo);

    void setBottomAnchor(QWidget* anchor);
    void reposition();

    static void show(QWidget* context, const QString& title, const QString& detail = QString(),
                     ToastTone tone = ToastTone::kInfo);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class ToastCard;
    int effectiveBottomOffset() const;
    void removeCard(ToastCard* card);

    QVector<ToastCard*> m_cards;
    QPointer<QWidget> m_bottomAnchor;
};

}  // namespace stsync::desktop
