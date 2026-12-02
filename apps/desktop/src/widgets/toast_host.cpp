#include "widgets/toast_host.hpp"

#include <QEnterEvent>
#include <QEvent>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QPainter>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/spring.hpp"
#include "app/theme.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {

class ToastHost::ToastCard final : public QWidget {
public:
    ToastCard(const QString& title, const QString& detail, ToastTone tone, QWidget* parent)
        : QWidget(parent), m_tone(tone) {
        const Theme& theme = Theme::instance();
        setAttribute(Qt::WA_StyledBackground, false);
        setFixedWidth(theme.scaled(340.0));
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Minimum);

        auto* root = new QHBoxLayout(this);
        root->setContentsMargins(theme.scaled(16.0), theme.scaled(14.0),
                                 theme.scaled(12.0), theme.scaled(14.0));
        root->setSpacing(theme.scaled(12.0));

        // Left space reserved for the painted status dot.
        root->addSpacing(theme.scaled(14.0));

        auto* textCol = new QVBoxLayout();
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(theme.scaled(3.0));

        auto* titleLabel = new Label(title, TextRole::kBody, this);
        QFont titleFont = theme.fontBody();
        titleFont.setWeight(QFont::DemiBold);
        titleLabel->setFont(titleFont);
        titleLabel->setWordWrap(true);
        textCol->addWidget(titleLabel);

        if (!detail.trimmed().isEmpty()) {
            auto* detailLabel = new Label(detail.trimmed(), TextRole::kCaption, this);
            detailLabel->setWordWrap(true);
            detailLabel->setSelectable(true);
            textCol->addWidget(detailLabel);
        }
        root->addLayout(textCol, 1);

        auto* closeBtn = new Button(QString(), this);
        closeBtn->setVariant(Button::Variant::kGhost);
        closeBtn->setIcon(Icon::kClose);
        closeBtn->setIconOnly(true);
        closeBtn->setCompact(true);
        closeBtn->setTooltipAndName(QStringLiteral("关闭通知"));
        connect(closeBtn, &QAbstractButton::clicked, this, [this] { dismiss(); });
        root->addWidget(closeBtn, 0, Qt::AlignTop);

        m_effect = new QGraphicsOpacityEffect(this);
        m_effect->setOpacity(0.0);
        setGraphicsEffect(m_effect);

        m_progress.setResponse(0.28);
        m_progress.setDampingRatio(0.86);
        m_progress.setImmediate(theme.reduceMotion());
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
        m_timer->setInterval((tone == ToastTone::kDanger || tone == ToastTone::kWarning) ? 6000 : 3800);
        connect(m_timer, &QTimer::timeout, this, [this] { dismiss(); });
        m_timer->start();

        m_progress.jumpTo(0.0);
        m_currentProgress = 0.0;
        connect(&Theme::instance(), &Theme::changed, this, [this] { update(); });
        adjustSize();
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
        m_progress.setResponse(0.28);
        m_progress.setDampingRatio(0.86);
        m_progress.jumpTo(0.0);
        m_currentProgress = 0.0;
        applyVisualProgress();
        QTimer::singleShot(16, this, [this] {
            if (!m_closing) {
                m_progress.animateTo(1.0);
            }
        });
    }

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
        m_progress.setResponse(0.22);
        m_progress.setDampingRatio(1.0);
        m_progress.animateTo(0.0);
    }

protected:
    void enterEvent(QEnterEvent* event) override {
        if (m_timer != nullptr && !m_closing) m_timer->stop();
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        if (m_timer != nullptr && !m_closing) m_timer->start();
        QWidget::leaveEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -2.0);
        const double radius = 16.0;

        painter.setPen(Qt::NoPen);
        painter.setBrush(withAlpha(QColor(0, 0, 0), theme.isDark() ? 0.36 : 0.10));
        painter.drawRoundedRect(r.adjusted(0.0, 2.0, 0.0, 2.0), radius, radius);

        painter.setBrush(t.surfaceRaised);
        QPen borderPen(t.borderStrong);
        borderPen.setWidthF(1.0);
        painter.setPen(borderPen);
        painter.drawRoundedRect(r, radius, radius);

        QColor dotColor = t.info;
        switch (m_tone) {
            case ToastTone::kSuccess:
                dotColor = t.success;
                break;
            case ToastTone::kWarning:
                dotColor = t.warning;
                break;
            case ToastTone::kDanger:
                dotColor = t.danger;
                break;
            case ToastTone::kInfo:
            default:
                dotColor = t.info;
                break;
        }
        const double dotSize = theme.scaled(8.0);
        const double dotX = r.left() + theme.scaled(16.0);
        const double dotY = r.top() + theme.scaled(19.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(dotColor);
        painter.drawEllipse(QRectF(dotX, dotY, dotSize, dotSize));
    }

private:
    void applyVisualProgress() {
        const double clamped = std::clamp(m_currentProgress, 0.0, 1.0);
        if (m_effect != nullptr) {
            m_effect->setOpacity(clamped);
        }
        const Theme& theme = Theme::instance();
        const int dx = static_cast<int>(std::lround((1.0 - m_currentProgress) * theme.scaled(36.0)));
        const int dy = static_cast<int>(std::lround((1.0 - clamped) * theme.scaled(8.0)));
        move(m_targetPos.x() + dx, m_targetPos.y() + dy);
        update();
    }

    ToastTone m_tone = ToastTone::kInfo;
    QGraphicsOpacityEffect* m_effect = nullptr;
    SpringAnimator m_progress;
    double m_currentProgress = 0.0;
    QPoint m_targetPos;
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

void ToastHost::setBottomOffset(int pixels) {
    m_bottomOffset = qMax(16, pixels);
    reposition();
}

void ToastHost::notify(const QString& title, const QString& detail, ToastTone tone) {
    if (title.trimmed().isEmpty() && detail.trimmed().isEmpty()) {
        return;
    }
    const QString shownTitle = title.trimmed().isEmpty() ? detail.trimmed() : title.trimmed();
    const QString shownDetail = title.trimmed().isEmpty() ? QString() : detail.trimmed();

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
    const int slidePadX = theme.scaled(42.0);
    const int slidePadY = theme.scaled(12.0);
    int totalHeight = 0;
    int maxWidth = 0;
    for (ToastCard* card : m_cards) {
        card->adjustSize();
        totalHeight += card->height();
        maxWidth = qMax(maxWidth, card->width());
    }
    totalHeight += qMax(0, static_cast<int>(m_cards.size()) - 1) * gap;

    const int hostW = maxWidth + slidePadX + 4;
    const int hostH = totalHeight + slidePadY + 4;
    const int x = qMax(0, p->width() - maxWidth - margin - 2);
    const int y = qMax(margin, p->height() - totalHeight - m_bottomOffset - 2);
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
