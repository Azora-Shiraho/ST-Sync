#include "widgets/toast_host.hpp"

#include <QEnterEvent>
#include <QEvent>
#include <QFontMetricsF>
#include <QMouseEvent>
#include <QPainter>
#include <QTextOption>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <functional>

#include "app/spring.hpp"
#include "app/theme.hpp"

namespace stsync::desktop {

// Self-painted notification card: zero child widgets and zero QGraphicsOpacityEffect,
// so opacity + slide animation runs in a single lightweight QPainter pass at 60fps.
class ToastHost::ToastCard final : public QWidget {
public:
    ToastCard(const QString& title, const QString& detail, ToastTone tone, QWidget* parent)
        : QWidget(parent), m_title(title), m_detail(detail.trimmed()), m_tone(tone) {
        setAttribute(Qt::WA_TranslucentBackground, true);
        setMouseTracking(true);
        recomputeGeometry();

        m_progress.setResponse(0.17);
        m_progress.setDampingRatio(0.88);
        m_progress.setImmediate(Theme::instance().reduceMotion());
        connect(&m_progress, &SpringAnimator::valueChanged, this, [this](double value) {
            m_currentProgress = value;
            applyVisualProgress();
        });
        connect(&m_progress, &SpringAnimator::finished, this, [this] {
            if (m_closing && m_onDismissed) {
                auto cb = std::move(m_onDismissed);
                cb(this);
            }
        });

        m_timer = new QTimer(this);
        m_timer->setSingleShot(true);
        m_timer->setInterval((tone == ToastTone::kDanger || tone == ToastTone::kWarning) ? 5500 : 3500);
        connect(m_timer, &QTimer::timeout, this, [this] { dismiss(); });
        m_timer->start();

        m_progress.jumpTo(0.0);
        m_currentProgress = 0.0;
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            recomputeGeometry();
            update();
        });
    }

    void setOnDismissed(std::function<void(ToastCard*)> callback) {
        m_onDismissed = std::move(callback);
    }

    void setTargetPosition(const QPoint& pos) {
        m_targetPos = pos;
        applyVisualProgress();
    }

    void playEnter() {
        if (Theme::instance().reduceMotion()) {
            m_progress.jumpTo(1.0);
            m_currentProgress = 1.0;
            applyVisualProgress();
            return;
        }
        m_progress.setResponse(0.17);
        m_progress.setDampingRatio(0.88);
        m_progress.jumpTo(0.0);
        m_currentProgress = 0.0;
        applyVisualProgress();
        QTimer::singleShot(16, this, [this] {
            if (!m_closing) {
                m_progress.animateTo(1.0);
            }
        });
    }

    const QString& title() const { return m_title; }
    const QString& detail() const { return m_detail; }

    void dismiss() {
        if (m_closing) return;
        m_closing = true;
        if (m_timer != nullptr) m_timer->stop();
        if (Theme::instance().reduceMotion()) {
            if (m_onDismissed) {
                auto cb = std::move(m_onDismissed);
                cb(this);
            }
            return;
        }
        m_progress.setResponse(0.13);
        m_progress.setDampingRatio(1.0);
        m_progress.animateTo(0.0);
    }

    void recomputeGeometry() {
        const Theme& theme = Theme::instance();
        const int cardW = theme.scaled(328.0);
        const int padLeft = theme.scaled(36.0);
        const int padRight = theme.scaled(36.0);
        const int padV = theme.scaled(14.0);
        const int textW = qMax(80, cardW - padLeft - padRight);

        QFont titleFont = theme.fontBody();
        titleFont.setWeight(QFont::DemiBold);
        const QFontMetrics titleFm(titleFont);
        const QRect titleBounds = titleFm.boundingRect(QRect(0, 0, textW, 1000),
                                                       Qt::AlignLeft | Qt::TextWordWrap, m_title);

        int contentH = titleBounds.height();
        if (!m_detail.isEmpty()) {
            const QFontMetrics detailFm(theme.fontCaption());
            const QRect detailBounds = detailFm.boundingRect(
                QRect(0, 0, textW, 1000), Qt::AlignLeft | Qt::TextWordWrap, m_detail);
            contentH += theme.scaled(4.0) + detailBounds.height();
        }
        const int cardH = qMax(theme.scaled(48.0), contentH + padV * 2 + 4);
        setFixedSize(cardW, cardH);

        const int closeSide = theme.scaled(24.0);
        m_closeRect = QRectF(cardW - closeSide - theme.scaled(8.0), theme.scaled(10.0),
                             closeSide, closeSide);
    }

protected:
    void enterEvent(QEnterEvent* event) override {
        if (m_timer != nullptr && !m_closing) m_timer->stop();
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        if (m_closeHovered) {
            m_closeHovered = false;
            setCursor(Qt::ArrowCursor);
            update();
        }
        if (m_timer != nullptr && !m_closing) m_timer->start();
        QWidget::leaveEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        const bool over = m_closeRect.contains(event->position());
        if (over != m_closeHovered) {
            m_closeHovered = over;
            setCursor(over ? Qt::PointingHandCursor : Qt::ArrowCursor);
            update();
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && m_closeRect.contains(event->position())) {
            dismiss();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        const double alpha = std::clamp(m_currentProgress, 0.0, 1.0);
        if (alpha <= 0.005) return;

        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setOpacity(alpha);

        const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -3.0);
        const double radius = 16.0;

        // Soft ambient drop shadow
        painter.setPen(Qt::NoPen);
        painter.setBrush(withAlpha(QColor(0, 0, 0), theme.isDark() ? 0.34 : 0.09));
        painter.drawRoundedRect(r.adjusted(0.0, 2.0, 0.0, 2.0), radius, radius);

        // Card surface + crisp hairline border
        painter.setBrush(t.surfaceRaised);
        QPen borderPen(t.borderStrong);
        borderPen.setWidthF(1.0);
        painter.setPen(borderPen);
        painter.drawRoundedRect(r, radius, radius);

        // Tone accent bar
        QColor barColor = t.info;
        switch (m_tone) {
            case ToastTone::kSuccess:
                barColor = t.success;
                break;
            case ToastTone::kWarning:
                barColor = t.warning;
                break;
            case ToastTone::kDanger:
                barColor = t.danger;
                break;
            case ToastTone::kInfo:
            default:
                barColor = t.info;
                break;
        }
        const double barW = theme.scaled(3.5);
        const double barX = r.left() + theme.scaled(12.0);
        const double barInsetY = theme.scaled(12.0);
        const double barH = qMax(static_cast<double>(theme.scaled(16.0)), r.height() - 2.0 * barInsetY);
        painter.setPen(Qt::NoPen);
        painter.setBrush(barColor);
        painter.drawRoundedRect(QRectF(barX, r.top() + barInsetY, barW, barH), barW / 2.0, barW / 2.0);

        // Title & detail text
        const int padLeft = theme.scaled(26.0);
        const int padRight = theme.scaled(36.0);
        const int padTop = theme.scaled(14.0);
        const int textW = qMax(80, width() - padLeft - padRight);

        QFont titleFont = theme.fontBody();
        titleFont.setWeight(QFont::DemiBold);
        painter.setFont(titleFont);
        painter.setPen(t.textPrimary);
        const QFontMetrics titleFm(titleFont);
        const QRect titleRect(padLeft, padTop, textW,
                              titleFm.boundingRect(QRect(0, 0, textW, 1000),
                                                   Qt::AlignLeft | Qt::TextWordWrap, m_title).height() + 2);
        painter.drawText(titleRect, Qt::AlignLeft | Qt::TextWordWrap, m_title);

        if (!m_detail.isEmpty()) {
            painter.setFont(theme.fontCaption());
            painter.setPen(t.textSecondary);
            const QRect detailRect(padLeft, titleRect.bottom() + theme.scaled(3.0),
                                   textW, height() - titleRect.bottom() - theme.scaled(12.0));
            painter.drawText(detailRect, Qt::AlignLeft | Qt::TextWordWrap, m_detail);
        }

        // Subtle close button (×)
        if (m_closeHovered) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.hover);
            painter.drawRoundedRect(m_closeRect, 6.0, 6.0);
        }
        QPen closePen(m_closeHovered ? t.textPrimary : t.textSecondary);
        closePen.setWidthF(1.5);
        closePen.setCapStyle(Qt::RoundCap);
        painter.setPen(closePen);
        const double cx = m_closeRect.center().x();
        const double cy = m_closeRect.center().y();
        const double half = theme.scaled(4.0);
        painter.drawLine(QPointF(cx - half, cy - half), QPointF(cx + half, cy + half));
        painter.drawLine(QPointF(cx + half, cy - half), QPointF(cx - half, cy + half));
    }

private:
    void applyVisualProgress() {
        const Theme& theme = Theme::instance();
        const int dx = static_cast<int>(std::lround((1.0 - m_currentProgress) * theme.scaled(32.0)));
        move(m_targetPos.x() + dx, m_targetPos.y());
        update();
    }

    QString m_title;
    QString m_detail;
    ToastTone m_tone = ToastTone::kInfo;
    SpringAnimator m_progress;
    double m_currentProgress = 0.0;
    QPoint m_targetPos;
    QRectF m_closeRect;
    bool m_closeHovered = false;
    QTimer* m_timer = nullptr;
    bool m_closing = false;
    std::function<void(ToastCard*)> m_onDismissed;
};

ToastHost::ToastHost(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("stsyncToastHost"));
    setAttribute(Qt::WA_TranslucentBackground, true);
    if (parent != nullptr) {
        parent->installEventFilter(this);
    }
    hide();
}

void ToastHost::setBottomAnchor(QWidget* anchor) {
    if (m_bottomAnchor == anchor) return;
    if (m_bottomAnchor != nullptr) {
        m_bottomAnchor->removeEventFilter(this);
    }
    m_bottomAnchor = anchor;
    if (m_bottomAnchor != nullptr) {
        m_bottomAnchor->installEventFilter(this);
    }
    reposition();
}

int ToastHost::effectiveBottomOffset() const {
    const Theme& theme = Theme::instance();
    const int baseMargin = theme.scaled(18.0);
    if (m_bottomAnchor != nullptr && m_bottomAnchor->isVisible() && m_bottomAnchor->height() > 0) {
        return m_bottomAnchor->height() + theme.scaled(12.0);
    }
    return baseMargin;
}

void ToastHost::notify(const QString& title, const QString& detail, ToastTone tone) {
    if (title.trimmed().isEmpty() && detail.trimmed().isEmpty()) {
        return;
    }
    const QString shownTitle = title.trimmed().isEmpty() ? detail.trimmed() : title.trimmed();
    const QString shownDetail = title.trimmed().isEmpty() ? QString() : detail.trimmed();

    for (const ToastCard* existing : m_cards) {
        if (existing != nullptr &&
            ((!shownDetail.isEmpty() && existing->detail() == shownDetail) ||
             (existing->title() == shownTitle && existing->detail() == shownDetail))) {
            return;
        }
    }

    while (m_cards.size() >= 3) {
        m_cards.front()->dismiss();
        m_cards.removeFirst();
    }

    auto* card = new ToastCard(shownTitle, shownDetail, tone, this);
    card->setOnDismissed([this](ToastCard* finished) { removeCard(finished); });
    m_cards.append(card);
    QWidget::show();
    reposition();
    card->show();
    card->playEnter();
    raise();
}

void ToastHost::removeCard(ToastCard* card) {
    m_cards.removeAll(card);
    card->hide();
    card->deleteLater();
    if (m_cards.isEmpty()) {
        hide();
    } else {
        reposition();
    }
}

void ToastHost::reposition() {
    QWidget* p = parentWidget();
    if (p == nullptr || m_cards.isEmpty()) {
        return;
    }
    const Theme& theme = Theme::instance();
    const int margin = theme.scaled(20.0);
    const int gap = theme.scaled(10.0);
    const int slidePadX = theme.scaled(38.0);
    int totalHeight = 0;
    int maxWidth = 0;
    for (ToastCard* card : m_cards) {
        card->recomputeGeometry();
        totalHeight += card->height();
        maxWidth = qMax(maxWidth, card->width());
    }
    totalHeight += qMax(0, static_cast<int>(m_cards.size()) - 1) * gap;

    const int hostW = maxWidth + slidePadX + 4;
    const int hostH = totalHeight + 4;
    const int x = qMax(0, p->width() - maxWidth - margin - 2);
    const int y = qMax(margin, p->height() - totalHeight - effectiveBottomOffset() - 2);
    setGeometry(x, y, hostW, hostH);

    int cursorY = 2;
    for (ToastCard* card : m_cards) {
        card->setTargetPosition(QPoint(2, cursorY));
        cursorY += card->height() + gap;
    }
    raise();
}

bool ToastHost::eventFilter(QObject* watched, QEvent* event) {
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        reposition();
    } else if (watched == m_bottomAnchor &&
               (event->type() == QEvent::Resize || event->type() == QEvent::Show ||
                event->type() == QEvent::Hide)) {
        reposition();
    }
    return QWidget::eventFilter(watched, event);
}

void ToastHost::show(QWidget* context, const QString& title, const QString& detail,
                     ToastTone tone) {
    if (context == nullptr) return;
    QWidget* top = context->window();
    if (top == nullptr) return;
    if (auto* host = top->findChild<ToastHost*>(QStringLiteral("stsyncToastHost"))) {
        host->notify(title, detail, tone);
    }
}

}  // namespace stsync::desktop
