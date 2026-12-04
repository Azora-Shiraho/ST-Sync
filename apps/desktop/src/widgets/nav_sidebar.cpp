#include "widgets/nav_sidebar.hpp"

#include <QEnterEvent>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include "widgets/flow_layout.hpp"

#include <algorithm>
#include <cmath>

#include "app/theme.hpp"

namespace stsync::desktop {
namespace {

// Paints one themed icon and follows theme changes; no signals, so no Q_OBJECT.
class IconView : public QWidget {
public:
    IconView(Icon icon, int size, QWidget* parent) : QWidget(parent), m_icon(icon), m_size(size) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            updateGeometry();
            update();
        });
    }

    QSize sizeHint() const override {
        const int side = Theme::instance().scaled(m_size);
        return QSize(side, side);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const QPixmap pixmap =
            iconPixmap(m_icon, Theme::instance().scaled(m_size), Theme::instance().tokens().accent, devicePixelRatioF());
        QPainter painter(this);
        const double drawW = pixmap.width() / pixmap.devicePixelRatio();
        const double drawH = pixmap.height() / pixmap.devicePixelRatio();
        painter.drawPixmap(QRectF((width() - drawW) / 2.0, (height() - drawH) / 2.0, drawW, drawH),
                           pixmap, QRectF(0, 0, pixmap.width(), pixmap.height()));
    }

private:
    Icon m_icon;
    int m_size = 16;
};

}  // namespace

SidebarNav::SidebarNav(QWidget* parent) : QWidget(parent) {
    setAccessibleName(QStringLiteral("主导航"));
    setAccessibleDescription(QStringLiteral("酒馆、同步、环境、设置。使用上下方向键切换页面。"));
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAttribute(Qt::WA_Hover, true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    setMinimumWidth(Theme::instance().sidebarMinWidth());

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_header = new QWidget(this);
    auto* headerLayout = new QHBoxLayout(m_header);
    const Theme& theme = Theme::instance();
    headerLayout->setContentsMargins(theme.scaled(theme.tokens().spaceLg),
                                     theme.scaled(theme.tokens().spaceLg),
                                     theme.scaled(theme.tokens().spaceMd),
                                     theme.scaled(theme.tokens().spaceSm));
    headerLayout->setSpacing(theme.scaled(theme.tokens().spaceSm));
    headerLayout->addWidget(new IconView(Icon::kSync, 22, m_header));
    auto* titleColumn = new QVBoxLayout();
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(theme.scaled(2.0));
    auto* appTitle = new Label(QStringLiteral("ST-Sync"), TextRole::kSection, m_header);
    titleColumn->addWidget(appTitle);
    headerLayout->addLayout(titleColumn, 1);
    layout->addWidget(m_header);
    layout->addStretch(1);
    m_primaryGroup = new Label(QStringLiteral("导航"), TextRole::kCaption, this);
    m_preferencesGroup = new Label(QStringLiteral("更多"), TextRole::kCaption, this);
    m_primaryGroup->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_preferencesGroup->setAttribute(Qt::WA_TransparentForMouseEvents);

    // Compact clickable last-sync status widget with short refreshing spinner + completion check animation.
    class LastSyncStatusButton final : public QAbstractButton {
    public:
        explicit LastSyncStatusButton(QWidget* parent = nullptr) : QAbstractButton(parent) {
            setCursor(Qt::PointingHandCursor);
            setAttribute(Qt::WA_Hover, true);
            setToolTip(QStringLiteral("点击刷新上次同步时间"));
            setAccessibleName(QStringLiteral("上次同步时间"));
            setText(QStringLiteral("尚未同步"));
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            m_timer = new QTimer(this);
            m_timer->setInterval(16);
            connect(m_timer, &QTimer::timeout, this, [this] {
                if (m_phase == 1) {
                    m_elapsed += 0.016;
                    if (m_elapsed >= 0.48) {
                        m_phase = 2;
                        m_elapsed = 0.0;
                    }
                } else if (m_phase == 2) {
                    m_elapsed += 0.016;
                    if (m_elapsed >= 0.85) {
                        m_phase = 0;
                        m_elapsed = 0.0;
                        m_timer->stop();
                    }
                }
                update();
            });
            connect(this, &QAbstractButton::clicked, this, [this] {
                if (Theme::instance().reduceMotion()) {
                    return;
                }
                m_phase = 1;
                m_elapsed = 0.0;
                if (!m_timer->isActive()) m_timer->start();
                update();
            });
            connect(&Theme::instance(), &Theme::changed, this, [this] {
                updateGeometry();
                update();
            });
        }

        QSize sizeHint() const override {
            const Theme& theme = Theme::instance();
            const QFontMetricsF fm(theme.fontCaption());
            return QSize(static_cast<int>(std::ceil(fm.horizontalAdvance(text()))) + theme.scaled(24.0),
                         qMax(theme.scaled(26.0), static_cast<int>(std::ceil(fm.height())) + theme.scaled(8.0)));
        }

    protected:
        void enterEvent(QEnterEvent* event) override {
            QAbstractButton::enterEvent(event);
            m_hovered = true;
            update();
        }
        void leaveEvent(QEvent* event) override {
            QAbstractButton::leaveEvent(event);
            m_hovered = false;
            update();
        }
        void paintEvent(QPaintEvent*) override {
            const Theme& theme = Theme::instance();
            const ThemeTokens& t = theme.tokens();
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing, true);
            const QRectF r = QRectF(rect());
            const double padL = theme.scaled(6.0);
            const double iconSz = theme.scaled(12.0);
            const double gap = theme.scaled(6.0);

            painter.setFont(theme.fontCaption());
            const QFontMetricsF fm(theme.fontCaption());
            const QColor fg = (m_phase == 1) ? t.accent
                            : (m_phase == 2) ? t.success
                            : m_hovered      ? t.textPrimary
                                             : t.textSecondary;
            painter.setPen(fg);
            const QString display = (m_phase == 1) ? QStringLiteral("刷新中…") : text();
            const double maxTextW = qMax(0.0, r.right() - padL - iconSz - gap);
            const QString elided = fm.elidedText(display, Qt::ElideRight, maxTextW);
            const QRectF textRect(padL, r.top(), maxTextW, r.height());
            painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);

            // Place the spinner / completion check on the RIGHT of the text so the label never jumps horizontally.
            const double iconX = padL + fm.horizontalAdvance(elided) + gap + iconSz / 2.0;
            const QPointF iconCenter(iconX, r.center().y());
            if (m_phase == 1) {
                paintVectorSpinner(painter, iconCenter, iconSz, m_elapsed, t.accent);
            } else if (m_phase == 2) {
                const double fadeIn = std::clamp(m_elapsed / 0.18, 0.0, 1.0);
                const double fadeOut = std::clamp((0.85 - m_elapsed) / 0.28, 0.0, 1.0);
                const double alpha = std::min(fadeIn, fadeOut);
                const double popScale = 0.78 + 0.22 * fadeIn;
                painter.save();
                painter.setOpacity(alpha);
                paintAnimatedIcon(painter, Icon::kCheck, iconCenter, iconSz * popScale, t.success, 0.0, 0.0, true);
                painter.restore();
            }
        }

    private:
        QTimer* m_timer = nullptr;
        int m_phase = 0;  // 0=idle, 1=refreshing spinner, 2=done check
        double m_elapsed = 0.0;
        bool m_hovered = false;
    };

    // Single-row compact footer (no top divider): clickable last-sync refresh on left, Settings gear on right.
    m_footer = new QWidget(this);
    auto* footerOuter = new QVBoxLayout(m_footer);
    footerOuter->setContentsMargins(theme.scaled(theme.tokens().spaceMd), 0,
                                    theme.scaled(theme.tokens().spaceMd),
                                    theme.scaled(theme.tokens().spaceSm));
    footerOuter->setSpacing(0);

    auto* footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(theme.scaled(theme.tokens().spaceXs));

    auto* lastSyncBtn = new LastSyncStatusButton(m_footer);
    connect(lastSyncBtn, &QAbstractButton::clicked, this, &SidebarNav::lastSyncClicked);
    m_lastSyncButton = lastSyncBtn;
    footerRow->addWidget(lastSyncBtn, 1, Qt::AlignVCenter);

    m_settingsButton = new Button(QString(), m_footer);
    m_settingsButton->setVariant(Button::Variant::kGhost);
    m_settingsButton->setIcon(Icon::kNavigationSettings);
    m_settingsButton->setIconOnly(true);
    m_settingsButton->setCompact(true);
    m_settingsButton->setTooltipAndName(QStringLiteral("设置"));
    connect(m_settingsButton, &QAbstractButton::clicked, this, [this] {
        if (m_items.size() > 3) {
            setCurrentIndex(3);
        }
    });
    footerRow->addWidget(m_settingsButton, 0, Qt::AlignVCenter);
    footerOuter->addLayout(footerRow);
    layout->addWidget(m_footer);
    updateProfileElide();

    m_indicator.setResponse(theme.tokens().motionNavIndicator);
    m_indicator.setDampingRatio(theme.tokens().dampingDefault);
    connect(&m_indicator, &SpringAnimator::valueChanged, this, [this](double value) {
        const double rowHeight = Theme::instance().scaled(Theme::instance().tokens().navItemHeight);
        const auto indicatorBounds = [&](double position) {
            return QRectF(m_itemArea.left(), indicatorTop(position),
                          m_itemArea.width(), rowHeight).toAlignedRect().adjusted(-2, -2, 2, 2);
        };
        const QRect dirty = indicatorBounds(m_indicatorIndex).united(indicatorBounds(value));
        m_indicatorIndex = value;
        update(dirty);
    });
    m_press.setResponse(theme.tokens().motionPressRelease);
    connect(&m_press, &SpringAnimator::valueChanged, this, [this](double value) {
        m_pressAmount = value;
        if (m_pressed >= 0 && m_pressed < m_items.size())
            update(m_items[m_pressed].rect.toAlignedRect().adjusted(-2, -2, 2, 2));
    });
    connect(&Theme::instance(), &Theme::changed, this, [this] { refreshTheme(); });
}

void SidebarNav::addItem(Icon icon, const QString& title) {
    Item item;
    item.icon = icon;
    item.title = title;
    item.hover = new SpringAnimator(this);
    item.hover->setCatchUp(true);
    item.hover->setResponse(Theme::instance().tokens().motionHover);
    const int index = m_items.size();
    connect(item.hover, &SpringAnimator::valueChanged, this, [this, index](double value) {
        if (index < m_items.size()) {
            m_items[index].hoverAmount = value;
            update(m_items[index].rect.toAlignedRect().adjusted(-2, -2, 2, 2));
        }
    });
    m_items.append(item);
    if (m_items.size() == 1) {
        m_indicator.jumpTo(0.0);
    }
    relayoutItems();
    updateGeometry();
    update();
}

void SidebarNav::refreshTheme() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_indicator.setResponse(t.motionNavIndicator);
    m_indicator.setImmediate(theme.reduceMotion());
    m_press.setResponse(t.motionPressRelease);
    for (Item& item : m_items) {
        if (item.hover != nullptr) {
            item.hover->setResponse(t.motionHover);
            item.hover->setImmediate(theme.reduceMotion());
        }
    }
    setMinimumWidth(theme.sidebarMinWidth());
    updateProfileElide();
    relayoutItems();
    updateGeometry();
    update();
}

QSize SidebarNav::sizeHint() const {
    return QSize(Theme::instance().sidebarWidth(), 0);
}

void SidebarNav::setCurrentIndex(int index) {
    if (m_items.isEmpty()) {
        return;
    }
    // Qt 6 sizes are qsizetype, so the bound is narrowed before clamping.
    const int clamped = std::clamp(index, 0, static_cast<int>(m_items.size()) - 1);
    if (clamped == m_current) {
        return;
    }
    m_current = clamped;
    if (m_current < 3) {
        m_indicator.setImmediate(Theme::instance().reduceMotion());
        m_indicator.animateTo(static_cast<double>(m_current));
    }
    if (m_settingsButton != nullptr) {
        m_settingsButton->setVariant(m_current == 3 ? Button::Variant::kSubtle
                                                    : Button::Variant::kGhost);
    }
    update();
    emit currentChanged(m_current);
}

void SidebarNav::setProfile(const QString&, const QString&) {
}

void SidebarNav::setConnection(const QString&, StatusPill::Tone) {
}

void SidebarNav::setLastSyncText(const QString& text) {
    if (m_lastSyncButton != nullptr) {
        m_lastSyncButton->setText(text.isEmpty() ? QStringLiteral("尚未同步") : text);
    }
}

void SidebarNav::updateProfileElide() {
    if (m_lastSyncButton != nullptr) {
        m_lastSyncButton->updateGeometry();
        m_lastSyncButton->update();
    }
}

void SidebarNav::relayoutItems() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int margin = theme.scaled(t.spaceMd);
    const int headerH = m_header != nullptr ? qMax(m_header->height(), m_header->sizeHint().height()) : 0;
    double top = headerH + theme.scaled(t.spaceSm);
    const double itemHeight = theme.scaled(t.navItemHeight);
    m_primaryGroup->hide();
    m_preferencesGroup->hide();
    const double firstTop = top;
    const int topCount = qMin(3, static_cast<int>(m_items.size()));
    for (int index = 0; index < m_items.size(); ++index) {
        Item& item = m_items[index];
        if (index < topCount) {
            item.rect = QRectF(margin, top, qMax(0, width() - 2 * margin), itemHeight - 4.0);
            top += itemHeight;
        } else {
            // Index 3 (设置) is rendered as the compact gear icon button in m_footer.
            item.rect = QRectF();
        }
    }
    m_itemArea = QRectF(margin, firstTop,
                        qMax(0, width() - 2 * margin), qMax(0.0, top - firstTop));
}

double SidebarNav::itemTop(int index) const {
    if (index < 0 || index >= m_items.size()) {
        return 0.0;
    }
    return m_items[index].rect.top();
}

double SidebarNav::indicatorTop(double position) const {
    if (m_items.isEmpty()) return 0.0;
    const double bounded = std::clamp(position, 0.0, static_cast<double>(m_items.size() - 1));
    const int lower = static_cast<int>(std::floor(bounded));
    const int upper = std::min(lower + 1, static_cast<int>(m_items.size()) - 1);
    return itemTop(lower) + (itemTop(upper) - itemTop(lower)) * (bounded - lower);
}

int SidebarNav::indexAt(const QPointF& position) const {
    for (int i = 0; i < m_items.size(); ++i) {
        if (m_items[i].rect.contains(position)) {
            return i;
        }
    }
    return -1;
}

void SidebarNav::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateProfileElide();
    relayoutItems();
}

void SidebarNav::paintEvent(QPaintEvent* event) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QColor sidebarTone = withAlpha(t.sidebar, t.materialAlpha);
    painter.fillRect(rect(), sidebarTone);
    painter.fillRect(QRect(width() - 1, 0, 1, height()), t.border);

    // Selection indicator: one spring-driven tinted pill for the top workspace items.
    const int topCount = qMin(3, static_cast<int>(m_items.size()));
    if (topCount > 0 && m_current < topCount) {
        const double itemHeight = theme.scaled(t.navItemHeight);
        const double y = indicatorTop(qMin(m_indicatorIndex, static_cast<double>(topCount - 1)));
        const QRectF indicator(m_itemArea.left(), y, m_itemArea.width(), itemHeight - 4.0);
        painter.setPen(Qt::NoPen);
        painter.setBrush(t.accentSoft);
        painter.drawRoundedRect(indicator, t.radiusControl, t.radiusControl);
    }

    for (int i = 0; i < topCount; ++i) {
        const Item& item = m_items[i];
        if (!event->region().intersects(item.rect.toAlignedRect().adjusted(-2, -2, 2, 2))) continue;
        const bool selected = i == m_current;
        const double hover = item.hoverAmount;
        const double press = i == m_pressed ? m_pressAmount : 0.0;

        if (!selected && (hover > 0.01 || press > 0.01)) {
            QColor background = blend(sidebarTone, t.hover, hover);
            background = blend(background, t.pressed, press);
            painter.setPen(Qt::NoPen);
            painter.setBrush(background);
            painter.drawRoundedRect(item.rect, t.radiusControl, t.radiusControl);
        }

        QFont font = theme.fontBody();
        if (selected) {
            font.setWeight(QFont::DemiBold);
        }
        QColor color = selected ? t.accent : t.textSecondary;
        if (!isEnabled()) {
            color = t.textDisabled;
        }
        const int inset = theme.scaled(t.spaceMd);
        const QPixmap pixmap = iconPixmap(item.icon, t.iconMd, color, devicePixelRatioF());
        paintIconText(painter, item.rect.adjusted(inset, 0, -theme.scaled(t.spaceSm), 0), pixmap, true,
                      item.title, font, color, Qt::AlignLeft | Qt::AlignVCenter, theme.scaled(10),
                      true);
    }

    if (hasFocus() && !m_items.isEmpty() && m_current < m_items.size()) {
        QPen pen(t.focus);
        pen.setWidthF(t.focusRingWidth);
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(m_items[m_current].rect, t.radiusControl, t.radiusControl);
    }
}

void SidebarNav::mousePressEvent(QMouseEvent* event) {
    const int index = indexAt(event->position());
    if (index < 0 || event->button() != Qt::LeftButton) {
        return;
    }
    m_pressed = index;
    m_press.jumpTo(1.0);  // immediate feedback on press
    setFocus(Qt::MouseFocusReason);
    update();
}

void SidebarNav::mouseMoveEvent(QMouseEvent* event) {
    const int index = indexAt(event->position());
    if (index != m_hover) {
        if (m_hover >= 0 && m_hover < m_items.size() && m_items[m_hover].hover != nullptr) {
            m_items[m_hover].hover->animateTo(0.0);
        }
        m_hover = index;
        if (m_hover >= 0 && m_items[m_hover].hover != nullptr) {
            m_items[m_hover].hover->animateTo(1.0);
        }
    }
    if (m_pressed >= 0 && index != m_pressed) {
        // Moving off the item cancels the pending selection.
        m_press.animateTo(0.0);
    } else if (m_pressed >= 0) {
        m_press.jumpTo(1.0);
    }
    QWidget::mouseMoveEvent(event);
}

void SidebarNav::mouseReleaseEvent(QMouseEvent* event) {
    const int index = indexAt(event->position());
    if (m_pressed >= 0 && index == m_pressed) {
        setCurrentIndex(index);
    }
    m_pressed = -1;
    m_press.animateTo(0.0);
    update();
    QWidget::mouseReleaseEvent(event);
}

void SidebarNav::leaveEvent(QEvent* event) {
    if (m_hover >= 0 && m_hover < m_items.size() && m_items[m_hover].hover != nullptr) {
        m_items[m_hover].hover->animateTo(0.0);
    }
    m_hover = -1;
    if (m_pressed >= 0) {
        const int previousPressed = m_pressed;
        m_pressed = -1;
        m_press.animateTo(0.0);
        // The press callback no longer has an active row to invalidate. Clear
        // the last pressed row even when there was no corresponding hover.
        if (previousPressed < m_items.size())
            update(m_items[previousPressed].rect.toAlignedRect().adjusted(-2, -2, 2, 2));
    }
    QWidget::leaveEvent(event);
}

void SidebarNav::keyPressEvent(QKeyEvent* event) {
    switch (event->key()) {
        case Qt::Key_Up:
            setCurrentIndex(m_current - 1);
            return;
        case Qt::Key_Down:
            setCurrentIndex(m_current + 1);
            return;
        case Qt::Key_Home:
            setCurrentIndex(0);
            return;
        case Qt::Key_End:
            setCurrentIndex(m_items.size() - 1);
            return;
        default:
            break;
    }
    QWidget::keyPressEvent(event);
}

void SidebarNav::focusInEvent(QFocusEvent* event) {
    QWidget::focusInEvent(event);
    update();
}

void SidebarNav::focusOutEvent(QFocusEvent* event) {
    QWidget::focusOutEvent(event);
    update();
}

}  // namespace stsync::desktop
