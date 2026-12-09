#include "runtime/user_error.hpp"
#include "pages/tavern_page.hpp"

#include <QAbstractButton>
#include <QClipboard>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QPainter>
#include <QPaintEvent>
#include <QParallelAnimationGroup>
#include <QPropertyAnimation>
#include <QHideEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressBar>
#include <QRegularExpression>
#include <QShowEvent>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <array>
#include <optional>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "widgets/flow_layout.hpp"
#include "widgets/toast_host.hpp"
#include "runtime/service_probe.hpp"

namespace stsync::desktop {
namespace {

QString text_from_utf8(const std::string& text) {
    if (text.empty()) {
        return QString();
    }
    const QByteArray bytes(text.data(), static_cast<int>(text.size()));
    return QString::fromUtf8(bytes);
}

QWidget* infoRow(const QString& caption, QWidget* value, QWidget* parent) {
    const Theme& theme = Theme::instance();
    auto* row = new QWidget(parent);
    auto* layout = new QVBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(2.0));
    layout->addWidget(new Label(caption, TextRole::kCaption, row));
    value->setParent(row);
    layout->addWidget(value);
    return row;
}

Button* copyButton(QWidget* parent, const QString& tooltip, Label* source) {
    auto* button = new Button(QString(), parent);
    button->setVariant(Button::Variant::kGhost);
    button->setIcon(Icon::kCopy);
    button->setIconOnly(true);
    button->setCompact(true);
    button->setTooltipAndName(tooltip);
    QObject::connect(button, &QAbstractButton::clicked, button, [button, source] {
        QGuiApplication::clipboard()->setText(source->text());
        button->setIcon(Icon::kCheck);
        QTimer::singleShot(1200, button, [button] { button->setIcon(Icon::kCopy); });
        ToastHost::show(button, QStringLiteral("已复制"), source->text(), ToastTone::kSuccess);
    });
    return button;
}

StatusPill::Tone tone_for_state(InstanceState state) {
    switch (state) {
        case InstanceState::kRunning:
            return StatusPill::Tone::kSuccess;
        case InstanceState::kStarting:
        case InstanceState::kStopping:
        case InstanceState::kPreparing:
            return StatusPill::Tone::kInfo;
        case InstanceState::kFaulted:
        case InstanceState::kHostUnavailable:
            return StatusPill::Tone::kDanger;
        case InstanceState::kMaintenancePaused:
            return StatusPill::Tone::kWarning;
        case InstanceState::kStopped:
        case InstanceState::kUnconfigured:
            return StatusPill::Tone::kNeutral;
    }
    return StatusPill::Tone::kNeutral;
}

QString normalize_version_tag(QString raw) {
    raw = raw.trimmed();
    if (raw.startsWith(QLatin1Char('v')) || raw.startsWith(QLatin1Char('V'))) {
        raw.remove(0, 1);
    }
    return raw.trimmed();
}

std::optional<std::array<int, 3>> parse_semver_triplet(const QString& raw) {
    const QString cleaned = normalize_version_tag(raw);
    static const QRegularExpression kPattern(QStringLiteral(R"(^(\d+)\.(\d+)(?:\.(\d+))?)"));
    const QRegularExpressionMatch match = kPattern.match(cleaned);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    bool ok0 = false;
    bool ok1 = false;
    bool ok2 = true;
    const int major = match.captured(1).toInt(&ok0);
    const int minor = match.captured(2).toInt(&ok1);
    const int patch = match.captured(3).isEmpty() ? 0 : match.captured(3).toInt(&ok2);
    if (!ok0 || !ok1 || !ok2) {
        return std::nullopt;
    }
    return std::array<int, 3>{major, minor, patch};
}

bool is_remote_version_newer(const QString& current, const QString& remote) {
    const auto remoteVer = parse_semver_triplet(remote);
    if (!remoteVer.has_value()) {
        return false;
    }
    const auto currentVer = parse_semver_triplet(current);
    if (!currentVer.has_value()) {
        return false;
    }
    return *remoteVer > *currentVer;
}

QString read_package_json_version(const QString& instanceDir) {
    if (instanceDir.isEmpty()) {
        return {};
    }
    QFile file(QDir(instanceDir).filePath(QStringLiteral("package.json")));
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) {
        return {};
    }
    return normalize_version_tag(doc.object().value(QStringLiteral("version")).toString());
}

void apply_configured_proxy(QNetworkAccessManager* net) {
    if (net == nullptr) {
        return;
    }
    const QString rawProxy = AppSettings::instance().proxy().trimmed();
    if (rawProxy.isEmpty()) {
        net->setProxy(QNetworkProxy(QNetworkProxy::DefaultProxy));
        return;
    }
    const QUrl url = QUrl::fromUserInput(rawProxy);
    if (!url.isValid() || url.host().isEmpty() || url.port() <= 0) {
        net->setProxy(QNetworkProxy(QNetworkProxy::DefaultProxy));
        return;
    }
    const QString scheme = url.scheme().toLower();
    const QNetworkProxy::ProxyType type =
        (scheme == QStringLiteral("socks5") || scheme == QStringLiteral("socks5h"))
            ? QNetworkProxy::Socks5Proxy
            : QNetworkProxy::HttpProxy;
    QNetworkProxy proxy(type, url.host(), static_cast<quint16>(url.port()));
    if (!url.userName().isEmpty()) {
        proxy.setUser(url.userName());
        proxy.setPassword(url.password());
    }
    net->setProxy(proxy);
}

Icon icon_for_state(InstanceState state) {
    switch (state) {
        case InstanceState::kRunning:
            return Icon::kPlay;
        case InstanceState::kStarting:
            return Icon::kRefresh;
        case InstanceState::kStopping:
            return Icon::kClock;
        case InstanceState::kFaulted:
        case InstanceState::kHostUnavailable:
            return Icon::kAlert;
        case InstanceState::kMaintenancePaused:
            return Icon::kPause;
        case InstanceState::kPreparing:
            return Icon::kSync;
        case InstanceState::kStopped:
        case InstanceState::kUnconfigured:
            return Icon::kStop;
    }
    return Icon::kStop;
}

void fadeInControl(QWidget* widget) {
    if (widget == nullptr) return;
    if (Theme::instance().reduceMotion()) {
        widget->setGraphicsEffect(nullptr);
        widget->setVisible(true);
        return;
    }
    auto* effect = new QGraphicsOpacityEffect(widget);
    effect->setOpacity(0.0);
    widget->setGraphicsEffect(effect);
    widget->setVisible(true);
    auto* anim = new QPropertyAnimation(effect, "opacity", widget);
    anim->setDuration(220);
    anim->setStartValue(0.0);
    anim->setEndValue(1.0);
    anim->setEasingCurve(QEasingCurve::OutCubic);
    QObject::connect(anim, &QPropertyAnimation::finished, widget, [widget, effect] {
        if (widget->graphicsEffect() == effect) {
            widget->setGraphicsEffect(nullptr);
        }
    });
    anim->start(QAbstractAnimation::DeleteWhenStopped);
}

void animateVerticalReveal(QWidget* widget, bool show) {
    if (widget == nullptr) return;
    if (Theme::instance().reduceMotion()) {
        widget->setGraphicsEffect(nullptr);
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        widget->setVisible(show);
        return;
    }
    const int targetH = qMax(widget->sizeHint().height(), Theme::instance().scaled(44.0));
    auto* effect = new QGraphicsOpacityEffect(widget);
    effect->setOpacity(show ? 0.0 : 1.0);
    widget->setGraphicsEffect(effect);

    auto* group = new QParallelAnimationGroup(widget);
    auto* opAnim = new QPropertyAnimation(effect, "opacity", group);
    opAnim->setDuration(240);
    opAnim->setStartValue(show ? 0.0 : 1.0);
    opAnim->setEndValue(show ? 1.0 : 0.0);
    opAnim->setEasingCurve(QEasingCurve::OutCubic);

    auto* hAnim = new QPropertyAnimation(widget, "maximumHeight", group);
    hAnim->setDuration(240);
    if (show) {
        widget->setMaximumHeight(0);
        widget->setVisible(true);
        hAnim->setStartValue(0);
        hAnim->setEndValue(targetH);
    } else {
        const int curH = qMax(1, widget->height());
        widget->setMaximumHeight(curH);
        hAnim->setStartValue(curH);
        hAnim->setEndValue(0);
    }
    hAnim->setEasingCurve(QEasingCurve::OutCubic);

    group->addAnimation(opAnim);
    group->addAnimation(hAnim);
    QObject::connect(group, &QParallelAnimationGroup::finished, widget, [widget, effect, show] {
        if (widget->graphicsEffect() == effect) {
            widget->setGraphicsEffect(nullptr);
        }
        widget->setMaximumHeight(QWIDGETSIZE_MAX);
        widget->setVisible(show);
    });
    group->start(QAbstractAnimation::DeleteWhenStopped);
}

class InlineSourceCard final : public QAbstractButton {
public:
    InlineSourceCard(Icon icon, const QString& title, const QString& subtitle,
                     QWidget* parent = nullptr)
        : QAbstractButton(parent), m_icon(icon), m_subtitle(subtitle) {
        setText(title);
        setAccessibleName(title);
        setAccessibleDescription(subtitle);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        updateMetrics();
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            updateMetrics();
            update();
        });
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
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        const double radius = theme.scaled(14.0);
        const bool isDark = theme.isDark();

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
        const double badgeSize = theme.scaled(40.0);
        const QRectF badgeRect(r.left() + padX, r.center().y() - badgeSize / 2.0, badgeSize, badgeSize);
        QColor badgeBg = t.accent;
        badgeBg.setAlphaF(m_hovered ? (isDark ? 0.22f : 0.14f) : (isDark ? 0.14f : 0.08f));
        painter.setPen(Qt::NoPen);
        painter.setBrush(badgeBg);
        painter.drawRoundedRect(badgeRect, theme.scaled(10.0), theme.scaled(10.0));

        paintAnimatedIcon(painter, m_icon, badgeRect.center(), theme.scaled(20.0), t.accent,
                          m_hovered ? 1.0 : 0.0, isDown() ? 1.0 : 0.0, theme.reduceMotion(), 0.0);

        const double rightIconSize = theme.scaled(16.0);
        const QPointF rightCenter(r.right() - padX - rightIconSize / 2.0, r.center().y());
        paintAnimatedIcon(painter, Icon::kChevronRight, rightCenter, rightIconSize,
                          m_hovered ? t.accent : t.textSecondary,
                          m_hovered ? 1.0 : 0.0, 0.0, theme.reduceMotion(), 0.0);

        const double textLeft = badgeRect.right() + theme.scaled(14.0);
        const double textRight = rightCenter.x() - rightIconSize / 2.0 - theme.scaled(10.0);
        const double textW = std::max(0.0, textRight - textLeft);

        const QFont titleFont = theme.fontSection();
        const QFont subFont = theme.fontCaption();
        const QFontMetricsF titleFm(titleFont);
        const QFontMetricsF subFm(subFont);
        const double lineGap = theme.scaled(3.0);
        const double totalTextH = titleFm.height() + lineGap + subFm.height();
        const double textTop = r.center().y() - totalTextH / 2.0;

        painter.setFont(titleFont);
        painter.setPen(t.textPrimary);
        painter.drawText(QRectF(textLeft, textTop, textW, titleFm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         titleFm.elidedText(text(), Qt::ElideRight, textW));

        painter.setFont(subFont);
        painter.setPen(t.textSecondary);
        painter.drawText(QRectF(textLeft, textTop + titleFm.height() + lineGap, textW, subFm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         subFm.elidedText(m_subtitle, Qt::ElideRight, textW));
    }

private:
    void updateMetrics() {
        const Theme& theme = Theme::instance();
        const QFontMetricsF titleFm(theme.fontSection());
        const QFontMetricsF subFm(theme.fontCaption());
        const int h = std::max(theme.scaled(72.0),
                               static_cast<int>(titleFm.height() + subFm.height()) + theme.scaled(28.0));
        setFixedHeight(h);
        updateGeometry();
    }

    Icon m_icon;
    QString m_subtitle;
    bool m_hovered = false;
};

}  // namespace

TavernPage::TavernPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* body = new PageBody(this);
    body->setContentMaxWidth(760);
    outer->addWidget(body);
    QWidget* container = body->widget();
    QVBoxLayout* content = body->content();
    content->insertWidget(qMax(0, content->count() - 1),
                          new Label(QStringLiteral("主页"), TextRole::kTitle, container));

    // Keep lifecycle actions with their instance and live status.
    m_startButton = new Button(QStringLiteral("启动酒馆"), this);
    m_startButton->setVariant(Button::Variant::kPrimary);
    m_startButton->setIcon(Icon::kPlay);
    m_startButton->setTooltipAndName(QStringLiteral("启动本机酒馆"));
    connect(m_startButton, &QAbstractButton::clicked, this, [this]{startProcess(false);});
    m_managedStart=new Button(QStringLiteral("安全启动"),this);
    m_managedStart->setVariant(Button::Variant::kSecondary);
    m_managedStart->setTooltipAndName(QStringLiteral("使用受保护模式启动已停止的酒馆"));
    connect(m_managedStart,&QAbstractButton::clicked,this,[this]{startProcess(true);});

    m_stopButton = new Button(QStringLiteral("停止"), this);
    m_stopButton->setVariant(Button::Variant::kSecondary);
    m_stopButton->setIcon(Icon::kStop);
    connect(m_stopButton, &QAbstractButton::clicked, this, &TavernPage::stopProcess);

    m_openButton = new Button(QStringLiteral("打开酒馆"), this);
    m_openButton->setVariant(Button::Variant::kSecondary);
    m_openButton->setIcon(Icon::kExternal);
    connect(m_openButton, &QAbstractButton::clicked, this, [this] {
        if (!m_address.isEmpty()) {
            emit openServiceRequested(m_address);
        }
    });

    m_updateAvailableButton = new Button(QStringLiteral("更新酒馆"), this);
    m_updateAvailableButton->setVariant(Button::Variant::kSecondary);
    m_updateAvailableButton->setIcon(Icon::kRefresh);
    m_updateAvailableButton->setTooltipAndName(QStringLiteral("前往管理页更新本机酒馆"));
    m_updateAvailableButton->hide();
    connect(m_updateAvailableButton, &QAbstractButton::clicked, this, &TavernPage::updateRequested);

    m_net = new QNetworkAccessManager(this);

    auto* emptyHost = new QWidget(container);
    auto* emptyLayout = new QVBoxLayout(emptyHost);
    emptyLayout->setContentsMargins(0, theme.scaled(t.spaceSm), 0, 0);
    emptyLayout->setSpacing(theme.scaled(t.spaceMd));

    auto* emptyHeader = new QWidget(emptyHost);
    auto* emptyHeaderLayout = new QVBoxLayout(emptyHeader);
    emptyHeaderLayout->setContentsMargins(0, 0, 0, theme.scaled(t.spaceXs));
    emptyHeaderLayout->setSpacing(theme.scaled(4.0));
    emptyHeaderLayout->addWidget(new Label(QStringLiteral("配置本机酒馆"), TextRole::kTitle, emptyHeader));
    auto* emptySub = new Label(
        QStringLiteral("选择酒馆来源开始配置，完成后即可在此一键启动、打开与复制访问地址。"),
        TextRole::kSecondary, emptyHeader);
    emptySub->setWordWrap(true);
    emptyHeaderLayout->addWidget(emptySub);
    emptyLayout->addWidget(emptyHeader);

    struct SourceSpec {
        int branch;
        Icon icon;
        QString title;
        QString subtitle;
    };
    const QVector<SourceSpec> sources{
        {0, Icon::kFolder, QStringLiteral("已有文件夹"), QString()},
        {1, Icon::kDownload, QStringLiteral("在线下载"), QString()},
        {2, Icon::kPhone, QStringLiteral("从手机接收"), QString()},
        {3, Icon::kPackage, QStringLiteral("从备份包导入"), QString()},
    };
    for (const SourceSpec& spec : sources) {
        auto* card = new InlineSourceCard(spec.icon, spec.title, spec.subtitle, emptyHost);
        connect(card, &QAbstractButton::clicked, this, [this, branch = spec.branch] {
            emit setupBranchRequested(branch);
        });
        emptyLayout->addWidget(card);
    }
    emptyLayout->addStretch(1);
    m_empty = emptyHost;
    content->insertWidget(qMax(0, content->count() - 1), m_empty);

    m_details = new QWidget(container);
    auto* detailsLayout = new QVBoxLayout(m_details);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(theme.scaled(t.spaceLg));

    m_profilePill = new StatusPill(m_details);
    m_profilePill->hide();

    auto* processCard = new Card(m_details);
    processCard->setElevated(true);

    // Header row: Left title + version caption; Right status pill + update check.
    auto* processHeader = new QWidget(processCard);
    auto* processHeaderLayout = new QHBoxLayout(processHeader);
    processHeaderLayout->setContentsMargins(0, 0, 0, 0);
    processHeaderLayout->setSpacing(theme.scaled(t.spaceSm));

    auto* titleCol = new QVBoxLayout();
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(theme.scaled(2.0));
    titleCol->addWidget(new Label(QStringLiteral("本机酒馆"), TextRole::kTitle, processHeader));
    m_versionValue = new Label(QString(), TextRole::kCaption, processHeader);
    m_versionValue->setSelectable(true);
    titleCol->addWidget(m_versionValue);
    processHeaderLayout->addLayout(titleCol, 1);

    m_processPill = new StatusPill(processHeader);
    processHeaderLayout->addWidget(m_processPill, 0, Qt::AlignVCenter);
    m_updateAvailableButton->setParent(processHeader);
    m_updateAvailableButton->setCompact(true);
    processHeaderLayout->addWidget(m_updateAvailableButton, 0, Qt::AlignVCenter);
    m_checkUpdateButton = new Button(QStringLiteral("检查更新"), processHeader);
    m_checkUpdateButton->setVariant(Button::Variant::kGhost);
    m_checkUpdateButton->setIcon(Icon::kSync);
    m_checkUpdateButton->setCompact(true);
    m_checkUpdateButton->setTooltipAndName(QStringLiteral("检查酒馆更新"));
    connect(m_checkUpdateButton, &QAbstractButton::clicked, this, [this] { checkForUpdate(true); });
    processHeaderLayout->addWidget(m_checkUpdateButton, 0, Qt::AlignVCenter);
    processCard->body()->addWidget(processHeader);

    m_servicePill = new StatusPill(processCard);
    m_servicePill->hide();
    m_processDetail = new Label(QString(), TextRole::kSecondary, processCard);
    m_processDetail->setWordWrap(true);
    m_processDetail->setSelectable(true);
    m_processDetail->hide();
    processCard->body()->addWidget(m_processDetail);

    m_identityDetail = new Label(QString(), TextRole::kCaption, processCard);
    m_identityDetail->setWordWrap(true);
    m_identityDetail->setSelectable(true);
    m_identityDetail->hide();
    processCard->body()->addWidget(m_identityDetail);

    // Full-width primary action bar (Proposal 3): single wide Start button when stopped;
    // wide Open Tavern + right-side Stop button when running.
    auto* processActions = new QWidget(processCard);
    auto* processLayout = new QHBoxLayout(processActions);
    processLayout->setContentsMargins(0, theme.scaled(4.0), 0, 0);
    processLayout->setSpacing(theme.scaled(10.0));
    m_startButton->setParent(processActions);
    m_openButton->setParent(processActions);
    m_stopButton->setParent(processActions);
    m_startButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_openButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_stopButton->setMinimumWidth(theme.scaled(96.0));
    processLayout->addWidget(m_startButton, 1);
    processLayout->addWidget(m_openButton, 1);
    processLayout->addWidget(m_stopButton, 0);
#ifdef STSYNC_ISOLATED_CONTINUITY_CANDIDATE
    if (qEnvironmentVariable("STSYNC_UI_PREVIEW") == QStringLiteral("1")) {
        processLayout->addWidget(m_managedStart, 0);
    } else {
        m_managedStart->hide();
    }
#else
    m_managedStart->hide();
#endif
    processCard->body()->addWidget(processActions);

    m_activityProgress = new QProgressBar(processCard);
    m_activityProgress->setRange(0, 0);
    m_activityProgress->setFixedHeight(4);
    m_activityProgress->setTextVisible(false);
    m_activityProgress->hide();
    processCard->body()->addWidget(m_activityProgress);

    // Smooth vertical address drawer shown only while SillyTavern is running.
    m_addressValue = new Label(QString(), TextRole::kMono, processCard);
    m_addressValue->setSelectable(true);
    auto* addressRow = new QWidget(processCard);
    addressRow->setObjectName(QStringLiteral("tavernAddressDrawer"));
    m_addressRow = addressRow;
    auto* addressLayout = new QHBoxLayout(addressRow);
    addressLayout->setContentsMargins(theme.scaled(14.0), theme.scaled(8.0),
                                      theme.scaled(10.0), theme.scaled(8.0));
    addressLayout->setSpacing(theme.scaled(t.spaceSm));
    addressLayout->addWidget(m_addressValue, 1);
    m_addressCopyButton = copyButton(addressRow, QStringLiteral("复制服务地址"), m_addressValue);
    addressLayout->addWidget(m_addressCopyButton, 0, Qt::AlignVCenter);
    auto styleAddressDrawer = [addressRow, this] {
        const auto& tk = Theme::instance().tokens();
        addressRow->setStyleSheet(
            QStringLiteral("QWidget#tavernAddressDrawer { background: %1; border-radius: 10px; }")
                .arg(tk.accentSoft.name(QColor::HexArgb)));
        m_addressValue->setStyleSheet(
            QStringLiteral("QLabel { color: %1; font-weight: 600; background: transparent; }")
                .arg(tk.accent.name(QColor::HexArgb)));
    };
    styleAddressDrawer();
    connect(&Theme::instance(), &Theme::changed, this, styleAddressDrawer);
    addressRow->hide();
    processCard->body()->addWidget(addressRow);

    m_pathValue = new Label(QString(), TextRole::kPath, m_details);
    m_pathValue->setSelectable(true);
    m_pathValue->setWordWrap(true);
    detailsLayout->addWidget(processCard);

    // Keep the single-line instance directory flat below the hero card instead of wrapping it in a stray box.
    auto* pathRow = new QWidget(m_details);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(theme.scaled(4.0), 0, theme.scaled(4.0), 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(infoRow(QStringLiteral("实例目录"), m_pathValue, pathRow), 1);
    pathLayout->addWidget(copyButton(pathRow, QStringLiteral("复制实例目录"), m_pathValue));
    detailsLayout->addWidget(pathRow);

    m_errorLabel = new Label(QString(), TextRole::kDanger, m_details);
    m_errorLabel->setWordWrap(true);
    m_errorLabel->setSelectable(true);
    m_errorLabel->hide();
    detailsLayout->addWidget(m_errorLabel);
    m_userError = new Label({}, TextRole::kDanger, m_details);
    m_userError->setWordWrap(true);
    m_userError->hide();
    detailsLayout->addWidget(m_userError);
    detailsLayout->addStretch(1);

    content->insertWidget(qMax(0, content->count() - 1), m_details);

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this, &TavernPage::refresh);
    connect(&Theme::instance(), &Theme::changed, this, [this] { updateGeometry(); });
    m_statusPoll = new QTimer(this);
    m_statusPoll->setInterval(1000);
    m_statusPoll->setSingleShot(true);
    connect(m_statusPoll, &QTimer::timeout, this, [this] {
        if (m_runner != nullptr && !m_runner->busy() && !m_runner->maintenance()) {
            const auto status = m_runner->status();
            // A stopped instance has no service to poll. Page activation and
            // each start still perform fresh probes, including port ownership.
            if (status.state == InstanceState::kStopped && !status.process_live)
                return;
            m_runner->request_refresh();
        }
    });
    refresh();
}

void TavernPage::setProfile(const Profile& profile) {
    m_profile = profile;
    refresh();
    if (isVisible() && m_profile.active_instance() != nullptr && !m_autoCheckedOnce) {
        m_autoCheckedOnce = true;
        checkForUpdate(false);
    }
}

void TavernPage::activate() {
    if (m_runner != nullptr) {
        m_runner->request_refresh();
    }
    refresh();
    if (m_profile.active_instance() != nullptr && !m_autoCheckedOnce) {
        m_autoCheckedOnce = true;
        checkForUpdate(false);
    }
}

void TavernPage::updateVersionActionVisibility() {
    if (m_updateAvailableButton == nullptr) {
        return;
    }
    const bool configured = m_profile.active_instance() != nullptr;
    const bool hasNewer = configured && !m_latestVersion.isEmpty() &&
                          is_remote_version_newer(m_currentVersion, m_latestVersion);
    if (hasNewer) {
        m_updateAvailableButton->setText(QStringLiteral("更新到 v%1").arg(m_latestVersion));
        m_updateAvailableButton->setTooltipAndName(
            QStringLiteral("检测到酒馆新版本 v%1，点击前往管理页更新").arg(m_latestVersion));
    }
    m_updateAvailableButton->setVisible(hasNewer);
}

void TavernPage::checkForUpdate(bool userInitiated) {
    if (m_profile.active_instance() == nullptr || m_net == nullptr) {
        return;
    }
    if (qEnvironmentVariableIsSet("STSYNC_DISABLE_NETWORK")) {
        return;
    }
    if (m_checkingUpdate) {
        return;
    }
    m_checkingUpdate = true;
    if (m_checkUpdateButton != nullptr) {
        m_checkUpdateButton->setEnabled(false);
        m_checkUpdateButton->setSpinning(true);
        m_checkUpdateButton->setToolTip(QStringLiteral("正在检查更新…"));
    }

    apply_configured_proxy(m_net);
    QNetworkRequest request(QUrl(QStringLiteral("https://api.github.com/repos/SillyTavern/SillyTavern/releases/latest")));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("ST-Sync-Desktop"));
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(8000);

    QNetworkReply* reply = m_net->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, userInitiated] {
        m_checkingUpdate = false;
        if (m_checkUpdateButton != nullptr) {
            m_checkUpdateButton->setSpinning(false);
            m_checkUpdateButton->setEnabled(m_profile.active_instance() != nullptr);
            m_checkUpdateButton->setToolTip(QStringLiteral("检查酒馆更新"));
        }
        const auto error = reply->error();
        const QByteArray payload = reply->readAll();
        reply->deleteLater();

        if (error != QNetworkReply::NoError) {
            if (userInitiated) {
                if (m_checkUpdateButton != nullptr) {
                    m_checkUpdateButton->flashFeedback(Icon::kAlert, Button::FeedbackTone::kWarning, 1600);
                }
                ToastHost::show(this, QStringLiteral("检查更新失败"),
                                QStringLiteral("无法连接 GitHub，请检查网络或代理设置后重试。"),
                                ToastTone::kWarning);
            }
            return;
        }

        const QJsonDocument doc = QJsonDocument::fromJson(payload);
        const QString tagName = doc.isObject()
                                    ? normalize_version_tag(doc.object().value(QStringLiteral("tag_name")).toString())
                                    : QString();
        if (tagName.isEmpty()) {
            if (userInitiated) {
                if (m_checkUpdateButton != nullptr) {
                    m_checkUpdateButton->flashFeedback(Icon::kAlert, Button::FeedbackTone::kWarning, 1600);
                }
                ToastHost::show(this, QStringLiteral("检查更新失败"),
                                QStringLiteral("未获取到有效的版本信息。"),
                                ToastTone::kWarning);
            }
            return;
        }

        m_latestVersion = tagName;
        updateVersionActionVisibility();

        if (is_remote_version_newer(m_currentVersion, m_latestVersion)) {
            if (userInitiated) {
                if (m_checkUpdateButton != nullptr) {
                    m_checkUpdateButton->flashFeedback(Icon::kCheck, Button::FeedbackTone::kSuccess, 1400);
                }
                ToastHost::show(this, QStringLiteral("发现新版本 v%1").arg(m_latestVersion),
                                QStringLiteral("点击「更新到 v%1」即可前往管理页原地更新。").arg(m_latestVersion),
                                ToastTone::kInfo);
            }
        } else if (userInitiated) {
            if (m_checkUpdateButton != nullptr) {
                m_checkUpdateButton->flashFeedback(Icon::kCheck, Button::FeedbackTone::kSuccess, 1400);
            }
            const QString currentLabel = m_currentVersion.isEmpty()
                                             ? QStringLiteral("最新正式版 v%1").arg(m_latestVersion)
                                             : QStringLiteral("当前 v%1 已是最新版本").arg(m_currentVersion);
            ToastHost::show(this, QStringLiteral("已是最新版本"), currentLabel, ToastTone::kSuccess);
        }
    });
}

void TavernPage::showEvent(QShowEvent* event) {
    Page::showEvent(event);
    if (m_statusPoll != nullptr) {
        m_statusPoll->start();
    }
}

void TavernPage::hideEvent(QHideEvent* event) {
    if (m_statusPoll != nullptr) {
        m_statusPoll->stop();
    }
    Page::hideEvent(event);
}

void TavernPage::setRunner(TavernRunner* runner) {
    if (m_runner == runner) {
        return;
    }
    if (m_runner != nullptr) {
        disconnect(m_runner, nullptr, this, nullptr);
    }
    m_runner = runner;
    if (m_runner != nullptr) {
        connect(m_runner, &TavernRunner::state_changed, this,
                [this](const TavernStatus& status) { applyStatus(status); });
        connect(m_runner, &TavernRunner::attention_required, this,
                [this](const QString& detail) { showError(detail); });
        connect(m_runner, &TavernRunner::maintenance_changed, this, [this](bool active) {
            applyStatus(m_runner->status());
            if (active) m_statusPoll->stop();
            else if (isVisible()) m_statusPoll->start();
        });
        connect(m_runner, &TavernRunner::operation_finished, this,
                [this](const QString&, const QString&) {
                    // Leave an idle interval after a slow probe so lifecycle
                    // actions are available before the next status refresh.
                    if (isVisible()) m_statusPoll->start();
                });
    }
    refresh();
}

QString TavernPage::pageSubtitle() const {
    // Live status belongs to the instance card. The navigation toolbar reads
    // its subtitle only on page selection, so it must not cache runtime facts.
    return {};
}

QVector<QWidget*> TavernPage::secondaryActions() {
    return {};
}

void TavernPage::showError(const QString& message) {
    m_lastError = message;
    if (m_errorLabel != nullptr) {
        m_errorLabel->setText(user_error_diagnostic(message));
        m_errorLabel->hide();
        const QString logged = logged_user_error(message);
        m_userError->setText(logged);
        m_userError->hide();
        if (!message.isEmpty()) {
            const auto classified = classify_user_error(message);
            const QString detail = (classified.code == QStringLiteral("ST-E9000"))
                                       ? message.trimmed()
                                       : classified.summary;
            ToastHost::show(this, QStringLiteral("酒馆操作失败"), detail, ToastTone::kDanger);
        }
    }
}

void TavernPage::startProcess(bool managed) {
    m_lastError.clear();
    if (m_errorLabel != nullptr) {
        m_errorLabel->setText(QString());
        m_userError->clear();
    }
    if (m_runner == nullptr) {
        showError(QStringLiteral("服务尚未就绪，请重启应用后再试。"));
        return;
    }
    if(managed && !m_prepareLaunch) {showError(QStringLiteral("当前不支持此启动方式。"));return;}
    if(m_prepareLaunch) {
        const auto problem=m_prepareLaunch(managed);
        if(!problem.isEmpty()){showError(problem);return;}
    }
    const QString error = m_runner->request_start(false) ? QString() : QStringLiteral("酒馆正在处理中，请稍候。");
    if (!error.isEmpty()) {
        showError(error);
    }
    m_startPending = m_runner->start_pending();
    refresh();
}

void TavernPage::stopProcess() {
    m_lastError.clear();
    if (m_errorLabel != nullptr) {
        m_errorLabel->setText(QString());
        m_userError->clear();
    }
    if (m_runner == nullptr) {
        showError(QStringLiteral("服务尚未就绪，请重启应用后再试。"));
        return;
    }
    // A manual stop advances the intent version inside the runner; the runner
    // re-checks the recorded process identity before it ends anything.
    const QString error = m_runner->request_stop(true) ? QString() : QStringLiteral("停止请求未能开始。");
    if (!error.isEmpty()) {
        showError(error);
    }
    m_stopPending = m_runner->stop_pending();
    refresh();
}

void TavernPage::applyStatus(const TavernStatus& status) {
    m_state = status.state;
    m_serviceReachable = status.service_reachable;
    m_processDetailText = text_from_utf8(status.detail);
    m_startPending = m_runner != nullptr && m_runner->start_pending();
    m_stopPending = m_runner != nullptr && m_runner->stop_pending();
    refresh();
}

void TavernPage::setOnboardingReady(bool ready) {
    m_onboardingReady = ready;
    m_startButton->setVariant(ready ? Button::Variant::kPrimary : Button::Variant::kSecondary);
    refresh();
}

void TavernPage::refresh() {
    const TavernInstance* instance = m_profile.active_instance();
    const bool configured = instance != nullptr;

    m_empty->setVisible(!m_onboardingReady || !configured);
    m_details->setVisible(configured);
    // A status probe briefly owns the runner every second. An already-live
    // instance cannot be started again, even between probes: keep this action
    // disabled instead of flashing between enabled and disabled colors.
    const bool processLive = m_runner && m_runner->status().process_live;
    const bool startingNow = m_startPending || m_state == InstanceState::kStarting || m_state == InstanceState::kPreparing;
    const bool stoppingNow = m_stopPending || m_state == InstanceState::kStopping;
    m_startButton->setText(startingNow ? QStringLiteral("正在启动…") : QStringLiteral("启动酒馆"));
    m_startButton->setSpinning(startingNow);
    m_stopButton->setText(stoppingNow ? QStringLiteral("正在停止…") : QStringLiteral("停止"));
    m_stopButton->setSpinning(stoppingNow);
    m_startButton->setEnabled(configured && !processLive && !startingNow && !stoppingNow &&
        !(m_runner && (m_runner->lifecycle_busy() || m_runner->maintenance())));
    m_managedStart->setEnabled(configured && m_prepareLaunch && m_runner &&
        !m_runner->lifecycle_busy() && !m_runner->maintenance() && !processLive && !startingNow && !stoppingNow);
    m_startButton->setToolTip(processLive ? QStringLiteral("酒馆已运行，无需重复启动")
                                         : configured ? QStringLiteral("启动本机酒馆")
                                         : QStringLiteral("请先在首次设置中添加酒馆目录"));
    m_stopButton->setEnabled(configured && !stoppingNow);
    m_openButton->setEnabled(configured && !m_address.isEmpty() && !stoppingNow);
    if (m_activityProgress != nullptr) {
        m_activityProgress->setVisible(configured && (startingNow || stoppingNow));
    }

    if (!configured) {
        m_startButton->setVisible(true);
        m_openButton->setVisible(false);
        m_stopButton->setVisible(false);
        if (m_addressRow != nullptr) m_addressRow->setVisible(false);
        m_profilePill->setStatus(Icon::kFolder, QStringLiteral("未配置"), StatusPill::Tone::kNeutral);
        m_processPill->setStatus(Icon::kStop, QStringLiteral("未运行"), StatusPill::Tone::kNeutral);
        m_servicePill->setStatus(Icon::kInfo, QStringLiteral("未检测"),
                                 StatusPill::Tone::kNeutral);
        m_instanceDirectory.clear();
        m_currentVersion.clear();
        m_address.clear();
        m_processDetailText.clear();
        if (m_checkUpdateButton != nullptr) {
            m_checkUpdateButton->setEnabled(false);
        }
        updateVersionActionVisibility();
        return;
    }

    m_profilePill->setStatus(
        Icon::kFolder,
        instance->branch.empty() ? QStringLiteral("已配置") : text_from_utf8(instance->branch),
        StatusPill::Tone::kInfo);

    // The instance directory is the material space root plus the stored relative
    // path; the version identity is the manifest version and the checkout commit.
    QString directory = QDir::toNativeSeparators(text_from_utf8(
        resolve_relative(m_profile.data_space_root, instance->relative_path)));
    if (m_runner != nullptr && m_runner->spec().has_value() &&
        !m_runner->spec()->instance_directory.empty()) {
        directory = QDir::toNativeSeparators(
            text_from_utf8(path_to_utf8(m_runner->spec()->instance_directory)));
    }
    const bool directoryChanged = m_instanceDirectory != directory;
    m_instanceDirectory = directory;
    m_pathValue->setText(directory);

    const QString diskVersion = read_package_json_version(directory);
    const QString profileVersion = normalize_version_tag(text_from_utf8(instance->version_hint));
    m_currentVersion = !diskVersion.isEmpty() ? diskVersion : profileVersion;

    QString version = m_currentVersion.isEmpty() ? QStringLiteral("未记录版本") : m_currentVersion;
    if (!instance->commit.empty()) {
        version += QStringLiteral(" · 提交 %1").arg(text_from_utf8(instance->commit));
    } else {
        version += QStringLiteral(" · 未记录提交");
    }
    if (!instance->data_relative_path.empty()) {
        version += QStringLiteral(" · 资料根 %1").arg(text_from_utf8(instance->data_relative_path));
    }
    m_versionDetails = version;
    m_versionValue->setText(m_currentVersion.isEmpty()
                                ? QStringLiteral("未记录版本")
                                : QStringLiteral("版本 %1").arg(m_currentVersion));
    if (m_checkUpdateButton != nullptr) {
        m_checkUpdateButton->setEnabled(!m_checkingUpdate);
    }
    if (directoryChanged) {
        m_autoCheckedOnce = false;
    }
    updateVersionActionVisibility();

    std::uint16_t port = 8000;
    if (m_runner != nullptr && m_runner->spec().has_value()) {
        port = m_runner->spec()->port;
    }
    m_address = text_from_utf8(local_service_url(port));
    m_addressValue->setText(m_address);

    TavernStatus status;
    bool has_status = false;
    if (m_runner != nullptr) {
        status = m_runner->status();
        has_status = true;
        m_state = status.state;
        m_serviceReachable = status.service_reachable;
        if (!status.detail.empty()) {
            m_processDetailText = text_from_utf8(status.detail);
        }
        m_startPending = m_runner->start_pending();
        m_stopPending = m_runner->stop_pending();
    }

    const bool tavernRunning = (m_state == InstanceState::kRunning || m_serviceReachable) && !stoppingNow;
    const bool addressActive = tavernRunning && !m_address.isEmpty();
    const bool runningChanged = m_lastRunningVisual.has_value() && (*m_lastRunningVisual != tavernRunning);
    const bool addressChanged = m_lastAddressVisual.has_value() && (*m_lastAddressVisual != addressActive);
    m_lastRunningVisual = tavernRunning;
    m_lastAddressVisual = addressActive;

    // State-driven action bar with smooth fade transitions when state changes.
    const bool showStart = !tavernRunning && !stoppingNow;
    const bool showStop = tavernRunning || stoppingNow || (processLive && !startingNow);
    m_openButton->setVariant(tavernRunning ? Button::Variant::kPrimary : Button::Variant::kSecondary);
    m_openButton->setEnabled(addressActive);
    m_openButton->setToolTip(addressActive ? QStringLiteral("在浏览器中打开酒馆")
                                           : QStringLiteral("酒馆未启动"));
    if (runningChanged) {
        if (showStart) {
            fadeInControl(m_startButton);
        } else {
            m_startButton->setVisible(false);
        }
        if (tavernRunning) {
            fadeInControl(m_openButton);
        } else {
            m_openButton->setVisible(false);
        }
        if (showStop && !m_stopButton->isVisible()) {
            fadeInControl(m_stopButton);
        } else {
            m_stopButton->setVisible(showStop);
        }
    } else {
        m_startButton->setVisible(showStart);
        m_openButton->setVisible(tavernRunning);
        m_stopButton->setVisible(showStop);
    }

    if (m_addressRow != nullptr) {
        if (addressChanged) {
            animateVerticalReveal(m_addressRow, addressActive);
        } else {
            m_addressRow->setVisible(addressActive);
        }
    }
    m_addressValue->setEnabled(addressActive);
    m_addressValue->setToolTip(addressActive ? QString() : QStringLiteral("酒馆未启动，启动后可访问"));
    if (m_addressCopyButton != nullptr) {
        m_addressCopyButton->setEnabled(addressActive);
        m_addressCopyButton->setToolTip(addressActive ? QStringLiteral("复制服务地址")
                                                      : QStringLiteral("酒馆未启动"));
    }

    m_processPill->setStatus(icon_for_state(m_state), instance_state_label(m_state),
                             tone_for_state(m_state));
    m_processPill->setVisible(m_state != InstanceState::kStopped &&
                              m_state != InstanceState::kUnconfigured);
    if (m_serviceReachable) {
        m_servicePill->setStatus(Icon::kCheck, QStringLiteral("服务可用"),
                                 StatusPill::Tone::kSuccess);
    } else if (has_status && status.process_live) {
        m_servicePill->setStatus(Icon::kRefresh, QStringLiteral("服务未就绪"),
                                 StatusPill::Tone::kWarning);
    } else {
        m_servicePill->setStatus(Icon::kInfo, QStringLiteral("未检测"),
                                 StatusPill::Tone::kNeutral);
    }

    QStringList processLines;
    if (!m_processDetailText.isEmpty()) {
        processLines.append(m_processDetailText);
    } else {
        processLines.append(QStringLiteral("尚未读取进程状态。"));
    }
    if (has_status) {
        processLines.append(QStringLiteral("进程存活：%1 · 身份匹配：%2")
                                .arg(status.process_live ? QStringLiteral("是") : QStringLiteral("否"),
                                     status.process_managed ? QStringLiteral("是")
                                                            : QStringLiteral("否")));
    }
    m_processDetail->setText(processLines.join(QLatin1Char('\n')));

    QStringList identity;
    identity.append(m_versionDetails);
    if (has_status) {
        identity.append(QStringLiteral("PID %1 · 启动代次 %2 · 意图版本 %3")
                            .arg(status.pid)
                            .arg(status.generation)
                            .arg(status.intent_version));
    }
    if (m_startPending) {
        identity.append(QStringLiteral("启动请求处理中…"));
    }
    if (m_stopPending) {
        identity.append(QStringLiteral("停止请求处理中…"));
    }
    if (m_runner == nullptr) {
        identity.append(QStringLiteral("运行层尚未接入：这里只展示档案信息。"));
    }
    m_identityDetail->setText(identity.join(QStringLiteral(" · ")));
}

}  // namespace stsync::desktop
