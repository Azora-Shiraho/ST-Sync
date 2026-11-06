#include "widgets/nav_sidebar.hpp"

#include <QEnterEvent>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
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
    setAccessibleDescription(QStringLiteral("本机与设备：我的酒馆、安装与更新、设备与同步。偏好与记录：应用设置、运行记录。使用上下方向键切换页面。"));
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
    auto* appSubtitle = new Label(QStringLiteral("本机酒馆 · 设备同步"), TextRole::kCaption, m_header);
    titleColumn->addWidget(appTitle);
    titleColumn->addWidget(appSubtitle);
    headerLayout->addLayout(titleColumn, 1);
    layout->addWidget(m_header);
    layout->addStretch(1);
    m_primaryGroup = new Label(QStringLiteral("本机与设备"), TextRole::kCaption, this);
    m_preferencesGroup = new Label(QStringLiteral("偏好与记录"), TextRole::kCaption, this);
    m_primaryGroup->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_preferencesGroup->setAttribute(Qt::WA_TransparentForMouseEvents);

    // The footer carries one compact information block (material space name and
    // path, the path only when one exists) and one status row with a labeled
    // action. Nothing that is already visible elsewhere is repeated here.
    m_footer = new QWidget(this);
    auto* footerLayout = new QVBoxLayout(m_footer);
    footerLayout->setContentsMargins(theme.scaled(theme.tokens().spaceMd), 0,
                                     theme.scaled(theme.tokens().spaceMd),
                                     theme.scaled(theme.tokens().spaceMd));
    footerLayout->setSpacing(theme.scaled(theme.tokens().spaceSm));
    footerLayout->addWidget(new Divider(m_footer));

    auto* profileRow = new QHBoxLayout();
    profileRow->setContentsMargins(0, 0, 0, 0);
    profileRow->setSpacing(theme.scaled(theme.tokens().spaceSm));
    profileRow->addWidget(new IconView(Icon::kFolder, 16, m_footer), 0, Qt::AlignTop);
    auto* profileColumn = new QVBoxLayout();
    profileColumn->setContentsMargins(0, 0, 0, 0);
    profileColumn->setSpacing(theme.scaled(2.0));
    m_profileName = new Label(QStringLiteral("未选择目录"), TextRole::kBody, m_footer);
    m_profilePath = new Label(QString(), TextRole::kPath, m_footer);
    m_profilePath->setSelectable(true);
    m_profilePath->hide();
    profileColumn->addWidget(m_profileName);
    profileColumn->addWidget(m_profilePath);
    profileRow->addLayout(profileColumn, 1);
    footerLayout->addLayout(profileRow);

    // A wrapping row: a narrow sidebar stacks the status and its action instead
    // of squeezing the labeled button below its own text.
    auto* connectionRow = new FlowLayout();
    connectionRow->setContentsMargins(0, 0, 0, 0);
    connectionRow->setSpacing(theme.scaled(theme.tokens().spaceSm));
    m_connection = new StatusPill(m_footer);
    m_connection->setStatus(Icon::kLink, QStringLiteral("未连接"), StatusPill::Tone::kNeutral);
    connectionRow->addWidget(m_connection);
    auto* checkButton = new Button(QStringLiteral("检测"), m_footer);
    checkButton->setVariant(Button::Variant::kGhost);
    checkButton->setIcon(Icon::kRefresh);
    checkButton->setCompact(true);
    checkButton->setTooltipAndName(QStringLiteral("重新检测连接"));
    connect(checkButton, &QAbstractButton::clicked, this, &SidebarNav::connectionCheckRequested);
    connectionRow->addWidget(checkButton);
    footerLayout->addLayout(connectionRow);
    layout->addWidget(m_footer);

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
    m_indicator.setImmediate(Theme::instance().reduceMotion());
    m_indicator.animateTo(static_cast<double>(m_current));
    update();
    emit currentChanged(m_current);
}

void SidebarNav::setProfile(const QString& name, const QString& path) {
    m_profileNameFull = name;
    m_profilePathFull = path;
    m_profileName->setText(name.isEmpty() ? QStringLiteral("未选择目录") : name);
    updateProfileElide();
}

void SidebarNav::setConnection(const QString& text, StatusPill::Tone tone) {
    m_connection->setStatus(tone == StatusPill::Tone::kSuccess ? Icon::kLink : Icon::kClose, text,
                            tone);
}

void SidebarNav::updateProfileElide() {
    const Theme& theme = Theme::instance();
    const int available = qMax(theme.scaled(60.0), width() - theme.scaled(72.0));
    const QFontMetricsF metrics(theme.fontMono());
    if (m_profilePathFull.isEmpty()) {
        m_profilePath->clear();
        m_profilePath->setToolTip(QString());
        m_profilePath->hide();
        return;
    }
    m_profilePath->show();
    m_profilePath->setText(metrics.elidedText(m_profilePathFull, Qt::ElideMiddle, available));
    m_profilePath->setToolTip(m_profilePathFull);
}

void SidebarNav::relayoutItems() {
    const Theme& theme = Theme::instance();
    const int margin = theme.scaled(theme.tokens().spaceMd);
    const int headerBottom = m_header != nullptr ? m_header->geometry().bottom() : 0;
    const int footerTop = m_footer != nullptr && m_footer->isVisible() ? m_footer->geometry().top()
                                                                      : height();
    double top = headerBottom + theme.scaled(theme.tokens().spaceSm);
    const double itemHeight = theme.scaled(theme.tokens().navItemHeight);
    const double maxTop = footerTop - theme.scaled(theme.tokens().spaceSm);
    const int groupHeight = qMax(theme.scaled(24.0), m_primaryGroup->sizeHint().height() + theme.scaled(6.0));
    m_primaryGroup->setGeometry(margin + theme.scaled(4.0), static_cast<int>(top),
        qMax(0, width() - 2 * margin), groupHeight);
    top += groupHeight;
    const double firstTop = top;
    m_preferencesGroup->setVisible(m_items.size() > 3);
    for (int index = 0; index < m_items.size(); ++index) {
        Item& item = m_items[index];
        if (index == 3) {
            top += theme.scaled(theme.tokens().spaceMd);
            m_preferencesGroup->setGeometry(margin + theme.scaled(4.0), static_cast<int>(top),
                qMax(0, width() - 2 * margin), groupHeight);
            top += groupHeight;
        }
        item.rect = QRectF(margin, top, qMax(0, width() - 2 * margin), itemHeight - 2.0);
        top += itemHeight;
    }
    m_itemArea = QRectF(margin, firstTop,
                        qMax(0, width() - 2 * margin), qMax(0.0, maxTop - top));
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

    // Selection indicator: one spring, moved from its live position.
    if (!m_items.isEmpty()) {
        const double itemHeight = theme.scaled(t.navItemHeight);
        const double y = indicatorTop(m_indicatorIndex);
        const QRectF indicator(m_itemArea.left(), y, m_itemArea.width(), itemHeight - 2.0);
        painter.setPen(Qt::NoPen);
        // Neutral selection surface: the accent lives in the left bar and the
        // label colour, so a whole saturated block never dominates the sidebar.
        painter.setBrush(blend(t.sidebar, t.neutralSoft, 1.0));
        painter.drawRoundedRect(indicator, t.radiusControl, t.radiusControl);
    }

    for (int i = 0; i < m_items.size(); ++i) {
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

        if (selected) {
            // Selection is expressed by a bar, a tinted surface and weight, so
            // it never depends on color alone.
            const QRectF bar(item.rect.left() + 1.0, item.rect.top() + 8.0, 3.0,
                             qMax(6.0, item.rect.height() - 16.0));
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.accent);
            painter.drawRoundedRect(bar, 1.5, 1.5);
        }

        QFont font = theme.fontBody();
        if (selected) {
            font.setWeight(QFont::Medium);
        }
        QColor color = selected ? t.accent : t.textPrimary;
        if (!isEnabled()) {
            color = t.textDisabled;
        }
        const int inset = theme.scaled(t.spaceMd) + (selected ? theme.scaled(2.0) : 0.0);
        const QPixmap pixmap = iconPixmap(item.icon, t.iconMd, color, devicePixelRatioF());
        paintIconText(painter, item.rect.adjusted(inset, 0, -theme.scaled(t.spaceSm), 0), pixmap, true,
                      item.title, font, color, Qt::AlignLeft | Qt::AlignVCenter, theme.scaled(8),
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
