#include "widgets/context_toolbar.hpp"

#include <QAction>
#include <QHBoxLayout>
#include <QLinearGradient>
#include <QMenu>
#include <QPainter>
#include <QVBoxLayout>

#include "app/theme.hpp"
#include "widgets/flow_layout.hpp"

namespace stsync::desktop {

ContextToolbar::ContextToolbar(QWidget* parent) : QWidget(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    auto* layout = new FlowLayout();
    root->addLayout(layout);
    layout->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceSm),
                               theme.scaled(t.contentMargin), theme.scaled(t.spaceSm));
    layout->setSpacing(theme.scaled(t.spaceSm));

    auto* titleColumn = new QVBoxLayout();
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(theme.scaled(2.0));
    m_title = new Label(QStringLiteral("酒馆"), TextRole::kTitle, this);
    m_subtitle = new Label(QString(), TextRole::kCaption, this);
    titleColumn->addWidget(m_title);
    titleColumn->addWidget(m_subtitle);
    layout->addLayout(titleColumn);

    m_status = new StatusPill(this);
    m_status->setStatus(Icon::kLink, QStringLiteral("未连接"), StatusPill::Tone::kNeutral);
    layout->addWidget(m_status);

    m_primarySlot = new QHBoxLayout();
    m_primarySlot->setContentsMargins(0, 0, 0, 0);
    m_primarySlot->setSpacing(theme.scaled(t.spaceSm));
    layout->addLayout(m_primarySlot);

    m_secondarySlot = new FlowLayout();
    m_secondarySlot->setContentsMargins(theme.scaled(t.contentMargin), 0,
        theme.scaled(t.contentMargin), theme.scaled(t.spaceSm));
    m_secondarySlot->setSpacing(theme.scaled(t.spaceSm));
    root->addLayout(m_secondarySlot);

    m_demoButton = new Button(QStringLiteral("演示数据"), this);
    m_demoButton->setVariant(Button::Variant::kGhost);
    m_demoButton->setIcon(Icon::kInfo);
    m_demoButton->setTooltipAndName(QStringLiteral("预览数据入口（与正式业务状态分开）"));
    auto* demoMenu = new SpringMenu(m_demoButton);
    m_demoMenu = demoMenu;
    QAction* loadAction = demoMenu->addAction(QStringLiteral("载入 32000 条模拟差异"));
    QAction* clearAction = demoMenu->addAction(QStringLiteral("清空模拟差异"));
    demoMenu->addSeparator();
    QAction* setupAction = demoMenu->addAction(QStringLiteral("打开首次设置流程"));
    demoMenu->addAction(QStringLiteral("（预览入口不写入业务状态）"))->setEnabled(false);
    // Button is not a QToolButton, so the menu is opened from the click handler
    // and follows the instant press feedback of every other button.
    connect(m_demoButton, &QAbstractButton::clicked, this, &ContextToolbar::popupDemoMenu);
    connect(loadAction, &QAction::triggered, this, &ContextToolbar::demoDataRequested);
    connect(clearAction, &QAction::triggered, this, &ContextToolbar::demoDataCleared);
    connect(setupAction, &QAction::triggered, this, &ContextToolbar::onboardingRequested);
    layout->addWidget(m_demoButton);

    m_themeButton = new Button(QString(), this);
    m_themeButton->setVariant(Button::Variant::kGhost);
    m_themeButton->setIcon(Icon::kShield);
    m_themeButton->setIconOnly(true);
    m_themeButton->setCompact(true);
    m_themeButton->setTooltipAndName(QStringLiteral("切换外观：跟随系统 / 浅色 / 深色（Ctrl+D）"));
    connect(m_themeButton, &QAbstractButton::clicked, this, &ContextToolbar::themeQuickSwitchRequested);
    layout->addWidget(m_themeButton);

    m_setupButton = new Button(QString(), this);
    m_setupButton->setVariant(Button::Variant::kGhost);
    m_setupButton->setIcon(Icon::kFolder);
    m_setupButton->setIconOnly(true);
    m_setupButton->setCompact(true);
    m_setupButton->setTooltipAndName(QStringLiteral("首次设置"));
    connect(m_setupButton, &QAbstractButton::clicked, this, &ContextToolbar::onboardingRequested);
    layout->addWidget(m_setupButton);

    m_taskButton = new Button(QString(), this);
    m_taskButton->setVariant(Button::Variant::kGhost);
    m_taskButton->setIcon(Icon::kTask);
    m_taskButton->setIconOnly(true);
    m_taskButton->setCompact(true);
    m_taskButton->setTooltipAndName(QStringLiteral("展开或收起任务区（Ctrl+T）"));
    connect(m_taskButton, &QAbstractButton::clicked, this, &ContextToolbar::tasksToggleRequested);
    layout->addWidget(m_taskButton);

    connect(&Theme::instance(), &Theme::changed, this, [this] {
        updateGeometry();
        update();
    });
}

void ContextToolbar::setPage(const QString& title, const QString& subtitle) {
    m_title->setText(title);
    m_subtitle->setText(subtitle);
    m_subtitle->setVisible(!subtitle.isEmpty());
}

void ContextToolbar::setPrimaryAction(QWidget* action) {
    if (m_primary == action) {
        return;
    }
    if (m_primary != nullptr) {
        m_primarySlot->removeWidget(m_primary);
        m_primary->hide();
        m_primary->setParent(nullptr);
        m_primary = nullptr;
    }
    if (action != nullptr) {
        action->setParent(this);
        m_primarySlot->addWidget(action, 0, Qt::AlignVCenter);
        action->show();
        m_primary = action;
    }
}

void ContextToolbar::setSecondaryActions(const QVector<QWidget*>& actions) {
    for (QWidget* previous : m_secondary) {
        m_secondarySlot->removeWidget(previous);
        previous->hide();
        previous->setParent(nullptr);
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
}

void ContextToolbar::setConnectionSummary(const QString& text, StatusPill::Tone tone) {
    m_status->setStatus(tone == StatusPill::Tone::kSuccess ? Icon::kLink : Icon::kAlert, text, tone);
}

int ContextToolbar::primaryActionCount() const {
    return m_primary != nullptr ? 1 : 0;
}

QString ContextToolbar::titleText() const {
    return m_title->text();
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
    painter.fillRect(rect(), withAlpha(t.toolbar, t.materialAlpha));

    // A soft scroll edge replaces a hard divider: content scrolls under the
    // floating chrome and only the overlap area is masked.
    const int edge = qMax(2, theme.scaled(6.0));
    QLinearGradient gradient(0, height() - edge, 0, height());
    gradient.setColorAt(0.0, withAlpha(t.border, 0.0));
    gradient.setColorAt(1.0, withAlpha(t.border, 0.85));
    painter.fillRect(QRect(0, height() - edge, width(), edge), gradient);
}

}  // namespace stsync::desktop
