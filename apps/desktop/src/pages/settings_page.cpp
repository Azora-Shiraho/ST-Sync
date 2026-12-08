#include "pages/settings_page.hpp"

#include <QAbstractButton>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QEnterEvent>
#include <QFontMetricsF>
#include <QGridLayout>
#include <QSet>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QStandardPaths>
#include <QMessageBox>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QStackedWidget>
#include <QThread>
#include <QTimer>
#include <QToolTip>
#include <QUrl>
#include "runtime/app_state_paths.hpp"
#include <QStringList>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/archive_package.hpp"
#include "engine/profile_store.hpp"
#include "engine/scope_names.hpp"
#include "engine/toolchain.hpp"
#include "app/spring.hpp"
#include "widgets/modal_sheet.hpp"
#include "widgets/toast_host.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/utf8.hpp"
#include "stsync/protocol/limits.hpp"

namespace stsync::desktop {
namespace {

QString text_from_utf8(const std::string& text) {
    if (text.empty()) {
        return QString();
    }
    const QByteArray bytes(text.data(), static_cast<int>(text.size()));
    if (core::utf8::is_well_formed(text)) {
        return QString::fromUtf8(bytes);
    }
    return QString::fromLocal8Bit(bytes);
}

std::string utf8_from_text(const QString& text) {
    const QByteArray bytes = text.toUtf8();
    return std::string(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

QString stable_id(const QString& prefix, const QString& seed) {
    const std::string digest = core::sha256_hex(utf8_from_text(seed));
    return prefix + QString::fromLatin1(digest.substr(0, 16).c_str());
}

QString default_profile_file() {
    const QString directory = app_state_directory(QStandardPaths::AppDataLocation);
    return QDir(directory).filePath(QStringLiteral("profile.json"));
}

// The profile file stores UTF-8 paths; the interface works with native
// separators and a normalized path.
std::string profile_root_text(const QString& path) {
    return utf8_from_text(QDir::toNativeSeparators(QDir::cleanPath(path)));
}

// One settings row: description on the left, its control on the right. This is
// the grouped-row pattern the settings page uses instead of a label stacked on
// top of every control.
QWidget* settingRow(const QString& label, const QString& hint, QWidget* control,
                    QWidget* parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceLg));
    auto* textColumn = new QVBoxLayout();
    textColumn->setContentsMargins(0, 0, 0, 0);
    textColumn->setSpacing(theme.scaled(2.0));
    textColumn->addWidget(new Label(label, TextRole::kBody, row));
    if (!hint.isEmpty()) {
        auto* hintLabel = new Label(hint, TextRole::kCaption, row);
        hintLabel->setWordWrap(true);
        textColumn->addWidget(hintLabel);
    }
    layout->addLayout(textColumn, 1);
    control->setAccessibleName(label);
    control->setParent(row);
    layout->addWidget(control, 0, Qt::AlignVCenter);
    return row;
}

// Circular color swatch row matching Android's AppearanceSettingsPage:
// split circles (background + accent) with an active outer ring around the selected swatch.
class ColorSwatchPicker final : public QWidget {
public:
    explicit ColorSwatchPicker(std::function<void(int)> onSelected, QWidget* parent = nullptr)
        : QWidget(parent), m_onSelected(std::move(onSelected)) {
        setCursor(Qt::PointingHandCursor);
        setMouseTracking(true);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            updateGeometry();
            update();
        });
    }

    void setCurrentIndex(int index) {
        const int clamped = qBound(0, index, kColorPresetCount - 1);
        if (m_current == clamped) return;
        m_current = clamped;
        update();
    }

    QSize sizeHint() const override {
        const int d = Theme::instance().scaled(28.0);
        const int gap = Theme::instance().scaled(10.0);
        return QSize(kColorPresetCount * d + (kColorPresetCount - 1) * gap + 8, d + 8);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const bool dark = theme.isDark();
        const auto& catalog = colorPresetCatalog();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        for (int i = 0; i < kColorPresetCount; ++i) {
            const auto& meta = catalog[static_cast<std::size_t>(i)];
            const QColor bgSwatch = dark ? meta.swatchBgDark : meta.swatchBgLight;
            const QColor accentSwatch = dark ? meta.swatchAccentDark : meta.swatchAccentLight;
            const QRectF r = swatchRect(i);
            // Split circle: left half shows the theme's window background, right half shows its accent.
            painter.save();
            QPainterPath clip;
            clip.addEllipse(r);
            painter.setClipPath(clip);
            painter.setPen(Qt::NoPen);
            painter.setBrush(bgSwatch);
            painter.drawRect(QRectF(r.left(), r.top(), r.width() / 2.0, r.height()));
            painter.setBrush(accentSwatch);
            painter.drawRect(QRectF(r.center().x(), r.top(), r.width() / 2.0, r.height()));
            painter.restore();

            QPen outline(theme.tokens().borderStrong);
            outline.setWidthF(1.0);
            painter.setPen(outline);
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(r);

            if (i == m_hover && i != m_current) {
                QPen ring(theme.tokens().borderStrong);
                ring.setWidthF(1.6);
                painter.setPen(ring);
                painter.drawEllipse(r.adjusted(-2.0, -2.0, 2.0, 2.0));
            }
            if (i == m_current) {
                QPen activeRing(accentSwatch);
                activeRing.setWidthF(2.2);
                painter.setPen(activeRing);
                painter.drawEllipse(r.adjusted(-2.2, -2.2, 2.2, 2.2));
            }
        }
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        const int idx = indexAt(event->position());
        if (idx != m_hover) {
            m_hover = idx;
            const auto& catalog = colorPresetCatalog();
            setToolTip(idx >= 0 ? QString::fromUtf8(catalog[static_cast<std::size_t>(idx)].label) : QString());
            update();
        }
    }

    void leaveEvent(QEvent*) override {
        if (m_hover != -1) {
            m_hover = -1;
            update();
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            const int idx = indexAt(event->position());
            if (idx >= 0 && idx != m_current) {
                m_current = idx;
                update();
                if (m_onSelected) m_onSelected(idx);
            }
        }
    }

private:
    QRectF swatchRect(int index) const {
        const double d = Theme::instance().scaled(28.0);
        const double gap = Theme::instance().scaled(10.0);
        return QRectF(4.0 + index * (d + gap), (height() - d) / 2.0, d, d);
    }

    int indexAt(const QPointF& pos) const {
        for (int i = 0; i < kColorPresetCount; ++i) {
            if (swatchRect(i).adjusted(-3.0, -3.0, 3.0, 3.0).contains(pos)) return i;
        }
        return -1;
    }

    std::function<void(int)> m_onSelected;
    int m_current = 0;
    int m_hover = -1;
};

// Apple Music / WinUI 3 style rounded clickable category entry row for the Settings root view.
class SettingsCategoryRow final : public QAbstractButton {
public:
    SettingsCategoryRow(Icon icon, const QString& title, const QString& caption,
                        QWidget* parent = nullptr)
        : QAbstractButton(parent), m_icon(icon), m_caption(caption) {
        setText(title);
        setAccessibleName(title);
        setAccessibleDescription(caption);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        updateMetrics();
        m_hoverSpring = new SpringAnimator(this);
        m_hoverSpring->setResponse(0.26);
        m_hoverSpring->setDampingRatio(0.68);
        connect(m_hoverSpring, &SpringAnimator::valueChanged, this, [this](double) { update(); });
        m_pressSpring = new SpringAnimator(this);
        m_pressSpring->setResponse(0.18);
        m_pressSpring->setDampingRatio(0.75);
        connect(m_pressSpring, &SpringAnimator::valueChanged, this, [this](double) { update(); });
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            updateMetrics();
            if (Theme::instance().reduceMotion()) {
                m_hoverSpring->jumpTo(m_hovered ? 1.0 : 0.0);
                m_pressSpring->jumpTo(isDown() ? 1.0 : 0.0);
            }
            update();
        });
    }

protected:
    void enterEvent(QEnterEvent* event) override {
        m_hovered = true;
        if (Theme::instance().reduceMotion()) {
            m_hoverSpring->jumpTo(1.0);
        } else {
            m_hoverSpring->animateTo(1.0);
        }
        update();
        QAbstractButton::enterEvent(event);
    }
    void leaveEvent(QEvent* event) override {
        m_hovered = false;
        if (Theme::instance().reduceMotion()) {
            m_hoverSpring->jumpTo(0.0);
        } else {
            m_hoverSpring->animateTo(0.0);
        }
        update();
        QAbstractButton::leaveEvent(event);
    }
    void mousePressEvent(QMouseEvent* event) override {
        QAbstractButton::mousePressEvent(event);
        if (Theme::instance().reduceMotion()) {
            m_pressSpring->jumpTo(1.0);
        } else {
            m_pressSpring->animateTo(1.0);
        }
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        QAbstractButton::mouseReleaseEvent(event);
        if (Theme::instance().reduceMotion()) {
            m_pressSpring->jumpTo(0.0);
        } else {
            m_pressSpring->animateTo(0.0);
        }
    }
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        const double radius = theme.scaled(12.0);
        const bool isDark = theme.isDark();
        const double hoverVal = theme.reduceMotion() ? (m_hovered ? 1.0 : 0.0) : m_hoverSpring->value();
        const double pressVal = theme.reduceMotion() ? (isDown() ? 1.0 : 0.0) : m_pressSpring->value();

        QColor bg = t.surface;
        if (isDown()) {
            bg = t.pressed;
        } else if (m_hovered) {
            bg = t.neutralSoft;
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(bg);
        painter.drawRoundedRect(r, radius, radius);

        QPen borderPen(hasFocus() ? t.focus : (m_hovered ? t.borderStrong : t.border));
        borderPen.setWidthF(hasFocus() ? t.focusRingWidth : 1.0);
        painter.setPen(borderPen);
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(r, radius, radius);

        const double padX = theme.scaled(16.0);
        const double badgeSize = theme.scaled(36.0);
        const QRectF badgeRect(r.left() + padX, r.center().y() - badgeSize / 2.0, badgeSize, badgeSize);
        QColor badgeBg = t.accent;
        const double clampedHover = std::clamp(hoverVal, 0.0, 1.0);
        const float baseAlpha = isDark ? 0.14f : 0.08f;
        const float hoverAlpha = isDark ? 0.22f : 0.14f;
        badgeBg.setAlphaF(static_cast<float>(baseAlpha + (hoverAlpha - baseAlpha) * clampedHover));
        painter.setPen(Qt::NoPen);
        painter.setBrush(badgeBg);
        painter.drawRoundedRect(badgeRect, theme.scaled(9.0), theme.scaled(9.0));

        paintAnimatedIcon(painter, m_icon, badgeRect.center(), theme.scaled(18.0), t.accent,
                          hoverVal, pressVal, theme.reduceMotion(), 0.0);

        const double rightIconSize = theme.scaled(15.0);
        const QPointF rightCenter(r.right() - padX - rightIconSize / 2.0, r.center().y());
        paintAnimatedIcon(painter, Icon::kChevronRight, rightCenter, rightIconSize,
                          m_hovered ? t.accent : t.textSecondary,
                          hoverVal, 0.0, theme.reduceMotion(), 0.0);

        const double textLeft = badgeRect.right() + theme.scaled(14.0);
        const double textRight = rightCenter.x() - rightIconSize / 2.0 - theme.scaled(10.0);
        const double textW = std::max(0.0, textRight - textLeft);

        QFont titleFont = theme.fontBody();
        titleFont.setWeight(QFont::DemiBold);
        const QFontMetricsF titleFm(titleFont);
        if (m_caption.isEmpty()) {
            painter.setFont(titleFont);
            painter.setPen(t.textPrimary);
            painter.drawText(QRectF(textLeft, r.top(), textW, r.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             titleFm.elidedText(text(), Qt::ElideRight, textW));
        } else {
            const QFont subFont = theme.fontCaption();
            const QFontMetricsF subFm(subFont);
            const double lineGap = theme.scaled(2.0);
            const double totalH = titleFm.height() + lineGap + subFm.height();
            const double textTop = r.center().y() - totalH / 2.0;

            painter.setFont(titleFont);
            painter.setPen(t.textPrimary);
            painter.drawText(QRectF(textLeft, textTop, textW, titleFm.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             titleFm.elidedText(text(), Qt::ElideRight, textW));

            painter.setFont(subFont);
            painter.setPen(t.textSecondary);
            painter.drawText(QRectF(textLeft, textTop + titleFm.height() + lineGap, textW, subFm.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             subFm.elidedText(m_caption, Qt::ElideRight, textW));
        }
    }

private:
    void updateMetrics() {
        const Theme& theme = Theme::instance();
        QFont titleFont = theme.fontBody();
        titleFont.setWeight(QFont::DemiBold);
        const QFontMetricsF titleFm(titleFont);
        if (m_caption.isEmpty()) {
            const int h = std::max(theme.scaled(54.0), static_cast<int>(titleFm.height()) + theme.scaled(26.0));
            setFixedHeight(h);
        } else {
            const QFontMetricsF subFm(theme.fontCaption());
            const int h = std::max(theme.scaled(64.0),
                                   static_cast<int>(titleFm.height() + subFm.height()) + theme.scaled(24.0));
            setFixedHeight(h);
        }
        updateGeometry();
    }

    Icon m_icon;
    QString m_caption;
    bool m_hovered = false;
    SpringAnimator* m_hoverSpring = nullptr;
    SpringAnimator* m_pressSpring = nullptr;
};

}  // namespace

SettingsPage::SettingsPage(QWidget* parent, const QString& profile_file)
    : Page(parent), m_profileFile(profile_file.isEmpty() ? default_profile_file() : profile_file) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    m_stack = new QStackedWidget(this);
    outer->addWidget(m_stack, 1);

    m_saveButton = new Button(QStringLiteral("保存配置"), this);
    m_saveButton->setVariant(Button::Variant::kPrimary);
    m_saveButton->setIcon(Icon::kCheck);
    connect(m_saveButton, &QAbstractButton::clicked, this, &SettingsPage::saveProfile);

    m_testButton = new Button(QStringLiteral("测试连接"), this);
    m_testButton->setVariant(Button::Variant::kSecondary);
    m_testButton->setIcon(Icon::kLink);
    connect(m_testButton, &QAbstractButton::clicked, this, &SettingsPage::testConnection);

    // Root view: 6 clean WinUI 3 / Apple Music category rows matching Android 1:1.
    auto* rootBody = new PageBody(m_stack);
    rootBody->setObjectName(QStringLiteral("settingsRootView"));
    rootBody->setContentMaxWidth(760);
    QWidget* rootContainer = rootBody->widget();
    QVBoxLayout* rootContent = rootBody->content();

    // Root category list page (Apple Music / WinUI 3 style: big title + clean rows).
    auto* rootTitle = new Label(QStringLiteral("设置"), TextRole::kTitle, rootContainer);
    rootContent->insertWidget(qMax(0, rootContent->count() - 1), rootTitle);

    auto* listHost = new QWidget(rootContainer);
    auto* listLayout = new QVBoxLayout(listHost);
    listLayout->setContentsMargins(0, theme.scaled(4.0), 0, 0);
    listLayout->setSpacing(theme.scaled(8.0));

    struct CategorySpec {
        QString key;
        Icon icon;
        QString title;
    };
    const QVector<CategorySpec> categories{
        {QStringLiteral("appearance"), Icon::kPalette, QStringLiteral("外观")},
        {QStringLiteral("network"), Icon::kLanRadar, QStringLiteral("网络与镜像设置")},
        {QStringLiteral("storage"), Icon::kFolder, QStringLiteral("数据与存储管理")},
        {QStringLiteral("logs"), Icon::kLogs, QStringLiteral("运行记录")},
        {QStringLiteral("advanced"), Icon::kShield, QStringLiteral("高级设置")},
        {QStringLiteral("about"), Icon::kInfo, QStringLiteral("关于 ST-Sync")},
    };
    for (const CategorySpec& spec : categories) {
        auto* row = new SettingsCategoryRow(spec.icon, spec.title, QString(), listHost);
        row->setObjectName(QStringLiteral("settingsCategory_%1").arg(spec.key));
        connect(row, &QAbstractButton::clicked, this, [this, key = spec.key] {
            openCategory(key);
        });
        listLayout->addWidget(row);
    }
    rootContent->insertWidget(qMax(0, rootContent->count() - 1), listHost);
    m_rootPage = rootBody;
    m_stack->addWidget(m_rootPage);

    // 1. 外观
    {
        QWidget* container = nullptr;
        QVBoxLayout* content = nullptr;
        createSubpage(QStringLiteral("appearance"), QStringLiteral("外观"), &content, &container);
        buildAppearanceCard(container, content);
    }

    // 2. 网络与镜像设置
    {
        QWidget* container = nullptr;
        QVBoxLayout* content = nullptr;
        createSubpage(QStringLiteral("network"), QStringLiteral("网络与镜像设置"), &content, &container);
        buildNetworkCard(container, content);
    }

    // 3. 数据与存储管理
    {
        QWidget* container = nullptr;
        QVBoxLayout* content = nullptr;
        createSubpage(QStringLiteral("storage"), QStringLiteral("数据与存储管理"), &content, &container);

        auto* setupCard = new Card(container);
        setupCard->setObjectName(QStringLiteral("setupNoticeCard"));
        m_setupCard = setupCard;
        auto* setupBody = setupCard->body();
        auto* setupRow = new QWidget(setupCard);
        auto* setupRowLayout = new QHBoxLayout(setupRow);
        setupRowLayout->setContentsMargins(0, 0, 0, 0);
        setupRowLayout->setSpacing(theme.scaled(t.spaceMd));
        m_setupHint = new Label(QStringLiteral("尚未配置酒馆"), TextRole::kBody, setupRow);
        QFont hintFont = theme.fontBody();
        hintFont.setWeight(QFont::Medium);
        m_setupHint->setFont(hintFont);
        m_setupHint->setWordWrap(true);
        setupRowLayout->addWidget(m_setupHint, 1, Qt::AlignVCenter);
        m_setupButton = new Button(QStringLiteral("前往主页完成设置"), setupRow);
        m_setupButton->setVariant(Button::Variant::kSecondary);
        m_setupButton->setCompact(true);
        connect(m_setupButton, &QAbstractButton::clicked, this, &Page::setupRequested);
        setupRowLayout->addWidget(m_setupButton, 0, Qt::AlignVCenter);
        setupBody->addWidget(setupRow);
        m_setupError = new Label({}, TextRole::kDanger, setupCard);
        m_setupError->setWordWrap(true);
        m_setupError->setSelectable(true);
        m_setupError->hide();
        setupBody->addWidget(m_setupError);
        content->insertWidget(qMax(0, content->count() - 1), setupCard);

        buildProfileCard(container, content);
        buildArchiveCard(container, content);
        buildClearDataCard(container, content);
    }

    // 5. 高级设置
    {
        QWidget* container = nullptr;
        QVBoxLayout* content = nullptr;
        createSubpage(QStringLiteral("advanced"), QStringLiteral("高级设置"), &content, &container);
        buildAdvancedCard(container, content);
    }

    // 6. 关于 ST-Sync
    {
        QWidget* container = nullptr;
        QVBoxLayout* content = nullptr;
        createSubpage(QStringLiteral("about"), QStringLiteral("关于 ST-Sync"), &content, &container);
        buildAboutCard(container, content);
    }

    // 6.1 关于 ST-Sync › 开源许可（三级页面）
    {
        QWidget* container = nullptr;
        QVBoxLayout* content = nullptr;
        createSubpage(QStringLiteral("licenses"), QStringLiteral("开源许可"), &content, &container,
                      QStringLiteral("about"), QStringLiteral("关于 ST-Sync"));
        buildLicensesPage(container, content);
    }

    m_stack->setCurrentWidget(m_rootPage);

    connect(&AppSettings::instance(), &AppSettings::changed, this, [this] { syncFromSettings(); });
    syncFromSettings();
    setOnboardingReady(false);
}

QWidget* SettingsPage::createSubpage(const QString& key, const QString& title,
                                     QVBoxLayout** contentOut, QWidget** containerOut,
                                     const QString& parentKey, const QString& parentTitle) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* body = new PageBody(m_stack);
    body->setObjectName(QStringLiteral("settingsSubpage_%1").arg(key));
    body->setContentMaxWidth(760);
    QWidget* container = body->widget();
    QVBoxLayout* content = body->content();

    // Authentic Apple Music / WinUI 3 large bold borderless breadcrumb:
    // "设置  ›  <分类名>" or "设置  ›  <父分类>  ›  <子页>"
    class BreadcrumbBackLink final : public QAbstractButton {
    public:
        explicit BreadcrumbBackLink(const QString& label, QWidget* parent = nullptr)
            : QAbstractButton(parent) {
            setText(label);
            setCursor(Qt::PointingHandCursor);
            setAttribute(Qt::WA_Hover, true);
            setFocusPolicy(Qt::TabFocus);
            setAccessibleName(QStringLiteral("返回%1").arg(label));
            updateSize();
            connect(&Theme::instance(), &Theme::changed, this, [this] {
                updateSize();
                update();
            });
        }
        QSize sizeHint() const override {
            const QFontMetrics fm(Theme::instance().fontTitle());
            return QSize(fm.horizontalAdvance(text()) + 4, fm.height() + 4);
        }

    protected:
        void enterEvent(QEnterEvent* event) override {
            m_hovered = true;
            update();
            QAbstractButton::enterEvent(event);
        }
        void leaveEvent(QEvent* event) override {
            m_hovered = false;
            update();
            QAbstractButton::leaveEvent(event);
        }
        void paintEvent(QPaintEvent*) override {
            const Theme& th = Theme::instance();
            QPainter p(this);
            p.setRenderHint(QPainter::TextAntialiasing, true);
            p.setFont(th.fontTitle());
            p.setPen(m_hovered ? th.tokens().textPrimary : th.tokens().textSecondary);
            p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, text());
        }

    private:
        void updateSize() { setFixedSize(sizeHint()); }
        bool m_hovered = false;
    };

    auto* breadcrumb = new QWidget(container);
    breadcrumb->setObjectName(QStringLiteral("settingsBreadcrumb"));
    auto* bcLayout = new QHBoxLayout(breadcrumb);
    bcLayout->setContentsMargins(0, 0, 0, theme.scaled(t.spaceSm));
    bcLayout->setSpacing(theme.scaled(10.0));

    auto* backLink = new BreadcrumbBackLink(QStringLiteral("设置"), breadcrumb);
    connect(backLink, &QAbstractButton::clicked, this, &SettingsPage::showRoot);
    bcLayout->addWidget(backLink, 0, Qt::AlignVCenter);

    if (!parentKey.isEmpty() && !parentTitle.isEmpty()) {
        auto* sep1 = new Label(QStringLiteral("›"), TextRole::kSecondary, breadcrumb);
        sep1->setFont(theme.fontTitle());
        bcLayout->addWidget(sep1, 0, Qt::AlignVCenter);

        auto* parentLink = new BreadcrumbBackLink(parentTitle, breadcrumb);
        connect(parentLink, &QAbstractButton::clicked, this,
                [this, parentKey] { openCategory(parentKey); });
        bcLayout->addWidget(parentLink, 0, Qt::AlignVCenter);
    }

    auto* sep = new Label(QStringLiteral("›"), TextRole::kSecondary, breadcrumb);
    sep->setFont(theme.fontTitle());
    bcLayout->addWidget(sep, 0, Qt::AlignVCenter);

    auto* currentTitle = new Label(title, TextRole::kTitle, breadcrumb);
    bcLayout->addWidget(currentTitle, 0, Qt::AlignVCenter);
    bcLayout->addStretch(1);

    content->insertWidget(qMax(0, content->count() - 1), breadcrumb);
    m_stack->addWidget(body);
    m_categoryPages.insert(key, body);

    if (contentOut != nullptr) *contentOut = content;
    if (containerOut != nullptr) *containerOut = container;
    return body;
}

void SettingsPage::openCategory(const QString& key) {
    if (key == QLatin1String("logs")) {
        emit logsRequested();
        return;
    }
    if (QWidget* target = m_categoryPages.value(key, nullptr)) {
        if (key == QLatin1String("storage")) {
            refreshLocalBackups();
        }
        if (m_stack != nullptr) {
            QWidget* cur = m_stack->currentWidget();
            const bool popping = (cur == m_categoryPages.value(QStringLiteral("licenses"), nullptr) &&
                                  key == QLatin1String("about"));
            animateStackedSwitch(m_stack, target,
                                 popping ? PageTransition::kDrillPop : PageTransition::kDrillPush);
        }
        return;
    }
    showRoot();
}

void SettingsPage::showRoot() {
    if (m_stack != nullptr && m_rootPage != nullptr) {
        animateStackedSwitch(m_stack, m_rootPage, PageTransition::kDrillPop);
    }
}

void SettingsPage::buildAdvancedCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();

    // WinUI 3 single-row card: 无排除完整同步
    auto* syncCard = new Card(container);
    syncCard->setObjectName(QStringLiteral("advancedCard"));
    m_fullUnfilteredSyncSwitch = new Switch(syncCard);
    m_fullUnfilteredSyncSwitch->setObjectName(QStringLiteral("fullUnfilteredSyncSwitch"));
    connect(m_fullUnfilteredSyncSwitch, &QAbstractButton::toggled, this, [this](bool checked) {
        if (m_updating) return;
        AppSettings::instance().setFullUnfilteredSync(checked);
    });
    auto* fullUnfilteredRow = settingRow(
        QStringLiteral("无排除完整同步"), QString(), m_fullUnfilteredSyncSwitch, syncCard);
    fullUnfilteredRow->setToolTip(
        QStringLiteral("同步包含缓存、缩略图与隐藏文件在内的全部内容"));
    syncCard->body()->addWidget(fullUnfilteredRow);
    content->insertWidget(qMax(0, content->count() - 1), syncCard);

    // WinUI 3 collapsible expander card: 开发者选项 (chevron on the right)
    auto* devCard = new Card(container);
    auto* devCardBody = devCard->body();
    auto* devHeader = new QWidget(devCard);
    auto* devHeaderLayout = new QHBoxLayout(devHeader);
    devHeaderLayout->setContentsMargins(0, 0, 0, 0);
    auto* devTitle = new Label(QStringLiteral("开发者选项"), TextRole::kBody, devHeader);
    QFont df = theme.fontBody();
    df.setWeight(QFont::Medium);
    devTitle->setFont(df);
    devHeaderLayout->addWidget(devTitle, 1, Qt::AlignVCenter);
    auto* devToggle = new Button(QString(), devHeader);
    devToggle->setVariant(Button::Variant::kGhost);
    devToggle->setIcon(Icon::kChevronDown);
    devToggle->setIconOnly(true);
    devToggle->setCompact(true);
    devToggle->setCheckable(true);
    devToggle->setFocusPolicy(Qt::NoFocus);
    devHeaderLayout->addWidget(devToggle, 0, Qt::AlignVCenter);
    devCardBody->addWidget(devHeader);

    auto* devBox = new QWidget(devCard);
    devBox->hide();
    auto* devLayout = new QVBoxLayout(devBox);
    devLayout->setContentsMargins(0, theme.scaled(8.0), 0, 0);
    devLayout->setSpacing(theme.scaled(theme.tokens().spaceSm));
    devLayout->addWidget(new Divider(devBox));
    m_strictLanSwitch = new Switch(devBox);
    m_strictLanSwitch->setObjectName(QStringLiteral("strictLanOnlySwitch"));
    connect(m_strictLanSwitch, &QAbstractButton::toggled, this, [this](bool checked) {
        if (m_updating) return;
        if (checked) {
            AppSettings::instance().setStrictLanOnly(true);
            return;
        }
        // Revert visually until user confirms disabling LAN-only protection.
        m_updating = true;
        m_strictLanSwitch->setChecked(true);
        m_updating = false;

        auto* box = new QMessageBox(
            QMessageBox::Warning,
            QStringLiteral("关闭严格局域网限制？"),
            QStringLiteral("关闭后将允许连接非局域网地址（如 VPN、公网 IP 或域名）。"),
            QMessageBox::NoButton, this);
        box->setInformativeText(
            QStringLiteral("同步通道仍受 TLS 证书指纹与配对保护，但请仅在信任目标网络环境时关闭此防护。"));
        box->setAttribute(Qt::WA_DeleteOnClose);
        auto* cancelBtn = box->addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
        auto* confirmBtn = box->addButton(QStringLiteral("仍然关闭"), QMessageBox::AcceptRole);
        box->setDefaultButton(cancelBtn);
        box->setEscapeButton(cancelBtn);
        connect(box, &QMessageBox::finished, this, [this, box, confirmBtn](int) {
            if (box->clickedButton() == confirmBtn) {
                AppSettings::instance().setStrictLanOnly(false);
                m_updating = true;
                m_strictLanSwitch->setChecked(false);
                m_updating = false;
            }
        });
        box->open();
    });
    auto* strictLanRow = settingRow(QStringLiteral("严格限制仅局域网"), QString(), m_strictLanSwitch, devBox);
    strictLanRow->setToolTip(QStringLiteral("默认仅允许连接局域网私网地址；关闭后可连接 VPN 或自定义地址"));
    devLayout->addWidget(strictLanRow);
    connect(devToggle, &QAbstractButton::toggled, this, [devToggle, devBox](bool checked) {
        devBox->setVisible(checked);
        devToggle->setIcon(checked ? Icon::kChevronUp : Icon::kChevronDown);
    });
    devCardBody->addWidget(devBox);

    content->insertWidget(qMax(0, content->count() - 1), devCard);
}

void SettingsPage::buildClearDataCard(QWidget* container, QVBoxLayout* content) {
    auto* card = new Card(container);
    card->setObjectName(QStringLiteral("clearDataCard"));
    auto* body = card->body();

    auto* clearDataBtn = new Button(QStringLiteral("清除数据"), card);
    clearDataBtn->setVariant(Button::Variant::kDanger);
    clearDataBtn->setIcon(Icon::kTrash);
    clearDataBtn->setCompact(true);
    clearDataBtn->setToolTip(QStringLiteral("仅清除 ST-Sync 自身配置、配对信息与日志，不会删除您安装的酒馆及酒馆数据"));
    connect(clearDataBtn, &QAbstractButton::clicked, this, [this] {
        auto* box = new QMessageBox(
            QMessageBox::Warning,
            QStringLiteral("清除所有 ST-Sync 用户数据？"),
            QStringLiteral("将清除 ST-Sync 的全部本地配置、配对证书、同步记录与偏好设置，并恢复到首次启动状态。"),
            QMessageBox::NoButton, this);
        box->setInformativeText(QStringLiteral(
            "注意：此操作仅清除 ST-Sync 自身数据，不会删除您安装的酒馆（SillyTavern）程序以及酒馆内的角色卡、聊天记录等任何酒馆用户数据。"));
        box->setAttribute(Qt::WA_DeleteOnClose);
        auto* cancelBtn = box->addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
        auto* confirmBtn = box->addButton(QStringLiteral("确认清除"), QMessageBox::AcceptRole);
        box->setDefaultButton(cancelBtn);
        box->setEscapeButton(cancelBtn);
        connect(box, &QMessageBox::finished, this, [this, box, confirmBtn](int) {
            if (box->clickedButton() != confirmBtn) return;

            auto removeContentsSafely = [](const QString& dirPath, auto&& self) -> void {
                if (dirPath.isEmpty()) return;
                QDir dir(dirPath);
                if (!dir.exists()) return;
                const QFileInfoList entries = dir.entryInfoList(
                    QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden | QDir::System);
                for (const QFileInfo& entry : entries) {
                    const QString path = entry.absoluteFilePath();
                    if (entry.isSymLink() || entry.isSymbolicLink()) {
                        QFile::remove(path);
                    } else if (entry.isDir()) {
                        self(path, self);
                        dir.rmdir(entry.fileName());
                    } else {
                        QFile::remove(path);
                    }
                }
            };

            // Only clear ST-Sync's own app-state roots; never touch SillyTavern's install or data directories.
            QStringList roots;
            const QString roaming = QDir::cleanPath(app_state_directory(QStandardPaths::AppDataLocation));
            const QString local = QDir::cleanPath(app_state_directory(QStandardPaths::AppLocalDataLocation));
            if (!roaming.isEmpty()) roots.append(roaming);
            if (!local.isEmpty() && !roots.contains(local, Qt::CaseInsensitive)) roots.append(local);
            for (const QString& root : roots) {
                removeContentsSafely(root, removeContentsSafely);
            }
            AppSettings::instance().clearAll();

            auto* done = new QMessageBox(
                QMessageBox::Information,
                QStringLiteral("已清除 ST-Sync 用户数据"),
                QStringLiteral("所有 ST-Sync 配置、配对信息与日志已清除。您安装的酒馆程序与酒馆数据均完整保留。\n\nST-Sync 即将退出，下次打开将进入初始引导。"),
                QMessageBox::Ok, this);
            done->setAttribute(Qt::WA_DeleteOnClose);
            connect(done, &QMessageBox::finished, this, [](int) {
                QCoreApplication::quit();
            });
            done->open();
        });
        box->open();
    });
    auto* clearDataRow = settingRow(QStringLiteral("清除所有 ST-Sync 数据"), QString(), clearDataBtn, card);
    clearDataRow->setToolTip(QStringLiteral("仅清除 ST-Sync 自身数据，不会删除您安装的酒馆程序与酒馆数据"));
    body->addWidget(clearDataRow);

    content->insertWidget(qMax(0, content->count() - 1), card);
}

void SettingsPage::buildAppearanceCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();

    // WinUI 3 / Apple Music style: individual full-width rounded row cards
    auto addRowCard = [&](const QString& label, QWidget* control, const QString& objName = QString()) {
        auto* rowCard = new Card(container);
        if (!objName.isEmpty()) rowCard->setObjectName(objName);
        control->setParent(rowCard);
        rowCard->body()->addWidget(settingRow(label, QString(), control, rowCard));
        content->insertWidget(qMax(0, content->count() - 1), rowCard);
    };

    auto* swatchPicker = new ColorSwatchPicker(
        [this](int index) {
            if (m_updating) return;
            AppSettings::instance().setColorPreset(static_cast<ColorPreset>(index));
        },
        container);
    m_setColorPresetIndex = [swatchPicker](int index) { swatchPicker->setCurrentIndex(index); };
    addRowCard(QStringLiteral("配色方案"), swatchPicker, QStringLiteral("appearanceCard"));

    m_themeControl = new SegmentedControl(container);
    m_themeControl->addSegment(QStringLiteral("跟随系统"));
    m_themeControl->addSegment(QStringLiteral("浅色"));
    m_themeControl->addSegment(QStringLiteral("深色"));
    connect(m_themeControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) return;
        AppSettings::instance().setThemeMode(static_cast<ThemeMode>(index));
    });
    addRowCard(QStringLiteral("深浅模式"), m_themeControl);

    m_textScaleControl = new SegmentedControl(container);
    m_textScaleControl->addSegment(QStringLiteral("85%"));
    m_textScaleControl->addSegment(QStringLiteral("标准"));
    m_textScaleControl->addSegment(QStringLiteral("120%"));
    m_textScaleControl->addSegment(QStringLiteral("150%"));
    connect(m_textScaleControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) return;
        const int clamped = qBound(0, index, kTextScaleStepCount - 1);
        AppSettings::instance().setTextScale(kTextScaleSteps[clamped]);
    });
    addRowCard(QStringLiteral("文字大小"), m_textScaleControl);

    // WinUI 3 collapsible expander card: 视觉与辅助 (chevron on the right)
    auto* a11yCard = new Card(container);
    auto* a11yCardBody = a11yCard->body();
    auto* a11yHeader = new QWidget(a11yCard);
    auto* a11yHeaderLayout = new QHBoxLayout(a11yHeader);
    a11yHeaderLayout->setContentsMargins(0, 0, 0, 0);
    auto* a11yTitle = new Label(QStringLiteral("视觉与辅助"), TextRole::kBody, a11yHeader);
    QFont af = theme.fontBody();
    af.setWeight(QFont::Medium);
    a11yTitle->setFont(af);
    a11yHeaderLayout->addWidget(a11yTitle, 1, Qt::AlignVCenter);
    auto* a11yToggle = new Button(QString(), a11yHeader);
    a11yToggle->setVariant(Button::Variant::kGhost);
    a11yToggle->setIcon(Icon::kChevronDown);
    a11yToggle->setIconOnly(true);
    a11yToggle->setCompact(true);
    a11yToggle->setCheckable(true);
    a11yToggle->setFocusPolicy(Qt::NoFocus);
    a11yHeaderLayout->addWidget(a11yToggle, 0, Qt::AlignVCenter);
    a11yCardBody->addWidget(a11yHeader);

    auto* a11yBox = new QWidget(a11yCard);
    a11yBox->hide();
    auto* a11yLayout = new QVBoxLayout(a11yBox);
    a11yLayout->setContentsMargins(0, theme.scaled(8.0), 0, 0);
    a11yLayout->setSpacing(theme.scaled(theme.tokens().spaceMd));
    a11yLayout->addWidget(new Divider(a11yBox));

    m_motionControl = new SegmentedControl(a11yBox);
    m_motionControl->addSegment(QStringLiteral("跟随系统"));
    m_motionControl->addSegment(QStringLiteral("减少动态"));
    m_motionControl->addSegment(QStringLiteral("完整动效"));
    connect(m_motionControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) return;
        AppSettings::instance().setMotionOverride(static_cast<MotionOverride>(index));
    });
    a11yLayout->addWidget(settingRow(QStringLiteral("动态效果"), QString(), m_motionControl, a11yBox));

    m_transparencyControl = new SegmentedControl(a11yBox);
    m_transparencyControl->addSegment(QStringLiteral("跟随系统"));
    m_transparencyControl->addSegment(QStringLiteral("减少透明度"));
    m_transparencyControl->addSegment(QStringLiteral("完整透明度"));
    connect(m_transparencyControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) return;
        AppSettings::instance().setTransparencyOverride(static_cast<TransparencyOverride>(index));
    });
    a11yLayout->addWidget(settingRow(QStringLiteral("透明度"), QString(), m_transparencyControl, a11yBox));

    m_contrastControl = new SegmentedControl(a11yBox);
    m_contrastControl->addSegment(QStringLiteral("跟随系统"));
    m_contrastControl->addSegment(QStringLiteral("开启"));
    m_contrastControl->addSegment(QStringLiteral("关闭"));
    connect(m_contrastControl, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_updating) return;
        AppSettings::instance().setHighContrastMode(static_cast<HighContrastMode>(index));
    });
    a11yLayout->addWidget(settingRow(QStringLiteral("高对比度"), QString(), m_contrastControl, a11yBox));

    connect(a11yToggle, &QAbstractButton::toggled, this, [a11yToggle, a11yBox](bool checked) {
        a11yBox->setVisible(checked);
        a11yToggle->setIcon(checked ? Icon::kChevronUp : Icon::kChevronDown);
    });
    a11yCardBody->addWidget(a11yBox);

    content->insertWidget(qMax(0, content->count() - 1), a11yCard);
}

void SettingsPage::buildProfileCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int controlWidth = theme.scaled(270.0);

    auto* card = new Card(container);
    card->setObjectName(QStringLiteral("profileCard"));
    auto* body = card->body();
    m_profileCard = card;
    body->addWidget(new SectionHeader(
        QStringLiteral("同步范围"),
        QString(),
        nullptr, card));

    // Keep hidden fields for profile name/root state & self-check compatibility;
    // directory management lives on the Environment page and desktop uses a single profile.
    m_profileNameEdit = new QLineEdit(card);
    m_profileNameEdit->hide();
    m_profilePathEdit = new QLineEdit(card);
    m_profilePathEdit->setReadOnly(true);
    m_profilePathEdit->hide();

    m_profilePathError = new Label(QString(), TextRole::kDanger, card);
    m_profilePathError->setWordWrap(true);
    m_profilePathError->setSelectable(true);
    m_profilePathError->hide();
    body->addWidget(m_profilePathError);

    // Only shown when the data space contains 2+ SillyTavern instances.
    auto* instRow = new QWidget(card);
    m_activeInstanceRow = instRow;
    auto* instLayout = new QHBoxLayout(instRow);
    instLayout->setContentsMargins(0, 0, 0, 0);
    instLayout->setSpacing(theme.scaled(t.spaceLg));
    auto* instTextCol = new QVBoxLayout();
    instTextCol->setContentsMargins(0, 0, 0, 0);
    instTextCol->setSpacing(theme.scaled(2.0));
    instTextCol->addWidget(new Label(QStringLiteral("当前酒馆"), TextRole::kBody, instRow));
    m_activeInstanceHint = new Label(QStringLiteral("启动、停止和同步均以此酒馆为准"), TextRole::kCaption, instRow);
    m_activeInstanceHint->setWordWrap(true);
    instTextCol->addWidget(m_activeInstanceHint);
    instLayout->addLayout(instTextCol, 1);
    m_activeInstanceBox = new QComboBox(instRow);
    m_activeInstanceBox->setAccessibleName(QStringLiteral("活动实例"));
    m_activeInstanceBox->setFixedWidth(controlWidth);
    connect(m_activeInstanceBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { computeProfile(); });
    instLayout->addWidget(m_activeInstanceBox, 0, Qt::AlignVCenter);
    instRow->hide();
    body->addWidget(instRow);

    m_scopeControl = new SegmentedControl(card);
    m_scopeControl->addSegment(QStringLiteral("仅酒馆本体"));
    m_scopeControl->addSegment(QStringLiteral("酒馆与选定目录"));
    m_scopeControl->addSegment(QStringLiteral("整个总目录"));
    connect(m_scopeControl, &SegmentedControl::currentChanged, this, [this](int) {
        if (m_updating) {
            return;
        }
        applyScopeVisibility();
        computeProfile();
    });
    body->addWidget(settingRow(QStringLiteral("范围模式"), QString(), m_scopeControl, card));

    m_scopeDescription = new Label(QString(), TextRole::kCaption, card);
    m_scopeDescription->setWordWrap(true);
    body->addWidget(m_scopeDescription);

    m_extrasBox = new QWidget(card);
    m_extrasLayout = new QVBoxLayout(m_extrasBox);
    m_extrasLayout->setContentsMargins(0, 0, 0, 0);
    m_extrasLayout->setSpacing(theme.scaled(t.spaceSm));
    m_detectedExtrasBox = new QWidget(m_extrasBox);
    m_detectedExtrasLayout = new QVBoxLayout(m_detectedExtrasBox);
    m_detectedExtrasLayout->setContentsMargins(0, 0, 0, 0);
    m_detectedExtrasLayout->setSpacing(theme.scaled(4.0));
    m_extrasLayout->addWidget(m_detectedExtrasBox);
    auto* extraActions = new QWidget(m_extrasBox);
    auto* extraActionLayout = new QHBoxLayout(extraActions);
    extraActionLayout->setContentsMargins(0, 0, 0, 0);
    extraActionLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* addExtra = new Button(QStringLiteral("添加自定义相对目录"), extraActions);
    addExtra->setVariant(Button::Variant::kSecondary);
    addExtra->setIcon(Icon::kPlus);
    addExtra->setCompact(true);
    connect(addExtra, &QAbstractButton::clicked, this, [this] {
        addExtraRow(QString());
        computeProfile();
    });
    extraActionLayout->addWidget(addExtra);
    extraActionLayout->addStretch(1);
    m_extrasLayout->addWidget(extraActions);
    body->addWidget(m_extrasBox);

    auto* mappingToggle = new Button(QStringLiteral("本地文件夹对比（旧版工具）"), card);
    mappingToggle->setVariant(Button::Variant::kGhost);
    mappingToggle->setIcon(Icon::kChevronDown);
    mappingToggle->setCompact(true);
    mappingToggle->setCheckable(true);
    body->addWidget(mappingToggle, 0, Qt::AlignLeft);

    m_mappingsBox = new QWidget(card);
    m_mappingsBox->hide();
    m_mappingsLayout = new QVBoxLayout(m_mappingsBox);
    m_mappingsLayout->setContentsMargins(0, theme.scaled(4.0), 0, 0);
    m_mappingsLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* mappingActions = new QWidget(m_mappingsBox);
    auto* mappingActionLayout = new QHBoxLayout(mappingActions);
    mappingActionLayout->setContentsMargins(0, 0, 0, 0);
    mappingActionLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* addMapping = new Button(QStringLiteral("添加映射"), mappingActions);
    addMapping->setVariant(Button::Variant::kSecondary);
    addMapping->setIcon(Icon::kPlus);
    addMapping->setCompact(true);
    connect(addMapping, &QAbstractButton::clicked, this, [this] {
        addMappingRow(ProfileMapping{});
        computeProfile();
    });
    mappingActionLayout->addWidget(addMapping);
    mappingActionLayout->addStretch(1);
    m_mappingsLayout->addWidget(mappingActions);
    body->addWidget(m_mappingsBox);

    connect(mappingToggle, &QAbstractButton::toggled, this, [this, mappingToggle](bool checked) {
        m_mappingsBox->setVisible(checked);
        mappingToggle->setIcon(checked ? Icon::kChevronUp : Icon::kChevronDown);
    });

    m_validationBlocking = new Label(QString(), TextRole::kDanger, card);
    m_validationBlocking->setWordWrap(true);
    m_validationBlocking->setSelectable(true);
    m_validationBlocking->hide();
    body->addWidget(m_validationBlocking);

    m_validationAdvisory = new Label(QString(), TextRole::kWarning, card);
    m_validationAdvisory->setWordWrap(true);
    m_validationAdvisory->setSelectable(true);
    m_validationAdvisory->hide();
    body->addWidget(m_validationAdvisory);

    m_saveStatus = new Label(QString(), TextRole::kCaption, card);
    m_saveStatus->setWordWrap(true);
    m_saveStatus->setSelectable(true);
    m_saveStatus->hide();
    body->addWidget(m_saveStatus);

    body->addWidget(new Divider(card));
    auto* profileActions = new QWidget(card);
    auto* profileActionLayout = new QHBoxLayout(profileActions);
    profileActionLayout->setContentsMargins(0, 0, 0, 0);
    profileActionLayout->setSpacing(theme.scaled(t.spaceSm));
    m_saveButton->setParent(profileActions);
    m_saveButton->setText(QStringLiteral("保存同步设置"));
    profileActionLayout->addWidget(m_saveButton);
    profileActionLayout->addStretch(1);
    body->addWidget(profileActions);

    applyScopeVisibility();
    rebuildMappingRows();
    rebuildExtraRows();
    content->insertWidget(qMax(0, content->count() - 1), card);
}

void SettingsPage::buildNetworkCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    const int controlWidth = theme.scaled(270.0);

    auto* card = new Card(container);
    card->setObjectName(QStringLiteral("networkCard"));
    auto* body = card->body();
    m_connectionPill = new StatusPill(card);
    m_connectionPill->hide();
    body->addWidget(new SectionHeader(
        QStringLiteral("网络与镜像设置"), QString(), nullptr, card));

    m_sourceBox = new QComboBox(card);
    m_sourceBox->addItem(QStringLiteral("GitHub 官方源"), QStringLiteral("official"));
    m_sourceBox->addItem(QStringLiteral("Gitee 镜像"), QStringLiteral("mirror"));
    m_sourceBox->addItem(QStringLiteral("GHFast 镜像加速"),
                         QStringLiteral("https://ghfast.top/https://github.com/SillyTavern/SillyTavern.git"));
    m_sourceBox->addItem(QStringLiteral("GH-Proxy 镜像加速"),
                         QStringLiteral("https://gh-proxy.com/https://github.com/SillyTavern/SillyTavern.git"));
    m_sourceBox->addItem(QStringLiteral("自定义 Git 地址"), QStringLiteral("__custom__"));
    m_sourceBox->setFixedWidth(controlWidth);
    body->addWidget(settingRow(QStringLiteral("酒馆源码源"), QString(), m_sourceBox, card));

    m_gitAddressEdit = new QLineEdit(card);
    m_gitAddressEdit->setAccessibleName(QStringLiteral("自定义 Git 仓库地址"));
    m_gitAddressEdit->setPlaceholderText(QStringLiteral("Git 仓库地址"));
    m_gitAddressEdit->setFixedWidth(controlWidth);
    m_gitAddressRow = settingRow(QStringLiteral("Git 地址"), QString(), m_gitAddressEdit, card);
    body->addWidget(m_gitAddressRow);
    connect(m_sourceBox, &QComboBox::currentIndexChanged, this,
            [this](int) { updateSourceVisibility(); });

    m_npmBox = new QComboBox(card);
    m_npmBox->addItem(QStringLiteral("npm 官方源"), QString());
    m_npmBox->addItem(QStringLiteral("阿里云 npmmirror（推荐）"), QStringLiteral("https://registry.npmmirror.com"));
    m_npmBox->addItem(QStringLiteral("腾讯云镜像"), QStringLiteral("https://mirrors.cloud.tencent.com/npm/"));
    m_npmBox->addItem(QStringLiteral("华为云镜像"), QStringLiteral("https://repo.huaweicloud.com/repository/npm/"));
    m_npmBox->addItem(QStringLiteral("自定义 npm 地址"), QStringLiteral("__custom__"));
    m_npmBox->setFixedWidth(controlWidth);
    body->addWidget(settingRow(QStringLiteral("依赖镜像源"), QString(), m_npmBox, card));

    m_npmAddressEdit = new QLineEdit(card);
    m_npmAddressEdit->setAccessibleName(QStringLiteral("自定义 npm 镜像地址"));
    m_npmAddressEdit->setPlaceholderText(QStringLiteral("https://registry.npmmirror.com"));
    m_npmAddressEdit->setFixedWidth(controlWidth);
    m_npmAddressRow = settingRow(QStringLiteral("npm 地址"), QString(), m_npmAddressEdit, card);
    body->addWidget(m_npmAddressRow);
    connect(m_npmBox, &QComboBox::currentIndexChanged, this,
            [this](int) { updateSourceVisibility(); });

    m_proxyEdit = new QLineEdit(card);
    m_proxyEdit->setPlaceholderText(QStringLiteral("http://127.0.0.1:7890"));
    m_proxyEdit->setAccessibleName(QStringLiteral("代理"));
    m_proxyEdit->setFixedWidth(controlWidth);
    body->addWidget(settingRow(QStringLiteral("代理地址"), QString(), m_proxyEdit, card));

    m_networkError = new Label(QString(), TextRole::kDanger, card);
    m_networkError->setWordWrap(true);
    m_networkError->hide();
    body->addWidget(m_networkError);

    body->addWidget(new Divider(card));
    auto* networkActions = new QWidget(card);
    auto* networkLayout = new QHBoxLayout(networkActions);
    networkLayout->setContentsMargins(0, 0, 0, 0);
    networkLayout->setSpacing(theme.scaled(t.spaceSm));
    m_testButton->setParent(networkActions);
    networkLayout->addWidget(m_testButton);
    m_networkSaveButton = new Button(QStringLiteral("保存网络设置"), networkActions);
    m_networkSaveButton->setVariant(Button::Variant::kSecondary);
    connect(m_networkSaveButton, &QAbstractButton::clicked, this, [this] {
        if (saveNetworkSettings()) {
            ToastHost::show(this, QStringLiteral("网络设置已保存"), QString(), ToastTone::kSuccess);
        }
    });
    networkLayout->addWidget(m_networkSaveButton);
    m_refreshMirrorsButton = new Button(QStringLiteral("更新镜像列表"), networkActions);
    m_refreshMirrorsButton->setVariant(Button::Variant::kGhost);
    m_refreshMirrorsButton->setIcon(Icon::kRefresh);
    connect(m_refreshMirrorsButton, &QAbstractButton::clicked, this,
            [this] { refreshMirrorsOnline(); });
    networkLayout->addWidget(m_refreshMirrorsButton);
    networkLayout->addWidget(m_connectionPill);
    networkLayout->addStretch(1);
    body->addWidget(networkActions);
    content->insertWidget(qMax(0, content->count() - 1), card);
    loadCachedMirrors();
}

void SettingsPage::setOnboardingReady(bool ready) {
    m_onboardingReady = ready;
    m_profileCard->setVisible(ready);
    m_saveButton->setVisible(ready);
    m_setupCard->setVisible(!ready);
    const bool uninitializedMissingProfile =
        !ready && m_profileSaveError.contains(QStringLiteral("尚未保存目录档案"));
    m_setupError->setText(m_profileSaveError);
    m_setupError->setVisible(!ready && !m_profileSaveError.isEmpty() && !uninitializedMissingProfile);
    m_networkSaveButton->setVisible(true);
}

void SettingsPage::updateSourceVisibility() {
    // Hiding a field must not destroy its unsaved draft.
    const bool custom = m_sourceBox->currentData().toString() == QLatin1String("__custom__");
    m_gitAddressRow->setVisible(custom);
    const bool customNpm = m_npmBox != nullptr && m_npmBox->currentData().toString() == QLatin1String("__custom__");
    if (m_npmAddressRow != nullptr) {
        m_npmAddressRow->setVisible(customNpm);
    }
    if (!custom && !customNpm && m_networkError != nullptr) {
        m_networkError->clear();
        m_networkError->hide();
    }
}

void SettingsPage::buildAboutCard(QWidget* container, QVBoxLayout* content) {
    auto* card = new Card(container);
    card->setObjectName(QStringLiteral("aboutCard"));
    auto* body = card->body();

    const QString rawVersion = QCoreApplication::applicationVersion().trimmed();
    const QString displayVersion =
        rawVersion.isEmpty()
            ? QStringLiteral("未记录")
            : ((rawVersion.startsWith(QLatin1Char('v')) || rawVersion.startsWith(QLatin1Char('V')))
                   ? rawVersion
                   : QStringLiteral("v%1").arg(rawVersion));
    auto* versionLabel = new Label(displayVersion, TextRole::kMono, card);
    versionLabel->setSelectable(true);
    body->addWidget(settingRow(QStringLiteral("软件版本"), QString(), versionLabel, card));

    const QString protocolText =
        QStringLiteral("ST-Sync Native v%1.%2")
            .arg(stsync::protocol::kProtocolMajor)
            .arg(stsync::protocol::kProtocolMinor);
    auto* protocolLabel = new Label(protocolText, TextRole::kSecondary, card);
    protocolLabel->setSelectable(true);
    body->addWidget(settingRow(QStringLiteral("同步协议"), QString(), protocolLabel, card));

    content->insertWidget(qMax(0, content->count() - 1), card);

    // 3rd-level entry row: 开源许可
    auto* licensesRow = new SettingsCategoryRow(
        Icon::kShield, QStringLiteral("开源许可"), QString(), container);
    licensesRow->setObjectName(QStringLiteral("settingsAboutLicensesRow"));
    connect(licensesRow, &QAbstractButton::clicked, this, [this] {
        openCategory(QStringLiteral("licenses"));
    });
    content->insertWidget(qMax(0, content->count() - 1), licensesRow);
}

void SettingsPage::buildLicensesPage(QWidget* container, QVBoxLayout* content) {
    auto addNoticeCard = [&](const QString& title,
                             const QString& subtitle,
                             const QVector<QPair<QString, QString>>& rows) {
        auto* card = new Card(container);
        auto* body = card->body();
        body->addWidget(new SectionHeader(title, subtitle, nullptr, card));
        for (const auto& pair : rows) {
            auto* val = new Label(pair.second, TextRole::kSecondary, card);
            val->setSelectable(true);
            body->addWidget(settingRow(pair.first, QString(), val, card));
        }
        content->insertWidget(qMax(0, content->count() - 1), card);
    };

    addNoticeCard(
        QStringLiteral("ST-Sync"),
        QString(),
        {
            {QStringLiteral("软件开源协议"), QStringLiteral("Apache-2.0")},
        });

    addNoticeCard(
        QStringLiteral("Windows 桌面端组件"),
        QString(),
        {
            {QStringLiteral("Qt 6（Core / Gui / Widgets / Network / Svg）"), QStringLiteral("LGPL-3.0 / 商业可选")},
            {QStringLiteral("MSVC 运行库"), QStringLiteral("Microsoft Redistributable")},
            {QStringLiteral("Node.js / npm / Git（含环境包或自备）"), QStringLiteral("MIT / Artistic-2.0 / GPL-2.0")},
        });

    addNoticeCard(
        QStringLiteral("Android 移动端组件"),
        QString(),
        {
            {QStringLiteral("fogtape/nodejs-mobile（Node.js 24 运行时）"), QStringLiteral("MIT")},
            {QStringLiteral("npm"), QStringLiteral("Artistic-2.0")},
            {QStringLiteral("libc++_shared.so（Android NDK）"), QStringLiteral("Apache-2.0 with LLVM Exception")},
            {QStringLiteral("Kotlin / AndroidX / Jetpack Compose / Coroutines"), QStringLiteral("Apache-2.0")},
        });

    addNoticeCard(
        QStringLiteral("图标与动效资产"),
        QString(),
        {
            {QStringLiteral("ST-Sync 原创矢量图标库"), QStringLiteral("Apache-2.0")},
            {QStringLiteral("Lucide Icons（github.com/lucide-icons/lucide）"), QStringLiteral("ISC")},
        });
}

void SettingsPage::activate() {
    QElapsedTimer profileRead;
    const bool profiling = property("stsyncNavigationProfiling").toBool();
    if (profiling) profileRead.start();
    if (!m_profileInjected) {
        loadStoredProfile();
    }
    if (profiling) setProperty("stsyncProfileIoNs", profileRead.nsecsElapsed());
    syncFromSettings();
    computeProfile();
}

void SettingsPage::setProfile(const Profile& profile) {
    const bool was_saving = m_saveRequested;
    m_saveRequested = false;
    m_profile = profile;
    m_profileInjected = true;
    if (was_saving) {
        // Persist profile hints only after the application accepted the save.
        AppSettings& settings = AppSettings::instance();
        settings.setProfileName(text_from_utf8(profile.display_name));
        settings.setProfilePath(QDir::toNativeSeparators(
            QDir::cleanPath(text_from_utf8(profile.data_space_root))));
        settings.setProfileOrigin(QStringLiteral("existing"));
    }
    refreshProfileEditors();
    m_saveStatus->setText(was_saving ? QStringLiteral("档案已保存。")
                                     : QStringLiteral("已读取当前档案。"));
    if (was_saving) {
        ToastHost::show(this, QStringLiteral("配置已保存"), QString(), ToastTone::kSuccess);
    }
}

void SettingsPage::setProfileSaveError(const QString& message) {
    m_saveRequested = false;
    m_profileSaveError = message.trimmed();
    const bool uninitializedMissingProfile =
        !m_onboardingReady && m_profileSaveError.contains(QStringLiteral("尚未保存目录档案"));
    m_setupError->setText(m_profileSaveError);
    m_setupError->setVisible(!m_onboardingReady && !m_profileSaveError.isEmpty() && !uninitializedMissingProfile);
    if (message.trimmed().isEmpty()) {
        m_saveStatus->setText(QStringLiteral("档案已保存。"));
        m_profilePathError->clear();
        m_profilePathError->hide();
        return;
    }
    m_saveStatus->setText(QStringLiteral("档案未保存：%1").arg(message.trimmed()));
    m_profilePathError->setText(message.trimmed());
    m_profilePathError->show();
    // Do not show a scary red error toast on fresh uninitialized startup when
    // profile.json simply has not been created yet.
    if (!uninitializedMissingProfile) {
        ToastHost::show(this, QStringLiteral("配置未保存"), message.trimmed(), ToastTone::kDanger);
    }
}

void SettingsPage::loadStoredProfile() {
    const ProfileStore store(path_from_utf8(profile_root_text(m_profileFile)));
    if (const std::optional<LoadedProfile> loaded = store.load(nullptr)) {
        m_profile = loaded->profile;
        m_saveStatus->setText(loaded->recovered_from_backup
                                  ? QStringLiteral("当前档案来自上一次中断前的备份文件。")
                                  : QStringLiteral("已读取本机档案文件。"));
    } else {
        m_profile = Profile{};
        m_saveStatus->setText(
            QStringLiteral("尚未配置酒馆，完成首次设置后会显示在这里。"));
    }
    refreshProfileEditors();
}

void SettingsPage::refreshProfileEditors() {
    m_updating = true;
    const QString nativePath = QDir::toNativeSeparators(text_from_utf8(m_profile.data_space_root));
    m_profileNameEdit->setText(text_from_utf8(m_profile.display_name));
    m_profilePathEdit->setText(nativePath);
    if (m_profilePathError != nullptr) {
        m_profilePathError->clear();
        m_profilePathError->hide();
    }

    m_activeInstanceBox->clear();
    int active = -1;
    for (std::size_t index = 0; index < m_profile.instances.size(); ++index) {
        const TavernInstance& instance = m_profile.instances[index];
        const QString relPath = text_from_utf8(instance.relative_path);
        const QString ver = text_from_utf8(instance.version_hint);
        m_activeInstanceBox->addItem(
            ver.isEmpty() ? relPath : QStringLiteral("%1（%2）").arg(relPath, ver));
        if (instance.active) {
            active = static_cast<int>(index);
        }
    }
    if (active >= 0) {
        m_activeInstanceBox->setCurrentIndex(active);
    }
    m_activeInstanceBox->setEnabled(!m_profile.instances.empty());
    if (m_activeInstanceRow != nullptr) {
        m_activeInstanceRow->setVisible(m_profile.instances.size() >= 2);
    }

    m_scopeControl->setCurrentIndex(
        qBound(0, static_cast<int>(m_profile.scope.kind),
               static_cast<int>(core::ScopeKind::kWholeMaterialSpace)));
    rebuildMappingRows();
    rebuildExtraRows();
    applyScopeVisibility();
    m_updating = false;
    computeProfile();
}

void SettingsPage::applyScopeVisibility() {
    const int idx = m_scopeControl->currentIndex();
    const bool with_extras = idx == static_cast<int>(core::ScopeKind::kTavernWithExtras);
    m_extrasBox->setVisible(with_extras);
    if (m_scopeDescription != nullptr) {
        if (idx == static_cast<int>(core::ScopeKind::kTavernOnly)) {
            m_scopeDescription->setText(QStringLiteral("仅同步识别到的酒馆目录本身，不包含外围同级文件夹。"));
        } else if (idx == static_cast<int>(core::ScopeKind::kTavernWithExtras)) {
            m_scopeDescription->setText(QStringLiteral("同步酒馆本体，并额外同步下方勾选的同级目录或自定义相对目录。"));
        } else {
            m_scopeDescription->setText(QStringLiteral("同步所选总目录下的全部用户文件夹（自动跳过系统与缓存目录）。"));
        }
    }
}

void SettingsPage::rebuildExtraRows() {
    m_detectedExtraSwitches.clear();
    if (m_detectedExtrasLayout != nullptr) {
        while (QLayoutItem* item = m_detectedExtrasLayout->takeAt(0)) {
            if (QWidget* w = item->widget()) {
                w->hide();
                w->deleteLater();
            }
            delete item;
        }
    }

    for (QWidget* row : m_extraRows) {
        m_extrasLayout->removeWidget(row);
        row->hide();
        row->deleteLater();
    }
    m_extraRows.clear();

    QSet<QString> selectedExtras;
    for (const std::string& extra : m_profile.scope.extras) {
        const QString clean = text_from_utf8(extra).trimmed();
        if (!clean.isEmpty()) {
            selectedExtras.insert(clean);
        }
    }

    // Discover sibling user directories under the selected root folder.
    QSet<QString> detectedNames;
    const QString rootText = m_profilePathEdit != nullptr ? m_profilePathEdit->text().trimmed() : QString();
    const QDir rootDir(rootText);
    if (!rootText.isEmpty() && rootDir.exists()) {
        QString tavernTopAncestor;
        if (const TavernInstance* active = m_profile.active_instance()) {
            const QString rel = text_from_utf8(active->relative_path).replace(QLatin1Char('\\'), QLatin1Char('/'));
            tavernTopAncestor = rel.section(QLatin1Char('/'), 0, 0);
        }
        static const QSet<QString> kIgnoredDirs = {
            QStringLiteral(".git"),
            QStringLiteral(".stsync"),
            QStringLiteral("_sync-report"),
            QStringLiteral("node_modules"),
            QStringLiteral(".github"),
            QStringLiteral(".vscode"),
        };
        const QFileInfoList entries = rootDir.entryInfoList(
            QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase);
        QStringList candidates;
        for (const QFileInfo& info : entries) {
            const QString name = info.fileName();
            if (name == tavernTopAncestor || kIgnoredDirs.contains(name)) {
                continue;
            }
            candidates.append(name);
            detectedNames.insert(name);
        }
        if (!candidates.isEmpty() && m_detectedExtrasLayout != nullptr) {
            const Theme& theme = Theme::instance();
            const ThemeTokens& t = theme.tokens();
            auto* hint = new Label(QStringLiteral("总目录下的同级文件夹"), TextRole::kCaption, m_detectedExtrasBox);
            m_detectedExtrasLayout->addWidget(hint);

            auto* gridHost = new QWidget(m_detectedExtrasBox);
            auto* grid = new QGridLayout(gridHost);
            grid->setContentsMargins(0, theme.scaled(4.0), 0, theme.scaled(4.0));
            grid->setHorizontalSpacing(theme.scaled(t.spaceSm));
            grid->setVerticalSpacing(theme.scaled(t.spaceSm));

            const QString tileStyle = QStringLiteral(
                "QWidget#extraFolderTile {"
                "  background-color: %1;"
                "  border: 1px solid %2;"
                "  border-radius: %3px;"
                "}")
                .arg(t.surfaceSunken.name(QColor::HexArgb),
                     t.border.name(QColor::HexArgb))
                .arg(theme.scaled(10.0));

            for (int i = 0; i < candidates.size(); ++i) {
                const QString& name = candidates[i];
                auto* tile = new QWidget(gridHost);
                tile->setObjectName(QStringLiteral("extraFolderTile"));
                tile->setStyleSheet(tileStyle);
                auto* tileLayout = new QHBoxLayout(tile);
                tileLayout->setContentsMargins(theme.scaled(12.0), theme.scaled(8.0),
                                               theme.scaled(10.0), theme.scaled(8.0));
                tileLayout->setSpacing(theme.scaled(8.0));

                auto* nameLabel = new Label(name, TextRole::kBody, tile);
                nameLabel->setWordWrap(false);
                tileLayout->addWidget(nameLabel, 1, Qt::AlignVCenter);

                auto* sw = new Switch(tile);
                sw->setAccessibleName(name);
                sw->setChecked(selectedExtras.contains(name));
                connect(sw, &QAbstractButton::toggled, this, [this](bool) {
                    if (!m_updating) {
                        computeProfile();
                    }
                });
                tileLayout->addWidget(sw, 0, Qt::AlignVCenter);

                grid->addWidget(tile, i / 2, i % 2);
                m_detectedExtraSwitches.append({name, sw});
            }
            grid->setColumnStretch(0, 1);
            grid->setColumnStretch(1, 1);
            m_detectedExtrasLayout->addWidget(gridHost);
        }
    }
    if (m_detectedExtrasBox != nullptr) {
        m_detectedExtrasBox->setVisible(!m_detectedExtraSwitches.isEmpty());
    }

    for (const std::string& extra : m_profile.scope.extras) {
        const QString text = text_from_utf8(extra).trimmed();
        if (!text.isEmpty() && !detectedNames.contains(text)) {
            addExtraRow(text);
        }
    }
}

void SettingsPage::addExtraRow(const QString& relative_path) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* row = new QWidget(m_extrasBox);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceSm));
    auto* edit = new QLineEdit(row);
    edit->setText(relative_path);
    edit->setPlaceholderText(QStringLiteral("相对根目录，例如 assets/角色卡"));
    edit->setAccessibleName(QStringLiteral("附加目录"));
    connect(edit, &QLineEdit::textEdited, this, [this] { computeProfile(); });
    layout->addWidget(edit, 1);
    auto* remove = new Button(QString(), row);
    remove->setVariant(Button::Variant::kGhost);
    remove->setIcon(Icon::kTrash);
    remove->setIconOnly(true);
    remove->setCompact(true);
    remove->setTooltipAndName(QStringLiteral("移除附加目录"));
    connect(remove, &QAbstractButton::clicked, this, [this, row] {
        m_extraRows.removeAll(row);
        m_extrasLayout->removeWidget(row);
        row->hide();
        row->deleteLater();
        computeProfile();
    });
    layout->addWidget(remove);
    // The add button stays last.
    m_extrasLayout->insertWidget(qMax(0, m_extrasLayout->count() - 1), row);
    m_extraRows.append(row);
}

void SettingsPage::rebuildMappingRows() {
    for (MappingRow* mapping : m_mappingRows) {
        if (mapping->row != nullptr) {
            m_mappingsLayout->removeWidget(mapping->row);
            mapping->row->hide();
            mapping->row->deleteLater();
        }
        delete mapping;
    }
    m_mappingRows.clear();
    for (const ProfileMapping& mapping : m_profile.mappings) {
        addMappingRow(mapping);
    }
}

void SettingsPage::addMappingRow(const ProfileMapping& mapping) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* row = new QWidget(m_mappingsBox);
    auto* layout = new QVBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceSm));

    auto* head = new QWidget(row);
    auto* headLayout = new QHBoxLayout(head);
    headLayout->setContentsMargins(0, 0, 0, 0);
    headLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* device = new QLineEdit(head);
    device->setText(text_from_utf8(mapping.device_name));
    device->setPlaceholderText(QStringLiteral("对端设备名称"));
    device->setAccessibleName(QStringLiteral("对端设备"));
    headLayout->addWidget(device, 1);
    headLayout->addWidget(new Label(QStringLiteral("启用"), TextRole::kCaption, head));
    auto* enabled = new Switch(head);
    enabled->setAccessibleName(QStringLiteral("启用映射"));
    enabled->setChecked(mapping.range.enabled);
    headLayout->addWidget(enabled, 0, Qt::AlignVCenter);
    auto* remove = new Button(QString(), head);
    remove->setVariant(Button::Variant::kGhost);
    remove->setIcon(Icon::kTrash);
    remove->setIconOnly(true);
    remove->setCompact(true);
    remove->setTooltipAndName(QStringLiteral("删除映射"));
    headLayout->addWidget(remove);
    layout->addWidget(new FormField(QStringLiteral("对端设备"), head, row));

    auto* source = new QLineEdit(row);
    source->setText(text_from_utf8(mapping.range.source_relative));
    source->setPlaceholderText(QStringLiteral("来源相对路径，例如 data"));
    source->setAccessibleName(QStringLiteral("来源相对路径"));
    layout->addWidget(new FormField(QStringLiteral("来源"), source, row));

    auto* target = new QLineEdit(row);
    target->setText(text_from_utf8(mapping.range.target_relative));
    target->setPlaceholderText(QStringLiteral("目标相对路径，例如 data"));
    target->setAccessibleName(QStringLiteral("目标相对路径"));
    layout->addWidget(new FormField(QStringLiteral("目标"), target, row));

    auto* entry = new MappingRow;
    entry->row = row;
    entry->device = device;
    entry->source = source;
    entry->target = target;
    entry->enabled = enabled;
    entry->mapping_id = text_from_utf8(mapping.mapping_id);
    connect(remove, &QAbstractButton::clicked, this, [this, entry] {
        m_mappingRows.removeAll(entry);
        if (entry->row != nullptr) {
            m_mappingsLayout->removeWidget(entry->row);
            entry->row->hide();
            entry->row->deleteLater();
        }
        delete entry;
        computeProfile();
    });
    for (QLineEdit* edit : {device, source, target}) {
        connect(edit, &QLineEdit::textEdited, this, [this] { computeProfile(); });
    }
    connect(enabled, &QAbstractButton::toggled, this, [this] { computeProfile(); });

    m_mappingsLayout->insertWidget(qMax(0, m_mappingsLayout->count() - 1), row);
    m_mappingRows.append(entry);
}

void SettingsPage::computeProfile() {
    if (m_updating) {
        return;
    }
    Profile profile = m_profile;
    profile.display_name = utf8_from_text(m_profileNameEdit->text().trimmed());
    profile.data_space_root = profile_root_text(m_profilePathEdit->text().trimmed());

    const int active = m_activeInstanceBox->currentIndex();
    for (std::size_t index = 0; index < profile.instances.size(); ++index) {
        profile.instances[index].active = static_cast<int>(index) == active;
    }

    const int scope_index =
        qBound(0, m_scopeControl->currentIndex(),
               static_cast<int>(core::ScopeKind::kWholeMaterialSpace));
    profile.scope.kind = static_cast<core::ScopeKind>(scope_index);
    profile.scope.extras.clear();
    QSet<QString> seenExtras;
    for (const auto& pair : m_detectedExtraSwitches) {
        if (pair.second != nullptr && pair.second->isChecked()) {
            const QString value = pair.first.trimmed();
            if (!value.isEmpty() && !seenExtras.contains(value)) {
                seenExtras.insert(value);
                profile.scope.extras.push_back(utf8_from_text(value));
            }
        }
    }
    for (QWidget* row : m_extraRows) {
        const QLineEdit* edit = row->findChild<QLineEdit*>();
        if (edit != nullptr) {
            const QString value = edit->text().trimmed();
            if (!value.isEmpty() && !seenExtras.contains(value)) {
                seenExtras.insert(value);
                profile.scope.extras.push_back(utf8_from_text(value));
            }
        }
    }
    const TavernInstance* active_instance = profile.active_instance();
    if (profile.scope.kind == core::ScopeKind::kWholeMaterialSpace) {
        profile.scope.tavern_relative_path.clear();
    } else {
        profile.scope.tavern_relative_path =
            active_instance != nullptr ? active_instance->relative_path : std::string();
    }

    profile.mappings.clear();
    for (MappingRow* mapping : m_mappingRows) {
        const QString device = mapping->device->text().trimmed();
        const QString source = mapping->source->text().trimmed();
        const QString target = mapping->target->text().trimmed();
        if (device.isEmpty() && source.isEmpty() && target.isEmpty()) {
            continue;
        }
        ProfileMapping entry;
        entry.mapping_id = utf8_from_text(
            mapping->mapping_id.isEmpty()
                ? stable_id(QStringLiteral("mapping-"),
                            device + QLatin1Char('|') + source + QLatin1Char('|') + target)
                : mapping->mapping_id);
        entry.device_name = utf8_from_text(device);
        entry.device_id = device.isEmpty()
                              ? std::string()
                              : utf8_from_text(stable_id(QStringLiteral("device-"), device));
        entry.range.mapping_id = entry.mapping_id;
        entry.range.source_relative = utf8_from_text(source);
        entry.range.target_relative = utf8_from_text(target);
        entry.range.enabled = mapping->enabled->isChecked();
        profile.mappings.push_back(std::move(entry));
    }

    m_profile = profile;
    showValidation();
}

void SettingsPage::showValidation() {
    const ProfileReport report = validate_profile(m_profile);
    QStringList blocking;
    QStringList advisory;
    for (const ProfileIssue& issue : report.blocking) {
        QString line = text_from_utf8(label_for_profile_issue(issue.kind));
        if (!issue.detail.empty()) {
            line += QStringLiteral("：%1").arg(text_from_utf8(issue.detail));
        }
        if (!issue.path.empty()) {
            line += QStringLiteral("（%1）").arg(text_from_utf8(issue.path));
        }
        blocking.append(QStringLiteral("· %1").arg(line));
    }
    for (const core::MappingIssue& issue : report.mapping_blocking) {
        QString line = text_from_utf8(label_for_mapping_issue(issue.kind));
        if (!issue.detail.empty()) {
            line += QStringLiteral("：%1").arg(text_from_utf8(issue.detail));
        }
        blocking.append(QStringLiteral("· %1").arg(line));
    }
    for (const core::MappingIssue& issue : report.mapping_advisories) {
        QString line = text_from_utf8(label_for_mapping_issue(issue.kind));
        if (!issue.detail.empty()) {
            line += QStringLiteral("：%1").arg(text_from_utf8(issue.detail));
        }
        advisory.append(QStringLiteral("· %1").arg(line));
    }

    m_blockingCount = static_cast<int>(blocking.size());
    m_advisoryCount = static_cast<int>(advisory.size());
    m_validationText.clear();
    if (!blocking.isEmpty()) {
        m_validationText += QStringLiteral("阻塞项（%1）：\n%2")
                                .arg(blocking.size())
                                .arg(blocking.join(QLatin1Char('\n')));
    }
    if (!advisory.isEmpty()) {
        if (!m_validationText.isEmpty()) {
            m_validationText += QLatin1Char('\n');
        }
        m_validationText += QStringLiteral("提示项（%1）：\n%2")
                                .arg(advisory.size())
                                .arg(advisory.join(QLatin1Char('\n')));
    }
    m_validationBlocking->setText(
        blocking.isEmpty()
            ? QString()
            : QStringLiteral("阻塞项（修正后才能保存）：\n%1").arg(blocking.join(QLatin1Char('\n'))));
    m_validationBlocking->setVisible(!blocking.isEmpty());
    m_validationAdvisory->setText(advisory.isEmpty()
                                      ? QString()
                                      : QStringLiteral("提示项：\n%1")
                                            .arg(advisory.join(QLatin1Char('\n'))));
    m_validationAdvisory->setVisible(!advisory.isEmpty());
}

void SettingsPage::clearValidation() {
    m_validationBlocking->setText(QString());
    m_validationBlocking->hide();
    m_validationAdvisory->setText(QString());
    m_validationAdvisory->hide();
    m_validationText.clear();
    m_blockingCount = 0;
    m_advisoryCount = 0;
}

Profile SettingsPage::editedProfile() {
    computeProfile();
    return m_profile;
}

void SettingsPage::syncFromSettings() {
    const AppSettings& settings = AppSettings::instance();
    const bool previous = m_updating;
    m_updating = true;
    if (m_setColorPresetIndex) {
        m_setColorPresetIndex(static_cast<int>(settings.colorPreset()));
    }
    m_themeControl->setCurrentIndex(static_cast<int>(settings.themeMode()));
    m_motionControl->setCurrentIndex(static_cast<int>(settings.motionOverride()));
    m_transparencyControl->setCurrentIndex(static_cast<int>(settings.transparencyOverride()));
    const double scale = settings.textScale();
    int scaleIndex = 1;
    for (int i = 0; i < kTextScaleStepCount; ++i) {
        if (qAbs(kTextScaleSteps[i] - scale) < 0.01) {
            scaleIndex = i;
        }
    }
    m_textScaleControl->setCurrentIndex(scaleIndex);
    m_contrastControl->setCurrentIndex(static_cast<int>(settings.highContrastMode()));
    if (m_strictLanSwitch != nullptr) {
        m_strictLanSwitch->setChecked(settings.strictLanOnly());
    }
    if (m_fullUnfilteredSyncSwitch != nullptr) {
        m_fullUnfilteredSyncSwitch->setChecked(settings.fullUnfilteredSync());
    }
    const QString savedSource = settings.downloadSource();
    const QString savedGitMirror = settings.gitMirror().trimmed();
    if (savedSource == QLatin1String("mirror")) {
        m_sourceBox->setCurrentIndex(1);
    } else if (savedSource == QLatin1String("custom")) {
        int matchedSource = -1;
        for (int i = 0; i < m_sourceBox->count(); ++i) {
            const QString val = m_sourceBox->itemData(i).toString();
            if (val.startsWith(QLatin1String("http")) && val.compare(savedGitMirror, Qt::CaseInsensitive) == 0) {
                matchedSource = i;
                break;
            }
        }
        if (matchedSource >= 0) {
            m_sourceBox->setCurrentIndex(matchedSource);
        } else {
            m_sourceBox->setCurrentIndex(m_sourceBox->count() - 1);
        }
    } else {
        m_sourceBox->setCurrentIndex(0);
    }
    m_proxyEdit->setText(settings.proxy());
    if (!m_gitAddressEdit->isModified()) m_gitAddressEdit->setText(savedGitMirror);
    if (m_npmBox != nullptr) {
        const QString savedNpm = settings.npmRegistry().trimmed();
        int matched = -1;
        for (int i = 0; i < m_npmBox->count(); ++i) {
            const QString itemValue = m_npmBox->itemData(i).toString();
            if (itemValue != QLatin1String("__custom__") && itemValue.compare(savedNpm, Qt::CaseInsensitive) == 0) {
                matched = i;
                break;
            }
        }
        if (matched >= 0) {
            m_npmBox->setCurrentIndex(matched);
        } else {
            m_npmBox->setCurrentIndex(m_npmBox->count() - 1);
            if (m_npmAddressEdit != nullptr && !m_npmAddressEdit->isModified()) {
                m_npmAddressEdit->setText(savedNpm);
            }
        }
    }
    updateSourceVisibility();
    m_updating = previous;
}

void SettingsPage::saveProfile() {
    if (!m_onboardingReady) {
        emit setupRequested();
        return;
    }
    computeProfile();

    const QString path = m_profilePathEdit->text().trimmed();
    if (path.isEmpty()) {
        m_profilePathError->setText(QStringLiteral("请选择资料空间根目录。"));
        m_profilePathError->show();
        return;
    }
    if (!QFileInfo(path).isAbsolute()) {
        m_profilePathError->setText(QStringLiteral("根目录必须是绝对路径：%1").arg(path));
        m_profilePathError->show();
        return;
    }
    if (!QFileInfo::exists(path)) {
        m_profilePathError->setText(
            QStringLiteral("目录不存在或不可访问：%1（可重新指定，或先在首次设置中接管）").arg(path));
        m_profilePathError->show();
        return;
    }
    m_profilePathError->clear();
    m_profilePathError->hide();

    if (!saveNetworkSettings()) return;

    if (m_profile.instances.empty()) {
        ToastHost::show(this, QStringLiteral("设置已保存"),
                        QStringLiteral("请先在「酒馆」页添加酒馆目录。"), ToastTone::kInfo);
        return;
    }
    if (m_blockingCount > 0) {
        ToastHost::show(this, QStringLiteral("配置有误，暂未保存"),
                        QStringLiteral("请先修正页面中标红的 %1 项设置。").arg(m_blockingCount),
                        ToastTone::kWarning);
        return;
    }
    m_saveRequested = true;
    emit profileSaveRequested(m_profile);
}

bool SettingsPage::saveNetworkSettings() {
    const QString sourceData = m_sourceBox->currentData().toString();
    const bool customGit = sourceData == QLatin1String("__custom__");
    const bool presetUrlMirror = sourceData.startsWith(QLatin1String("http"));
    const QString gitAddress = customGit ? m_gitAddressEdit->text().trimmed()
                                         : (presetUrlMirror ? sourceData : QString());
    if (customGit && gitAddress.isEmpty()) {
        m_networkError->setText(QStringLiteral("请输入自定义 Git 仓库地址。"));
        m_networkError->show();
        m_gitAddressEdit->setFocus();
        return false;
    }
    const bool customNpm = m_npmBox != nullptr && m_npmBox->currentData().toString() == QLatin1String("__custom__");
    const QString npmValue = customNpm
        ? (m_npmAddressEdit != nullptr ? m_npmAddressEdit->text().trimmed() : QString())
        : (m_npmBox != nullptr ? m_npmBox->currentData().toString() : QString());
    if (customNpm && !npmValue.startsWith(QLatin1String("http://")) && !npmValue.startsWith(QLatin1String("https://"))) {
        m_networkError->setText(QStringLiteral("自定义 npm 镜像地址需要以 http:// 或 https:// 开头。"));
        m_networkError->show();
        if (m_npmAddressEdit != nullptr) m_npmAddressEdit->setFocus();
        return false;
    }
    const QString proxy = m_proxyEdit->text().trimmed();
    if (!proxy.isEmpty() && !proxy.startsWith(QLatin1String("http://")) &&
        !proxy.startsWith(QLatin1String("https://")) &&
        !proxy.startsWith(QLatin1String("socks5://"))) {
        m_networkError->setText(QStringLiteral("代理需要以 http://、https:// 或 socks5:// 开头。"));
        m_networkError->show();
        return false;
    }
    m_networkError->clear();
    m_networkError->hide();

    AppSettings& settings = AppSettings::instance();
    settings.setDownloadSource(sourceData == QLatin1String("mirror")    ? QStringLiteral("mirror")
                               : (customGit || presetUrlMirror)          ? QStringLiteral("custom")
                                                                         : QStringLiteral("official"));
    settings.setProxy(proxy);
    settings.setNpmRegistry(npmValue);
    if (customNpm && m_npmAddressEdit != nullptr) {
        m_npmAddressEdit->setText(npmValue);
        m_npmAddressEdit->setModified(false);
    }
    if (customGit || presetUrlMirror) {
        settings.setGitMirror(gitAddress);
        m_gitAddressEdit->setText(gitAddress);
        m_gitAddressEdit->setModified(false);
    }


    return true;
}

void SettingsPage::testConnection() {
    const QString proxyText = m_proxyEdit->text().trimmed();
    if (!proxyText.isEmpty() && !proxyText.startsWith(QLatin1String("http://")) &&
        !proxyText.startsWith(QLatin1String("https://")) &&
        !proxyText.startsWith(QLatin1String("socks5://"))) {
        m_networkError->setText(QStringLiteral("代理需要以 http://、https:// 或 socks5:// 开头。"));
        m_networkError->show();
        return;
    }
    m_networkError->clear();
    m_networkError->hide();

    const QString sourceData = m_sourceBox->currentData().toString();
    QUrl targetUrl;
    if (sourceData == QLatin1String("mirror")) {
        targetUrl = QUrl(QStringLiteral("https://gitee.com"));
    } else if (sourceData.startsWith(QLatin1String("http"))) {
        targetUrl = QUrl(sourceData);
    } else if (sourceData == QLatin1String("__custom__")) {
        const QString custom = m_gitAddressEdit->text().trimmed();
        targetUrl = QUrl(custom);
        if (!targetUrl.isValid() || (targetUrl.scheme() != QLatin1String("http") &&
                                     targetUrl.scheme() != QLatin1String("https"))) {
            ToastHost::show(this, QStringLiteral("酒馆源码源地址无效"),
                            QStringLiteral("请填写以 http:// 或 https:// 开头的 Git 地址。"),
                            ToastTone::kWarning);
            return;
        }
    } else {
        targetUrl = QUrl(QStringLiteral("https://github.com/SillyTavern/SillyTavern"));
    }

    auto* nam = new QNetworkAccessManager(this);
    if (!proxyText.isEmpty()) {
        const QUrl proxyUrl(proxyText);
        if (!proxyUrl.isValid() || proxyUrl.host().isEmpty()) {
            nam->deleteLater();
            m_networkError->setText(QStringLiteral("代理地址格式无效，请检查主机名与端口。"));
            m_networkError->show();
            return;
        }
        const QNetworkProxy::ProxyType ptype =
            proxyUrl.scheme() == QLatin1String("socks5") ? QNetworkProxy::Socks5Proxy
                                                         : QNetworkProxy::HttpProxy;
        QNetworkProxy np(ptype, proxyUrl.host(),
                         static_cast<quint16>(proxyUrl.port(ptype == QNetworkProxy::Socks5Proxy ? 1080 : 7890)),
                         proxyUrl.userName(), proxyUrl.password());
        nam->setProxy(np);
    }

    m_testButton->setEnabled(false);
    m_connectionPill->setStatus(Icon::kSync, QStringLiteral("测试中…"), StatusPill::Tone::kInfo);
    m_connectionPill->show();

    QNetworkRequest req(targetUrl);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ST-Sync-Desktop"));
    req.setTransferTimeout(6000);
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    QNetworkReply* reply = nam->head(req);
    connect(reply, &QNetworkReply::finished, this, [this, nam, reply, elapsed, targetUrl] {
        const qint64 ms = elapsed->elapsed();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = reply->error() == QNetworkReply::NoError || (httpStatus >= 200 && httpStatus < 400);
        const QString errStr = reply->errorString();
        reply->deleteLater();
        nam->deleteLater();
        m_testButton->setEnabled(true);
        if (ok) {
            m_connectionPill->setStatus(Icon::kCheck, QStringLiteral("连接正常（%1 ms）").arg(ms),
                                        StatusPill::Tone::kSuccess);
            ToastHost::show(this, QStringLiteral("酒馆源码源连接正常"),
                            QStringLiteral("%1 响应耗时 %2 ms").arg(targetUrl.host()).arg(ms),
                            ToastTone::kSuccess);
        } else {
            m_connectionPill->setStatus(Icon::kAlert, QStringLiteral("连接失败"),
                                        StatusPill::Tone::kDanger);
            ToastHost::show(this, QStringLiteral("无法连接到酒馆源码源"),
                            errStr.isEmpty() ? QStringLiteral("请检查网络或代理设置。") : errStr,
                            ToastTone::kDanger);
        }
    });
}

void SettingsPage::loadCachedMirrors() {
    const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (cacheDir.isEmpty()) return;
    QFile file(QDir(cacheDir).filePath(QStringLiteral("mirrors-cache.json")));
    if (!file.open(QIODevice::ReadOnly)) return;
    applyMirrorsJson(file.readAll());
}

bool SettingsPage::applyMirrorsJson(const QByteArray& raw) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;
    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("schemaVersion")).toInt(-1) != 1) return false;

    const QJsonArray ghArr = root.value(QStringLiteral("githubMirrors")).toArray();
    const QJsonArray npmArr = root.value(QStringLiteral("npmRegistries")).toArray();
    if (ghArr.isEmpty() || npmArr.isEmpty()) return false;

    QVector<QPair<QString, QString>> ghItems;
    for (const QJsonValue& val : ghArr) {
        const QJsonObject obj = val.toObject();
        const QString id = obj.value(QStringLiteral("id")).toString().trimmed();
        const QString label = obj.value(QStringLiteral("label")).toString().trimmed();
        const QString gitUrl = obj.value(QStringLiteral("gitUrl")).toString().trimmed();
        if (label.isEmpty()) continue;
        if (id == QLatin1String("official") || gitUrl.isEmpty()) {
            ghItems.append({label, QStringLiteral("official")});
        } else if (id == QLatin1String("gitee")) {
            ghItems.append({label, QStringLiteral("mirror")});
        } else if (gitUrl.startsWith(QLatin1String("http://")) || gitUrl.startsWith(QLatin1String("https://"))) {
            ghItems.append({label, gitUrl});
        }
    }

    QVector<QPair<QString, QString>> npmItems;
    for (const QJsonValue& val : npmArr) {
        const QJsonObject obj = val.toObject();
        const QString label = obj.value(QStringLiteral("label")).toString().trimmed();
        const QString url = obj.value(QStringLiteral("url")).toString().trimmed();
        if (label.isEmpty()) continue;
        if (!url.isEmpty() && !url.startsWith(QLatin1String("http://")) && !url.startsWith(QLatin1String("https://"))) {
            continue;
        }
        npmItems.append({label, url});
    }
    if (ghItems.isEmpty() || npmItems.isEmpty()) return false;

    const bool prev = m_updating;
    m_updating = true;
    if (m_sourceBox != nullptr) {
        m_sourceBox->clear();
        for (const auto& item : ghItems) {
            m_sourceBox->addItem(item.first, item.second);
        }
        m_sourceBox->addItem(QStringLiteral("自定义 Git 地址"), QStringLiteral("__custom__"));
    }
    if (m_npmBox != nullptr) {
        m_npmBox->clear();
        for (const auto& item : npmItems) {
            m_npmBox->addItem(item.first, item.second);
        }
        m_npmBox->addItem(QStringLiteral("自定义 npm 地址"), QStringLiteral("__custom__"));
    }
    m_updating = prev;
    syncFromSettings();
    return true;
}

void SettingsPage::refreshMirrorsOnline() {
    if (m_refreshMirrorsButton == nullptr) return;
    static const QStringList kUrls = {
        QStringLiteral("https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/main/config/mirrors.json"),
        QStringLiteral("https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/develop/config/mirrors.json"),
        QStringLiteral("https://cdn.jsdelivr.net/gh/Azora-Shiraho/ST-Sync@main/config/mirrors.json"),
        QStringLiteral("https://cdn.jsdelivr.net/gh/Azora-Shiraho/ST-Sync@develop/config/mirrors.json"),
        QStringLiteral("https://ghfast.top/https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/main/config/mirrors.json"),
        QStringLiteral("https://ghfast.top/https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/develop/config/mirrors.json"),
    };

    auto* nam = new QNetworkAccessManager(this);
    const QString proxyText = m_proxyEdit != nullptr ? m_proxyEdit->text().trimmed() : QString();
    if (!proxyText.isEmpty()) {
        const QUrl proxyUrl(proxyText);
        if (proxyUrl.isValid() && !proxyUrl.host().isEmpty()) {
            const QNetworkProxy::ProxyType ptype = proxyUrl.scheme() == QLatin1String("socks5")
                                                       ? QNetworkProxy::Socks5Proxy
                                                       : QNetworkProxy::HttpProxy;
            nam->setProxy(QNetworkProxy(
                ptype, proxyUrl.host(),
                static_cast<quint16>(proxyUrl.port(ptype == QNetworkProxy::Socks5Proxy ? 1080 : 7890)),
                proxyUrl.userName(), proxyUrl.password()));
        }
    }

    m_refreshMirrorsButton->setEnabled(false);
    m_refreshMirrorsButton->setSpinning(true);
    auto tryNext = std::make_shared<std::function<void(int)>>();
    *tryNext = [this, nam, tryNext](int index) {
        if (index >= kUrls.size()) {
            nam->deleteLater();
            if (m_refreshMirrorsButton != nullptr) {
                m_refreshMirrorsButton->setSpinning(false);
                m_refreshMirrorsButton->setEnabled(true);
                m_refreshMirrorsButton->flashFeedback(Icon::kAlert, Button::FeedbackTone::kDanger, 1800);
            }
            ToastHost::show(this, QStringLiteral("更新镜像列表失败"),
                            QStringLiteral("无法连接到在线镜像清单，请检查网络或代理设置。"),
                            ToastTone::kWarning);
            return;
        }
        const QUrl url(kUrls.at(index));
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ST-Sync-Desktop"));
        req.setTransferTimeout(8000);
        QNetworkReply* reply = nam->get(req);
        connect(reply, &QNetworkReply::finished, this, [this, nam, reply, index, tryNext] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray payload = reply->readAll();
            const bool ok = reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
            reply->deleteLater();
            if (ok && applyMirrorsJson(payload)) {
                const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
                if (!cacheDir.isEmpty()) {
                    QDir().mkpath(cacheDir);
                    QFile out(QDir(cacheDir).filePath(QStringLiteral("mirrors-cache.json")));
                    if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        out.write(payload);
                    }
                }
                nam->deleteLater();
                if (m_refreshMirrorsButton != nullptr) {
                    m_refreshMirrorsButton->setSpinning(false);
                    m_refreshMirrorsButton->setEnabled(true);
                    m_refreshMirrorsButton->flashFeedback(Icon::kCheck, Button::FeedbackTone::kSuccess, 1800);
                }
                ToastHost::show(this, QStringLiteral("镜像列表已更新"),
                                QStringLiteral("已同步最新的 GitHub 与 npm 镜像源列表。"),
                                ToastTone::kSuccess);
            } else {
                (*tryNext)(index + 1);
            }
        });
    };
    (*tryNext)(0);
}

void SettingsPage::buildArchiveCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* card = new Card(container);
    card->setObjectName(QStringLiteral("archiveCard"));
    auto* body = card->body();
    body->addWidget(new SectionHeader(
        QStringLiteral("备份包（.stsync.zip）"),
        QString(),
        nullptr, card));

    m_localBackupsBox = new QWidget(card);
    m_localBackupsLayout = new QVBoxLayout(m_localBackupsBox);
    m_localBackupsLayout->setContentsMargins(0, 0, 0, 0);
    m_localBackupsLayout->setSpacing(theme.scaled(6.0));
    body->addWidget(m_localBackupsBox);

    auto* actions = new QWidget(card);
    auto* layout = new QHBoxLayout(actions);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceSm));

    m_exportArchiveButton = new Button(QStringLiteral("导出备份包"), actions);
    m_exportArchiveButton->setVariant(Button::Variant::kSecondary);
    m_exportArchiveButton->setIcon(Icon::kPackage);
    connect(m_exportArchiveButton, &QAbstractButton::clicked, this,
            [this] { exportArchiveInteractive(); });
    layout->addWidget(m_exportArchiveButton);

    m_importArchiveButton = new Button(QStringLiteral("从备份包导入"), actions);
    m_importArchiveButton->setVariant(Button::Variant::kGhost);
    m_importArchiveButton->setIcon(Icon::kFolder);
    connect(m_importArchiveButton, &QAbstractButton::clicked, this,
            [this] { emit importArchiveRequested(); });
    layout->addWidget(m_importArchiveButton);

    layout->addStretch(1);
    body->addWidget(actions);
    content->insertWidget(qMax(0, content->count() - 1), card);
    refreshLocalBackups();
}

void SettingsPage::refreshLocalBackups() {
    if (m_localBackupsLayout == nullptr || m_localBackupsBox == nullptr) return;
    while (QLayoutItem* item = m_localBackupsLayout->takeAt(0)) {
        if (QWidget* w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }

    const QString backupsDirPath = QDir(app_state_directory(QStandardPaths::AppLocalDataLocation))
                                       .filePath(QStringLiteral("backups"));
    const QDir dir(backupsDirPath);
    const QFileInfoList files = dir.exists()
                                    ? dir.entryInfoList(QStringList{QStringLiteral("*.stsync.zip"), QStringLiteral("*.zip")},
                                                        QDir::Files, QDir::Time)
                                    : QFileInfoList{};
    m_localBackupsBox->setVisible(!files.isEmpty());
    if (files.isEmpty()) return;

    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto formatSize = [](qint64 bytes) -> QString {
        if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
        if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
        return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
    };

    for (const QFileInfo& info : files) {
        auto* row = new QWidget(m_localBackupsBox);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, theme.scaled(4.0), 0, theme.scaled(4.0));
        rowLayout->setSpacing(theme.scaled(t.spaceSm));

        auto* textCol = new QVBoxLayout();
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(theme.scaled(2.0));
        auto* nameLbl = new Label(info.fileName(), TextRole::kBody, row);
        textCol->addWidget(nameLbl);
        auto* metaLbl = new Label(
            QStringLiteral("%1  %2").arg(formatSize(info.size()),
                                         info.lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm"))),
            TextRole::kCaption, row);
        textCol->addWidget(metaLbl);
        rowLayout->addLayout(textCol, 1);

        const QString fullPath = info.absoluteFilePath();
        const QString fileName = info.fileName();
        auto* saveAsBtn = new Button(QStringLiteral("另存为"), row);
        saveAsBtn->setVariant(Button::Variant::kSecondary);
        saveAsBtn->setIcon(Icon::kDownload);
        saveAsBtn->setCompact(true);
        connect(saveAsBtn, &QAbstractButton::clicked, this, [this, fullPath, fileName] {
            const QString saveDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
            const QString target = QFileDialog::getSaveFileName(
                this, QStringLiteral("另存为备份包"),
                QDir(saveDir).filePath(fileName),
                QStringLiteral("ST-Sync 备份包 (*.stsync.zip);;ZIP 压缩包 (*.zip)"));
            if (target.isEmpty()) return;
            QFile::remove(target);
            if (QFile::copy(fullPath, target)) {
                ToastHost::show(this, QStringLiteral("已导出备份包"), QFileInfo(target).fileName(), ToastTone::kSuccess);
            } else {
                ToastHost::show(this, QStringLiteral("导出失败"), QStringLiteral("无法写入目标路径。"), ToastTone::kDanger);
            }
        });
        rowLayout->addWidget(saveAsBtn, 0, Qt::AlignVCenter);

        auto* delBtn = new Button(QString(), row);
        delBtn->setVariant(Button::Variant::kGhost);
        delBtn->setIcon(Icon::kTrash);
        delBtn->setIconOnly(true);
        delBtn->setCompact(true);
        delBtn->setTooltipAndName(QStringLiteral("删除此备份包"));
        connect(delBtn, &QAbstractButton::clicked, this, [this, fullPath, fileName] {
            if (QMessageBox::question(
                    this, QStringLiteral("删除备份包？"),
                    QStringLiteral("确定删除本地备份包「%1」吗？此操作不可撤销。").arg(fileName),
                    QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) {
                return;
            }
            if (QFile::remove(fullPath)) {
                ToastHost::show(this, QStringLiteral("已删除备份包"), fileName, ToastTone::kSuccess);
                refreshLocalBackups();
            } else {
                ToastHost::show(this, QStringLiteral("删除失败"), fileName, ToastTone::kDanger);
            }
        });
        rowLayout->addWidget(delBtn, 0, Qt::AlignVCenter);

        m_localBackupsLayout->addWidget(row);
    }
    m_localBackupsLayout->addWidget(new Divider(m_localBackupsBox));
}

void SettingsPage::exportArchiveInteractive() {
    if (m_exportArchiveButton == nullptr) return;
    computeProfile();
    const TavernInstance* active = m_profile.active_instance();
    if (active == nullptr || m_profile.data_space_root.empty()) {
        ToastHost::show(this, QStringLiteral("尚未配置酒馆"),
                        QStringLiteral("请先配置并保存电脑端酒馆目录后再导出备份包。"),
                        ToastTone::kWarning);
        return;
    }

    QMessageBox box(this);
    box.setWindowTitle(QStringLiteral("选择导出内容"));
    box.setText(QStringLiteral("选择要打包进 .stsync.zip 的内容范围："));
    auto* fullBtn = box.addButton(QStringLiteral("完整备份（酒馆与附加目录）"), QMessageBox::AcceptRole);
    auto* dataBtn = box.addButton(QStringLiteral("仅用户资料（data）"), QMessageBox::ActionRole);
    box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
    box.exec();
    QString layoutChoice;
    if (box.clickedButton() == fullBtn) {
        layoutChoice = QStringLiteral("full");
    } else if (box.clickedButton() == dataBtn) {
        layoutChoice = QStringLiteral("data-only");
    } else {
        return;
    }

    const QString defaultName = suggested_archive_filename(QStringLiteral("backup"), layoutChoice, QString());
    const QString saveDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString outPath = QFileDialog::getSaveFileName(
        this, QStringLiteral("保存 ST-Sync 备份包"),
        QDir(saveDir).filePath(defaultName),
        QStringLiteral("ST-Sync 备份包 (*.stsync.zip);;ZIP 压缩包 (*.zip)"));
    if (outPath.isEmpty()) return;

    const Profile snapshot = m_profile;
    ArchiveExportOptions opts;
    opts.layout = layoutChoice;
    opts.kind = QStringLiteral("backup");
    opts.outputPath = outPath;

    m_exportArchiveButton->setEnabled(false);
    m_exportArchiveButton->setSpinning(true);
    auto* thread = QThread::create([this, snapshot, opts] {
        QString err;
        const bool ok = export_stsync_archive(snapshot, opts, &err);
        QMetaObject::invokeMethod(this, [this, ok, err, outPath = opts.outputPath] {
            if (m_exportArchiveButton != nullptr) {
                m_exportArchiveButton->setSpinning(false);
                m_exportArchiveButton->setEnabled(true);
                m_exportArchiveButton->flashFeedback(
                    ok ? Icon::kCheck : Icon::kAlert,
                    ok ? Button::FeedbackTone::kSuccess : Button::FeedbackTone::kDanger, 1800);
            }
            if (ok) {
                ToastHost::show(this, QStringLiteral("备份包已导出"),
                                QFileInfo(outPath).fileName(), ToastTone::kSuccess);
            } else {
                ToastHost::show(this, QStringLiteral("导出备份包失败"), err, ToastTone::kDanger);
            }
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

}  // namespace stsync::desktop
