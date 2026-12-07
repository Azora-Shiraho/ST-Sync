#include "widgets/context_toolbar.hpp"

#include <QAction>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QMenu>
#include <QPainter>
#include <QResizeEvent>
#include <QVBoxLayout>

#include "app/theme.hpp"
#include "widgets/flow_layout.hpp"

namespace stsync::desktop {

ContextToolbar::ContextToolbar(QWidget* parent) : QWidget(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    m_root = new QVBoxLayout(this);
    m_root->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(22.0),
                               theme.scaled(t.contentMargin), theme.scaled(8.0));
    m_root->setSpacing(theme.scaled(t.spaceSm));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    // Row 1: where the user is (title + subtitle) and the single primary action
    // of the current page on the right.
    auto* topRow = new QHBoxLayout();
    m_topRow = topRow;
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(theme.scaled(t.spaceMd));
    m_titleSurface = new QWidget(this);
    m_titleSurface->setObjectName(QStringLiteral("contextTitleSurface"));
    auto* titleColumn = new QVBoxLayout(m_titleSurface);
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(theme.scaled(2.0));
    m_title = new Label(QStringLiteral("我的酒馆"), TextRole::kTitle, m_titleSurface);
    m_subtitle = new Label(QString(), TextRole::kCaption, m_titleSurface);
    titleColumn->addWidget(m_title);
    titleColumn->addWidget(m_subtitle);
    topRow->addWidget(m_titleSurface);
    topRow->addStretch(1);

    m_parkingHost = new QWidget(this);
    m_parkingHost->hide();

    m_primarySlot = new QHBoxLayout();
    m_primarySlot->setContentsMargins(0, 0, 0, 0);
    m_primarySlot->setSpacing(theme.scaled(t.spaceSm));
    topRow->addLayout(m_primarySlot);
    m_root->addLayout(topRow);

    // Row 2: one labeled toolbar. Page actions stay on the left and wrap as a
    // whole; the global tools keep their fixed place on the right so they are
    // never hidden by a wrapping page-action row.
    auto* actionRow = new QHBoxLayout();
    actionRow->setContentsMargins(0, 0, 0, 0);
    actionRow->setSpacing(theme.scaled(t.spaceSm));
    m_actionHost = new QWidget(this);
    m_actionHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_secondarySlot = new FlowLayout(m_actionHost);
    m_secondarySlot->setContentsMargins(0, 0, 0, 0);
    m_secondarySlot->setSpacing(theme.scaled(t.spaceSm));
    actionRow->addWidget(m_actionHost, 1);
    m_toolRow = new QHBoxLayout();
    m_toolRow->setContentsMargins(0, 0, 0, 0);
    m_toolRow->setSpacing(theme.scaled(t.spaceSm));
    actionRow->addLayout(m_toolRow, 0);
    m_root->addLayout(actionRow);

    m_demoButton = new Button(QStringLiteral("预览数据"), this);
    m_demoButton->setObjectName(QStringLiteral("previewDataEntry"));
    m_demoButton->setVariant(Button::Variant::kGhost);
    m_demoButton->setIcon(Icon::kInfo);
    m_demoButton->setCompact(true);
    m_demoButton->setTooltipAndName(QStringLiteral("载入或清空预览数据（不影响真实数据）"));
    auto* demoMenu = new SpringMenu(m_demoButton);
    m_demoMenu = demoMenu;
    QAction* loadAction = demoMenu->addAction(QStringLiteral("载入预览数据（32000 条模拟差异）"));
    QAction* clearAction = demoMenu->addAction(QStringLiteral("清空预览数据"));
    demoMenu->addSeparator();
    demoMenu->addAction(QStringLiteral("仅用于界面预览，不影响本地数据"))->setEnabled(false);
    // Button is not a QToolButton, so the menu is opened from the click handler
    // and follows the instant press feedback of every other button.
    connect(m_demoButton, &QAbstractButton::clicked, this, &ContextToolbar::popupDemoMenu);
    connect(loadAction, &QAction::triggered, this, &ContextToolbar::demoDataRequested);
    connect(clearAction, &QAction::triggered, this, &ContextToolbar::demoDataCleared);
    // Preview data is an explicit verification opt-in, never standard chrome.
    m_demoButton->setVisible(qEnvironmentVariable("STSYNC_UI_PREVIEW") == QStringLiteral("1"));
    m_toolRow->addWidget(m_demoButton, 0, Qt::AlignVCenter);

    m_moreButton = new Button(QStringLiteral("更多"), this);
    m_moreButton->setObjectName(QStringLiteral("moreToolsEntry"));
    m_moreButton->setVariant(Button::Variant::kGhost);
    m_moreButton->setCompact(true);
    auto* moreMenu = new SpringMenu(m_moreButton);
    m_moreMenu = moreMenu;
    connect(m_moreButton, &QAbstractButton::clicked, this, [this] {
        if (m_moreMenu != nullptr && m_moreButton != nullptr) {
            m_moreMenu->popup(m_moreButton->mapToGlobal(QPoint(0, m_moreButton->height())));
        }
    });
    // No global actions remain after moving setup to its contextual entry.
    m_moreButton->hide();
    m_toolRow->addWidget(m_moreButton, 0, Qt::AlignVCenter);

    connect(&Theme::instance(), &Theme::changed, this, [this] {
        updateHeight();
        updateGeometry();
        update();
    });
    updateHeight();
}

void ContextToolbar::setContext(const QString& title, const QString& subtitle,
                                QWidget* primary, const QVector<QWidget*>& secondary) {
    m_updatingContext = true;
    setPage(title, subtitle);
    setPrimaryAction(primary);
    setSecondaryActions(secondary);
    m_updatingContext = false;
    updateHeight();
}

void ContextToolbar::setPage(const QString& title, const QString& subtitle) {
    m_title->setText(title);
    m_subtitle->setText(subtitle);
    m_subtitle->setVisible(!subtitle.isEmpty());
    updateHeight();
}

void ContextToolbar::setPrimaryAction(QWidget* action) {
    if (m_primary == action) {
        return;
    }
    if (m_primary != nullptr) {
        m_primarySlot->removeWidget(m_primary);
        m_primary->hide();
        m_primary->setParent(m_parkingHost);
        m_primary = nullptr;
    }
    if (action != nullptr) {
        action->setParent(this);
        m_primarySlot->addWidget(action, 0, Qt::AlignVCenter);
        action->show();
        m_primary = action;
    }
    updateHeight();
}

void ContextToolbar::setSecondaryActions(const QVector<QWidget*>& actions) {
    for (QWidget* previous : m_secondary) {
        m_secondarySlot->removeWidget(previous);
        previous->hide();
        previous->setParent(m_parkingHost);
    }
    m_secondary.clear();
    for (QWidget* action : actions) {
        if (action == nullptr) {
            continue;
        }
        action->setParent(this);
        m_secondarySlot->addWidget(action);
        action->show();
        m_secondary.append(action);
    }
    updateHeight();
}

void ContextToolbar::setDemoActive(bool active) {
    if (m_demoButton == nullptr) {
        return;
    }
    m_demoButton->setText(active ? QStringLiteral("预览数据 · 已载入")
                                 : QStringLiteral("预览数据"));
    m_demoButton->setTooltipAndName(
        active ? QStringLiteral("预览数据已载入；从菜单清空，不影响业务状态")
               : QStringLiteral("载入或清空预览数据（不影响本地数据）"));
}

bool ContextToolbar::globalToolsVisible() const {
    return m_demoButton != nullptr && !m_demoButton->text().isEmpty() &&
           m_moreButton != nullptr && !m_moreButton->text().isEmpty() &&
           m_moreMenu != nullptr && !m_moreMenu->actions().isEmpty();
}

int ContextToolbar::primaryActionCount() const {
    return m_primary != nullptr ? 1 : 0;
}

QString ContextToolbar::titleText() const {
    return m_title->text();
}

void ContextToolbar::updateHeight() {
    if (m_updatingContext) return;
    if (m_root == nullptr || m_topRow == nullptr || m_secondarySlot == nullptr ||
        m_toolRow == nullptr || m_actionHost == nullptr) {
        return;
    }
    const Theme& theme = Theme::instance();
    const auto margins = m_root->contentsMargins();
    const int inner = qMax(1, width() - margins.left() - margins.right());
    const bool hasTitle = m_title != nullptr && !m_title->text().isEmpty();
    const bool hasSubtitle = m_subtitle != nullptr && m_subtitle->isVisible();
    const bool hasTopRow = hasTitle || hasSubtitle || m_primary != nullptr;
    if (m_titleSurface != nullptr) {
        m_titleSurface->setVisible(hasTitle || hasSubtitle);
    }
    int topHeight = 0;
    if (hasTitle) {
        topHeight += m_title->sizeHint().height();
    }
    if (hasSubtitle) {
        topHeight += qMax(m_subtitle->sizeHint().height(), m_subtitle->fontMetrics().height())
                     + (hasTitle ? theme.scaled(2.0) : 0);
    }
    if (m_primary != nullptr) {
        topHeight = qMax(topHeight, m_primary->sizeHint().height());
    }
    int toolsWidth = 0;
    int toolCount = 0;
    for (int i = 0; i < m_toolRow->count(); ++i) {
        if (QLayoutItem* item = m_toolRow->itemAt(i)) {
            if (QWidget* w = item->widget(); w != nullptr && !w->isHidden()) {
                toolsWidth += w->sizeHint().width();
                ++toolCount;
            }
        }
    }
    if (toolCount > 1) {
        toolsWidth += (toolCount - 1) * m_toolRow->spacing();
    }
    const bool hasActionRow = !m_secondary.isEmpty() || toolCount > 0;
    m_actionHost->setVisible(hasActionRow);
    int actionHeight = 0;
    if (hasActionRow) {
        const int actionWidth = qMax(theme.scaled(120.0),
                                     inner - toolsWidth - theme.scaled(theme.tokens().spaceSm));
        actionHeight = qMax(m_secondarySlot->heightForWidth(actionWidth),
                            theme.scaled(theme.tokens().controlHeightCompact));
        m_actionHost->setFixedHeight(actionHeight);
    } else {
        m_actionHost->setFixedHeight(0);
    }
    const int total = (!hasTopRow && !hasActionRow)
                          ? 0
                          : (margins.top() + margins.bottom() + topHeight +
                             (hasActionRow ? (hasTopRow ? m_root->spacing() : 0) + actionHeight : 0));
    if (height() != total) {
        setFixedHeight(total);
    }
}

void ContextToolbar::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateHeight();
}

void ContextToolbar::popupDemoMenu() {
    if (m_demoMenu == nullptr || m_demoButton == nullptr) {
        return;
    }
    m_demoMenu->popup(m_demoButton->mapToGlobal(QPoint(0, m_demoButton->height())));
}

void ContextToolbar::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.fillRect(rect(), t.window);
}

}  // namespace stsync::desktop
