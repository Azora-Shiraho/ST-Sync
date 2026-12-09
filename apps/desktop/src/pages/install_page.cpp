#include "pages/install_page.hpp"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QDateTime>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStringList>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>

#include <filesystem>
#include <optional>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/archive_package.hpp"
#include "runtime/component_prepare.hpp"
#include "engine/git_mirror_policy.hpp"
#include "engine/install_plan.hpp"
#include "engine/toolchain.hpp"
#include "runtime/app_state_paths.hpp"
#include "runtime/install_controller.hpp"
#include "runtime/task_controller.hpp"
#include "runtime/tavern_runner.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/utf8.hpp"
#include "widgets/flow_layout.hpp"
#include "widgets/modal_sheet.hpp"
#include "app/spring.hpp"
#include "widgets/toast_host.hpp"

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

QString stage_title(InstallStage stage) {
    switch (stage) {
        case InstallStage::kDetectDirectory:
            return QStringLiteral("检测目录与权限");
        case InstallStage::kCheckTools:
            return QStringLiteral("准备运行组件");
        case InstallStage::kFetchLauncher:
            return QStringLiteral("更新 ST-Launcher");
        case InstallStage::kFetchSource:
            return QStringLiteral("获取程序源码");
        case InstallStage::kCheckoutVersion:
            return QStringLiteral("对齐版本");
        case InstallStage::kPrepareDependencies:
            return QStringLiteral("安装依赖");
        case InstallStage::kValidate:
            return QStringLiteral("校验与记录");
        case InstallStage::kRecordProfile:
            return QStringLiteral("保存配置");
    }
    return QStringLiteral("未知阶段");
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

QString read_disk_version(const QString& instanceDir) {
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
    return doc.object().value(QStringLiteral("version")).toString().trimmed();
}

QString current_network_summary() {
    const AppSettings& s = AppSettings::instance();
    QStringList parts;
    const QString src = s.downloadSource();
    if (src == QLatin1String("mirror")) {
        parts.append(QStringLiteral("Gitee 镜像"));
    } else if (src == QLatin1String("custom") && !s.gitMirror().trimmed().isEmpty()) {
        parts.append(QStringLiteral("自定义源"));
    } else {
        parts.append(QStringLiteral("GitHub 官方源"));
    }
    if (!s.proxy().trimmed().isEmpty()) {
        parts.append(QStringLiteral("代理 %1").arg(s.proxy().trimmed()));
    }
    return parts.join(QStringLiteral("，"));
}

void apply_global_network_settings(InstallRequest* request, bool allowBuiltinMirror) {
    if (request == nullptr) {
        return;
    }
    const AppSettings& s = AppSettings::instance();
    request->proxy = utf8_from_text(s.proxy().trimmed());
    const QString npmReg = s.npmRegistry().trimmed();
    if (!npmReg.isEmpty()) {
        request->npm_registry = utf8_from_text(npmReg);
    }
    const QString src = s.downloadSource();
    if (src == QLatin1String("mirror") && allowBuiltinMirror) {
        request->mirror_url = std::string(kBuiltinGitMirror);
    } else if (src == QLatin1String("custom") && !s.gitMirror().trimmed().isEmpty()) {
        request->repository_url = utf8_from_text(s.gitMirror().trimmed());
    }
}

struct ActiveInstanceInfo {
    bool valid{false};
    bool isLauncherManaged{false};
    QString instanceDir;
    QString launcherDir;
    QString dataSpaceRoot;
    QString version;
    QString branch;
};

ActiveInstanceInfo inspect_active_instance(const Profile& profile) {
    ActiveInstanceInfo info;
    const TavernInstance* active = profile.active_instance();
    if (active == nullptr || profile.data_space_root.empty()) {
        return info;
    }
    const QString dataRoot = QDir::toNativeSeparators(text_from_utf8(profile.data_space_root));
    const QString instDir = QDir::toNativeSeparators(
        text_from_utf8(resolve_relative(profile.data_space_root, active->relative_path)));
    info.valid = !instDir.isEmpty();
    info.instanceDir = instDir;
    info.dataSpaceRoot = dataRoot;
    info.branch = active->branch.empty() ? QStringLiteral("release") : text_from_utf8(active->branch);

    const QString diskVer = read_disk_version(instDir);
    info.version = !diskVer.isEmpty() ? diskVer
                   : (!active->version_hint.empty() ? text_from_utf8(active->version_hint)
                                                    : QStringLiteral("未记录版本"));

    // Respect stored launcher_relative_path, and also probe live on disk so
    // profiles taken over before ST-Launcher detection still classify accurately.
    if (!active->launcher_relative_path.empty()) {
        info.isLauncherManaged = true;
        info.launcherDir = QDir::toNativeSeparators(
            text_from_utf8(resolve_relative(profile.data_space_root, active->launcher_relative_path)));
    } else if (!instDir.isEmpty()) {
        const TavernDetection probed = detect_tavern_directory(path_from_utf8(utf8_from_text(instDir)));
        if (probed.valid && probed.is_launcher_managed) {
            info.isLauncherManaged = true;
            info.launcherDir = QDir::toNativeSeparators(
                text_from_utf8(path_to_utf8(probed.launcher_directory)));
        }
    }
    return info;
}

QWidget* configSettingRow(const QString& title, const QString& caption, QWidget* control, QWidget* parent) {
    const Theme& theme = Theme::instance();
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, theme.scaled(2.0), 0, theme.scaled(2.0));
    layout->setSpacing(theme.scaled(theme.tokens().spaceMd));

    auto* left = new QVBoxLayout();
    left->setContentsMargins(0, 0, 0, 0);
    left->setSpacing(theme.scaled(2.0));
    left->addWidget(new Label(title, TextRole::kBody, row));
    if (!caption.isEmpty()) {
        auto* cap = new Label(caption, TextRole::kCaption, row);
        cap->setWordWrap(true);
        left->addWidget(cap);
    }
    layout->addLayout(left, 1);
    control->setParent(row);
    layout->addWidget(control, 0, Qt::AlignVCenter);
    return row;
}

class ManageEntryRow final : public QAbstractButton {
public:
    ManageEntryRow(Icon icon, const QString& title, const QString& caption, QWidget* parent = nullptr)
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

    void setInline(bool inlineRow) {
        m_inline = inlineRow;
        updateMetrics();
        update();
    }

    void setTrailingText(const QString& text) {
        if (m_trailingText == text) return;
        m_trailingText = text;
        update();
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

        const QRectF r = m_inline ? QRectF(rect()).adjusted(0.0, 2.0, 0.0, -2.0)
                                  : QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        const double radius = theme.scaled(m_inline ? 10.0 : 12.0);
        const bool isDark = theme.isDark();
        const double hoverVal = theme.reduceMotion() ? (m_hovered ? 1.0 : 0.0) : m_hoverSpring->value();
        const double pressVal = theme.reduceMotion() ? (isDown() ? 1.0 : 0.0) : m_pressSpring->value();

        if (!m_inline) {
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
        } else if (isDown() || m_hovered || hasFocus()) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(isDown() ? t.pressed : t.hover);
            painter.drawRoundedRect(r, radius, radius);
        }

        const double padX = theme.scaled(m_inline ? 8.0 : 16.0);
        const double badgeSize = theme.scaled(m_inline ? 34.0 : 36.0);
        const QRectF badgeRect(r.left() + padX, r.center().y() - badgeSize / 2.0, badgeSize, badgeSize);
        QColor badgeBg = t.accent;
        const double clampedHover = std::clamp(hoverVal, 0.0, 1.0);
        const float baseAlpha = isDark ? 0.14f : 0.08f;
        const float hoverAlpha = isDark ? 0.22f : 0.14f;
        badgeBg.setAlphaF(static_cast<float>(baseAlpha + (hoverAlpha - baseAlpha) * clampedHover));
        painter.setPen(Qt::NoPen);
        painter.setBrush(badgeBg);
        painter.drawRoundedRect(badgeRect, theme.scaled(9.0), theme.scaled(9.0));

        paintAnimatedIcon(painter, m_icon, badgeRect.center(), theme.scaled(17.0), t.accent,
                          hoverVal, pressVal, theme.reduceMotion(), 0.0);

        const double rightIconSize = theme.scaled(15.0);
        const QPointF rightCenter(r.right() - padX - rightIconSize / 2.0, r.center().y());
        paintAnimatedIcon(painter, Icon::kChevronRight, rightCenter, rightIconSize,
                          m_hovered ? t.accent : t.textSecondary,
                          hoverVal, 0.0, theme.reduceMotion(), 0.0);

        double textRight = rightCenter.x() - rightIconSize / 2.0 - theme.scaled(10.0);
        if (!m_trailingText.isEmpty()) {
            const QFont trailFont = theme.fontCaption();
            const QFontMetricsF trailFm(trailFont);
            const double trailW = std::min(static_cast<double>(theme.scaled(180.0)),
                                           trailFm.horizontalAdvance(m_trailingText) + 4.0);
            const QRectF trailRect(textRight - trailW, r.top(), trailW, r.height());
            painter.setFont(trailFont);
            painter.setPen(t.textSecondary);
            painter.drawText(trailRect, Qt::AlignRight | Qt::AlignVCenter,
                             trailFm.elidedText(m_trailingText, Qt::ElideRight, trailW));
            textRight = trailRect.left() - theme.scaled(12.0);
        }

        const double textLeft = badgeRect.right() + theme.scaled(14.0);
        const double textW = std::max(0.0, textRight - textLeft);

        QFont titleFont = theme.fontBody();
        titleFont.setWeight(m_inline ? QFont::Medium : QFont::DemiBold);
        const QFont subFont = theme.fontCaption();
        const QFontMetricsF titleFm(titleFont);
        const QFontMetricsF subFm(subFont);
        const double lineGap = theme.scaled(2.0);
        const double totalH = titleFm.height() + (m_caption.isEmpty() ? 0.0 : (lineGap + subFm.height()));
        const double textTop = r.center().y() - totalH / 2.0;

        painter.setFont(titleFont);
        painter.setPen(isEnabled() ? t.textPrimary : t.textDisabled);
        painter.drawText(QRectF(textLeft, textTop, textW, titleFm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         titleFm.elidedText(text(), Qt::ElideRight, textW));

        if (!m_caption.isEmpty()) {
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
        titleFont.setWeight(m_inline ? QFont::Medium : QFont::DemiBold);
        const QFontMetricsF titleFm(titleFont);
        const QFontMetricsF subFm(theme.fontCaption());
        const int baseH = m_inline ? theme.scaled(48.0) : theme.scaled(64.0);
        const int textH = static_cast<int>(titleFm.height() + (m_caption.isEmpty() ? 0.0 : subFm.height())) +
                          theme.scaled(m_inline ? 16.0 : 24.0);
        setFixedHeight(std::max(baseH, textH));
        updateGeometry();
    }

    Icon m_icon;
    QString m_caption;
    QString m_trailingText;
    bool m_inline = false;
    bool m_hovered = false;
    SpringAnimator* m_hoverSpring = nullptr;
    SpringAnimator* m_pressSpring = nullptr;
};

}  // namespace

InstallPage::InstallPage(QWidget* parent) : Page(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    m_stack = new QStackedWidget(this);
    outer->addWidget(m_stack, 1);

    auto* body = new PageBody(m_stack);
    body->setContentMaxWidth(760);
    m_rootView = body;
    m_stack->addWidget(m_rootView);
    QWidget* container = body->widget();
    QVBoxLayout* content = body->content();

    m_installButton = new Button(QStringLiteral("开始安装"), this);
    m_installButton->setVariant(Button::Variant::kPrimary);
    m_installButton->setIcon(Icon::kInstall);
    connect(m_installButton, &QAbstractButton::clicked, this, &InstallPage::startInstall);

    m_chooseButton = new Button(QStringLiteral("选择目录"), this);
    m_chooseButton->setVariant(Button::Variant::kSecondary);
    m_chooseButton->setIcon(Icon::kFolder);
    connect(m_chooseButton, &QAbstractButton::clicked, this, &InstallPage::chooseFolder);

    m_chooseArchiveButton = new Button(QStringLiteral("选择备份包"), this);
    m_chooseArchiveButton->setVariant(Button::Variant::kSecondary);
    m_chooseArchiveButton->setIcon(Icon::kPackage);
    connect(m_chooseArchiveButton, &QAbstractButton::clicked, this, &InstallPage::chooseArchiveFile);

    m_cancelButton = new Button(QStringLiteral("取消任务"), this);
    m_cancelButton->setVariant(Button::Variant::kSecondary);
    m_cancelButton->setIcon(Icon::kClose);
    connect(m_cancelButton, &QAbstractButton::clicked, this, &InstallPage::cancelInstall);

    // Keep lightweight stage metadata for self-check hooks; progress is shown in
    // the floating TaskCenter rather than a redundant inline checklist card.
    for (InstallStage stage : install_stage_order()) {
        InstallStepRow entry;
        entry.stage = stage;
        m_steps.append(entry);
    }

    auto* rootTitle = new Label(QStringLiteral("管理"), TextRole::kTitle, container);
    content->insertWidget(qMax(0, content->count() - 1), rootTitle);

    buildLockedCard(container, content);
    buildReconfigureCard(container, content);
    buildRuntimeCard(container, content);
    buildConfigSubpage();

    m_blockers = new Label(QString(), TextRole::kDanger, container);
    m_blockers->setWordWrap(true);
    m_blockers->setSelectable(true);
    m_blockers->hide();
    content->insertWidget(qMax(0, content->count() - 1), m_blockers);

    m_resultText = new Label(QString(), TextRole::kSecondary, container);
    m_resultText->setWordWrap(true);
    m_resultText->setSelectable(true);
    m_resultText->hide();
    content->insertWidget(qMax(0, content->count() - 1), m_resultText);

    connect(&AppSettings::instance(), &AppSettings::profileChanged, this, &InstallPage::refresh);
    connect(&AppSettings::instance(), &AppSettings::changed, this, &InstallPage::refresh);
    refreshRuntimeTools();
    refresh();
}

void InstallPage::buildRuntimeCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* section = new Card(container);
    auto* body = section->body();
    auto* refreshBtn = new Button(QStringLiteral("重新检测"), section);
    refreshBtn->setVariant(Button::Variant::kGhost);
    refreshBtn->setIcon(Icon::kRefresh);
    refreshBtn->setCompact(true);
    connect(refreshBtn, &QAbstractButton::clicked, this, [this, refreshBtn] {
        refreshBtn->setSpinning(true);
        refreshBtn->setEnabled(false);
        refreshRuntimeTools();
        QTimer::singleShot(520, refreshBtn, [this, refreshBtn] {
            refreshBtn->setSpinning(false);
            refreshBtn->setEnabled(true);
            ToastHost::show(this, QStringLiteral("运行环境已刷新"), QString(), ToastTone::kInfo);
        });
    });
    body->addWidget(new SectionHeader(QStringLiteral("运行环境"), QString(), refreshBtn, section));

    const int labelWidth = theme.scaled(96.0);
    auto* rowsBox = new QWidget(section);
    auto* rowsLayout = new QVBoxLayout(rowsBox);
    rowsLayout->setContentsMargins(0, theme.scaled(4.0), 0, 0);
    rowsLayout->setSpacing(theme.scaled(10.0));

    auto addToolRow = [&](const QString& name, Label** detailOut) -> QWidget* {
        auto* row = new QWidget(rowsBox);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->setSpacing(theme.scaled(t.spaceMd));

        auto* titleLbl = new Label(name, TextRole::kBody, row);
        QFont f = theme.fontBody();
        f.setWeight(QFont::Medium);
        titleLbl->setFont(f);
        titleLbl->setFixedWidth(labelWidth);
        rowLayout->addWidget(titleLbl, 0, Qt::AlignVCenter);

        *detailOut = new Label(QString(), TextRole::kCaption, row);
        (*detailOut)->setSelectable(true);
        (*detailOut)->setWordWrap(true);
        rowLayout->addWidget(*detailOut, 1, Qt::AlignVCenter);
        rowsLayout->addWidget(row);
        return row;
    };
    m_lockedPathRow = addToolRow(QStringLiteral("安装目录"), &m_lockedPathValue);
    addToolRow(QStringLiteral("Node.js"), &m_nodePath);
    addToolRow(QStringLiteral("Git"), &m_gitPath);
    addToolRow(QStringLiteral("默认安装目录"), &m_defaultInstallDirValue);
    if (m_defaultInstallDirValue != nullptr) {
        const QString defaultRoot = QDir::toNativeSeparators(default_tavern_install_root());
        m_defaultInstallDirValue->setText(defaultRoot);
        m_defaultInstallDirValue->setToolTip(defaultRoot);
    }
    body->addWidget(rowsBox);

#ifdef Q_OS_WIN
    auto* prepareRow = new QWidget(section);
    auto* prepareLayout = new QHBoxLayout(prepareRow);
    prepareLayout->setContentsMargins(0, theme.scaled(6.0), 0, 0);
    prepareLayout->setSpacing(theme.scaled(10.0));
    m_prepareToolsBtn = new Button(QStringLiteral("下载缺少的环境"), prepareRow);
    m_prepareToolsBtn->setObjectName(QStringLiteral("prepareMissingToolsButton"));
    m_prepareToolsBtn->setIcon(Icon::kDownload);
    m_prepareToolsBtn->hide();
    connect(m_prepareToolsBtn, &QAbstractButton::clicked, this, [this] { startPrepareMissingTools(); });
    prepareLayout->addWidget(m_prepareToolsBtn, 0, Qt::AlignVCenter);
    m_prepareToolsStatus = new Label(QString(), TextRole::kCaption, prepareRow);
    m_prepareToolsStatus->setWordWrap(true);
    m_prepareToolsStatus->hide();
    prepareLayout->addWidget(m_prepareToolsStatus, 1, Qt::AlignVCenter);
    body->addWidget(prepareRow);
#endif

    content->insertWidget(qMax(0, content->count() - 1), section);
}

void InstallPage::refreshRuntimeTools() {
    auto updateTool = [](ToolKind kind, Label* detail) -> bool {
        ToolQuery query;
        query.kind = kind;
        const ToolInfo info = locate_tool(query);
        if (info.ok()) {
            const QString ver = text_from_utf8(info.version);
            const QString exe = text_from_utf8(path_to_utf8(info.executable));
            detail->setRole(TextRole::kCaption);
            detail->setText(ver.isEmpty() ? exe : ver);
            detail->setToolTip(exe);
            return true;
        } else {
            detail->setRole(TextRole::kWarning);
            detail->setText(QStringLiteral("未检测到，可点击下方按钮下载或自行安装"));
            detail->setToolTip(QString());
            return false;
        }
    };
    bool nodeOk = true;
    bool gitOk = true;
    if (m_nodePath != nullptr) {
        nodeOk = updateTool(ToolKind::kNode, m_nodePath);
    }
    if (m_gitPath != nullptr) {
        gitOk = updateTool(ToolKind::kGit, m_gitPath);
    }
    if (m_defaultInstallDirValue != nullptr) {
        const QString defaultRoot = QDir::toNativeSeparators(default_tavern_install_root());
        m_defaultInstallDirValue->setText(defaultRoot);
        m_defaultInstallDirValue->setToolTip(defaultRoot);
    }
    if (m_prepareToolsBtn != nullptr) {
        const bool missing = !nodeOk || !gitOk;
        m_prepareToolsBtn->setVisible(missing || m_preparingTools);
        m_prepareToolsBtn->setEnabled(!m_preparingTools);
    }
}

void InstallPage::startPrepareMissingTools() {
#ifdef Q_OS_WIN
    if (m_preparingTools) return;
    const auto answer = QMessageBox::question(
        this, QStringLiteral("下载缺少的运行环境？"),
        QStringLiteral("将从官方来源下载并校验兼容版 Git / Node.js，存放到 ST-Sync 独立组件目录，不会修改或覆盖系统已有环境。是否继续？"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
    if (answer != QMessageBox::Yes) return;

    m_preparingTools = true;
    if (m_prepareToolsBtn != nullptr) {
        m_prepareToolsBtn->setEnabled(false);
        m_prepareToolsBtn->setText(QStringLiteral("正在准备环境…"));
    }
    if (m_prepareToolsStatus != nullptr) {
        m_prepareToolsStatus->setRole(TextRole::kCaption);
        m_prepareToolsStatus->setText(QStringLiteral("正在检查并下载缺少的组件…"));
        m_prepareToolsStatus->show();
    }

    InstallRequest req;
    req.source = InstallSource::kOfficialGit;
    req.prepare_missing_tools = true;
    apply_global_network_settings(&req, true);
    QPointer<InstallPage> guard(this);
    auto* thread = QThread::create([guard, req] {
        InstallTools tools = locate_install_tools(req);
        const QString err = prepare_missing_components(
            req, &tools, [] { return false; },
            [guard](const QString& msg) {
                if (!guard) return;
                QMetaObject::invokeMethod(
                    guard,
                    [guard, msg] {
                        if (guard && guard->m_prepareToolsStatus != nullptr) {
                            guard->m_prepareToolsStatus->setText(msg);
                            guard->m_prepareToolsStatus->show();
                        }
                    },
                    Qt::QueuedConnection);
            });
        if (!guard) return;
        QMetaObject::invokeMethod(
            guard,
            [guard, err] {
                if (!guard) return;
                guard->m_preparingTools = false;
                if (guard->m_prepareToolsBtn != nullptr) {
                    guard->m_prepareToolsBtn->setText(QStringLiteral("下载缺少的环境"));
                }
                guard->refreshRuntimeTools();
                if (err.isEmpty()) {
                    if (guard->m_prepareToolsStatus != nullptr) {
                        guard->m_prepareToolsStatus->hide();
                    }
                    ToastHost::show(guard, QStringLiteral("运行环境已就绪"),
                                    QStringLiteral("已成功下载并校验所需组件，可继续安装或启动酒馆。"),
                                    ToastTone::kSuccess);
                } else {
                    if (guard->m_prepareToolsStatus != nullptr) {
                        guard->m_prepareToolsStatus->setRole(TextRole::kWarning);
                        guard->m_prepareToolsStatus->setText(err);
                        guard->m_prepareToolsStatus->show();
                    }
                    ToastHost::show(guard, QStringLiteral("环境准备失败"), err, ToastTone::kWarning);
                }
            },
            Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
#endif
}

void InstallPage::buildLockedCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(container);
    auto* body = card->body();
    m_lockedCard = card;

    auto* headerRow = new QWidget(card);
    auto* headerRowLayout = new QHBoxLayout(headerRow);
    headerRowLayout->setContentsMargins(0, 0, 0, 0);
    headerRowLayout->setSpacing(theme.scaled(t.spaceMd));

    auto* headerText = new QVBoxLayout();
    headerText->setContentsMargins(0, 0, 0, 0);
    headerText->setSpacing(theme.scaled(2.0));
    m_lockedTitle = new Label(QStringLiteral("SillyTavern"), TextRole::kSection, headerRow);
    m_lockedSubtitle = new Label(QString(), TextRole::kCaption, headerRow);
    m_lockedSubtitle->hide();
    headerText->addWidget(m_lockedTitle);
    headerRowLayout->addLayout(headerText, 1);

    m_updateButton = new Button(QStringLiteral("更新酒馆"), headerRow);
    m_updateButton->setVariant(Button::Variant::kPrimary);
    m_updateButton->setIcon(Icon::kRefresh);
    m_updateButton->setCompact(true);
    connect(m_updateButton, &QAbstractButton::clicked, this, &InstallPage::startLockedUpdate);
    headerRowLayout->addWidget(m_updateButton, 0, Qt::AlignVCenter);

    m_lockedCancelButton = new Button(QStringLiteral("取消任务"), headerRow);
    m_lockedCancelButton->setVariant(Button::Variant::kSecondary);
    m_lockedCancelButton->setIcon(Icon::kClose);
    m_lockedCancelButton->setCompact(true);
    m_lockedCancelButton->hide();
    connect(m_lockedCancelButton, &QAbstractButton::clicked, this, &InstallPage::cancelInstall);
    headerRowLayout->addWidget(m_lockedCancelButton, 0, Qt::AlignVCenter);
    body->addWidget(headerRow);

    body->addWidget(new Divider(card));

    auto* rowsCol = new QVBoxLayout();
    rowsCol->setContentsMargins(0, 0, 0, 0);
    rowsCol->setSpacing(0);

    auto* cfgRow = new ManageEntryRow(
        Icon::kSliders, QStringLiteral("酒馆配置（config.yaml）"), QString(), card);
    cfgRow->setInline(true);
    cfgRow->setObjectName(QStringLiteral("manageTavernConfigEntry"));
    connect(cfgRow, &QAbstractButton::clicked, this, &InstallPage::openConfigSubpage);
    m_configEntryCard = cfgRow;
    rowsCol->addWidget(cfgRow);
    rowsCol->addWidget(new Divider(card));

    auto* backupRow = new ManageEntryRow(
        Icon::kPackage, QStringLiteral("创建备份"), QString(), card);
    backupRow->setInline(true);
    connect(backupRow, &QAbstractButton::clicked, this, &InstallPage::beginCreateBackup);
    m_createBackupButton = backupRow;
    rowsCol->addWidget(backupRow);
    rowsCol->addWidget(new Divider(card));

    auto* replaceRow = new ManageEntryRow(
        Icon::kFolder, QStringLiteral("更换或重装酒馆"), QString(), card);
    replaceRow->setInline(true);
    connect(replaceRow, &QAbstractButton::clicked, this, &InstallPage::replaceTavernRequested);
    m_reconfigureButton = replaceRow;
    rowsCol->addWidget(replaceRow);

    body->addLayout(rowsCol);

    content->insertWidget(qMax(0, content->count() - 1), card);
}

void InstallPage::buildConfigEntryCard(QWidget* container, QVBoxLayout* content) {
    auto* entry = new ManageEntryRow(
        Icon::kSliders,
        QStringLiteral("酒馆配置（config.yaml）"),
        QStringLiteral("端口、插件、访问安全、性能与自动备份"),
        container);
    entry->setObjectName(QStringLiteral("manageTavernConfigEntry"));
    connect(entry, &QAbstractButton::clicked, this, &InstallPage::openConfigSubpage);
    m_configEntryCard = entry;
    content->insertWidget(qMax(0, content->count() - 1), entry);
}

void InstallPage::buildConfigSubpage() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    // Apple Music / WinUI 3 large bold borderless clickable breadcrumb link.
    class ManageBreadcrumbBackLink final : public QAbstractButton {
    public:
        explicit ManageBreadcrumbBackLink(const QString& label, QWidget* parent = nullptr)
            : QAbstractButton(parent) {
            setText(label);
            setCursor(Qt::PointingHandCursor);
            setAttribute(Qt::WA_Hover, true);
            setFocusPolicy(Qt::TabFocus);
            setAccessibleName(QStringLiteral("返回管理页"));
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

    auto makeNumericSpin = [&theme](int minVal, int maxVal, int initialVal, QWidget* parent) -> QSpinBox* {
        auto* spin = new QSpinBox(parent);
        spin->setRange(minVal, maxVal);
        spin->setValue(initialVal);
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
        spin->setAlignment(Qt::AlignRight);
        spin->setFixedWidth(theme.scaled(112.0));
        return spin;
    };

    auto makeTextInput = [&theme](const QString& placeholder, QWidget* parent, bool password = false) -> QLineEdit* {
        auto* edit = new QLineEdit(parent);
        edit->setPlaceholderText(placeholder);
        edit->setFixedWidth(theme.scaled(240.0));
        if (password) {
            edit->setEchoMode(QLineEdit::PasswordEchoOnEdit);
        }
        return edit;
    };

    // Subpage host with fixed top header (breadcrumb + mode switcher) and 2 dedicated mode pages.
    auto* subpageHost = new QWidget(m_stack);
    subpageHost->setObjectName(QStringLiteral("manageTavernConfigSubpage"));
    m_configView = subpageHost;
    auto* subpageLayout = new QVBoxLayout(subpageHost);
    subpageLayout->setContentsMargins(0, 0, 0, 0);
    subpageLayout->setSpacing(0);

    // Centered top header strip (aligned with 760px PageBody width)
    auto* topWrap = new QWidget(subpageHost);
    auto* topWrapLayout = new QHBoxLayout(topWrap);
    topWrapLayout->setContentsMargins(0, 0, 0, 0);
    topWrapLayout->addStretch(1);

    auto* topInner = new QWidget(topWrap);
    topInner->setMaximumWidth(theme.scaled(760.0 + 2.0 * t.contentMargin));
    auto* topInnerLayout = new QVBoxLayout(topInner);
    topInnerLayout->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceLg),
                                       theme.scaled(t.contentMargin), theme.scaled(t.spaceSm));
    topInnerLayout->setSpacing(theme.scaled(t.spaceSm));

    auto* headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(theme.scaled(10.0));
    auto* backLink = new ManageBreadcrumbBackLink(QStringLiteral("管理"), topInner);
    connect(backLink, &QAbstractButton::clicked, this, &InstallPage::showRootView);
    headerRow->addWidget(backLink, 0, Qt::AlignVCenter);
    auto* sep = new Label(QStringLiteral("›"), TextRole::kSecondary, topInner);
    sep->setFont(theme.fontTitle());
    headerRow->addWidget(sep, 0, Qt::AlignVCenter);
    auto* currentTitle = new Label(QStringLiteral("酒馆配置"), TextRole::kTitle, topInner);
    headerRow->addWidget(currentTitle, 0, Qt::AlignVCenter);
    headerRow->addStretch(1);

    m_cfgModeSwitch = new SegmentedControl(topInner);
    m_cfgModeSwitch->addSegment(QStringLiteral("可视化编辑"));
    m_cfgModeSwitch->addSegment(QStringLiteral("原始 YAML"));
    headerRow->addWidget(m_cfgModeSwitch, 0, Qt::AlignVCenter);

    auto* reloadBtn = new Button(QString(), topInner);
    reloadBtn->setVariant(Button::Variant::kSecondary);
    reloadBtn->setIcon(Icon::kRefresh);
    reloadBtn->setIconOnly(true);
    reloadBtn->setCompact(true);
    reloadBtn->setTooltipAndName(QStringLiteral("重新加载 config.yaml"));
    connect(reloadBtn, &QAbstractButton::clicked, this, [this] {
        loadConfigIntoUi();
        ToastHost::show(this, QStringLiteral("已重新读取 config.yaml"), QString(), ToastTone::kInfo);
    });
    headerRow->addWidget(reloadBtn, 0, Qt::AlignVCenter);

    m_cfgSaveButton = new Button(QStringLiteral("保存"), topInner);
    m_cfgSaveButton->setVariant(Button::Variant::kPrimary);
    m_cfgSaveButton->setIcon(Icon::kCheck);
    m_cfgSaveButton->setCompact(true);
    connect(m_cfgSaveButton, &QAbstractButton::clicked, this, [this] {
        if (m_cfgModeSwitch != nullptr && m_cfgModeSwitch->currentIndex() == 1) {
            saveRawConfig();
        } else {
            saveVisualConfig();
        }
    });
    headerRow->addWidget(m_cfgSaveButton, 0, Qt::AlignVCenter);
    topInnerLayout->addLayout(headerRow);

    // Inline restart banner shown after saving while SillyTavern is running.
    auto* banner = new Card(topInner);
    banner->setObjectName(QStringLiteral("configRestartBanner"));
    auto* bannerRow = new QHBoxLayout();
    bannerRow->setContentsMargins(0, 0, 0, 0);
    bannerRow->setSpacing(theme.scaled(t.spaceSm));
    auto* bannerText = new Label(
        QStringLiteral("配置已保存（已自动保留 config.yaml.bak），酒馆正在运行，重启后生效。"),
        TextRole::kBody, banner);
    bannerText->setWordWrap(true);
    bannerRow->addWidget(bannerText, 1);
    m_cfgRestartButton = new Button(QStringLiteral("重启酒馆以生效"), banner);
    m_cfgRestartButton->setVariant(Button::Variant::kPrimary);
    m_cfgRestartButton->setIcon(Icon::kRefresh);
    m_cfgRestartButton->setCompact(true);
    connect(m_cfgRestartButton, &QAbstractButton::clicked, this, &InstallPage::triggerRestartAfterConfig);
    bannerRow->addWidget(m_cfgRestartButton, 0, Qt::AlignVCenter);
    banner->body()->addLayout(bannerRow);
    banner->hide();
    m_cfgRestartBanner = banner;
    topInnerLayout->addWidget(banner);

    topWrapLayout->addWidget(topInner, 1000);
    topWrapLayout->addStretch(1);
    subpageLayout->addWidget(topWrap, 0);

    // Dedicated stacked pages: Page 0 = Visual Editor, Page 1 = Raw YAML Editor
    m_cfgModeStack = new QStackedWidget(subpageHost);
    subpageLayout->addWidget(m_cfgModeStack, 1);

    // ==================== Page 0: Visual Editor ====================
    auto* visualBody = new PageBody(m_cfgModeStack);
    visualBody->setContentMaxWidth(760);
    QWidget* container = visualBody->widget();
    QVBoxLayout* content = visualBody->content();
    content->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceXs),
                                theme.scaled(t.contentMargin), theme.scaled(t.spaceXl));

    // 1. 扩展与插件
    auto* extCard = new Card(container);
    auto* extBody = extCard->body();
    extBody->addWidget(new SectionHeader(QStringLiteral("扩展与插件"), QString(), nullptr, extCard));
    m_cfgExtensionsEnabled = new Switch(extCard);
    extBody->addWidget(configSettingRow(QStringLiteral("启用界面扩展"),
                                        QStringLiteral("extensions.enabled"), m_cfgExtensionsEnabled, extCard));
    m_cfgExtensionsAutoUpdate = new Switch(extCard);
    extBody->addWidget(configSettingRow(QStringLiteral("扩展自动更新"),
                                        QStringLiteral("extensions.autoUpdate"), m_cfgExtensionsAutoUpdate, extCard));
    m_cfgExtensionsModelsAutoDownload = new Switch(extCard);
    extBody->addWidget(configSettingRow(QStringLiteral("自动下载扩展模型"),
                                        QStringLiteral("extensions.models.autoDownload"),
                                        m_cfgExtensionsModelsAutoDownload, extCard));
    m_cfgEnableServerPlugins = new Switch(extCard);
    extBody->addWidget(configSettingRow(QStringLiteral("启用服务端插件"),
                                        QStringLiteral("enableServerPlugins"), m_cfgEnableServerPlugins, extCard));
    m_cfgEnableServerPluginsAutoUpdate = new Switch(extCard);
    extBody->addWidget(configSettingRow(QStringLiteral("服务端插件自动更新"),
                                        QStringLiteral("enableServerPluginsAutoUpdate"),
                                        m_cfgEnableServerPluginsAutoUpdate, extCard));
    m_cfgGitBackend = new SegmentedControl(extCard);
    m_cfgGitBackend->addSegment(QStringLiteral("自动"));
    m_cfgGitBackend->addSegment(QStringLiteral("系统 Git"));
    m_cfgGitBackend->addSegment(QStringLiteral("内置"));
    extBody->addWidget(configSettingRow(QStringLiteral("扩展 Git 后端"),
                                        QStringLiteral("git.backend"), m_cfgGitBackend, extCard));
    content->insertWidget(qMax(0, content->count() - 1), extCard);

    // 2. 访问与网络（本机运行项）
    auto* netCard = new Card(container);
    auto* netBody = netCard->body();
    netBody->addWidget(new SectionHeader(
        QStringLiteral("访问与网络"),
        QStringLiteral("本机运行项，双向同步时不会互相覆盖"),
        nullptr, netCard));
    m_cfgPort = makeNumericSpin(1, 65535, 8000, netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("服务端口"),
                                        QStringLiteral("port"), m_cfgPort, netCard));
    m_cfgListen = new Switch(netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("允许局域网访问"),
                                        QStringLiteral("listen"), m_cfgListen, netCard));
    m_cfgBrowserLaunchEnabled = new Switch(netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("启动时自动打开浏览器"),
                                        QStringLiteral("browserLaunch.enabled"), m_cfgBrowserLaunchEnabled, netCard));
    m_cfgEnableKeepAlive = new Switch(netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("启用 HTTP Keep-Alive"),
                                        QStringLiteral("enableKeepAlive"), m_cfgEnableKeepAlive, netCard));
    m_cfgEnableCorsProxy = new Switch(netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("启用 CORS 代理"),
                                        QStringLiteral("enableCorsProxy"), m_cfgEnableCorsProxy, netCard));
    m_cfgRequestProxyEnabled = new Switch(netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("启用出站请求代理"),
                                        QStringLiteral("requestProxy.enabled"), m_cfgRequestProxyEnabled, netCard));
    m_cfgRequestProxyUrl = makeTextInput(QStringLiteral("http://127.0.0.1:7890"), netCard);
    m_cfgRequestProxyUrlRow = configSettingRow(QStringLiteral("出站代理地址"),
                                               QStringLiteral("requestProxy.url"), m_cfgRequestProxyUrl, netCard);
    m_cfgRequestProxyUrlRow->hide();
    netBody->addWidget(m_cfgRequestProxyUrlRow);
    connect(m_cfgRequestProxyEnabled, &QAbstractButton::toggled, this,
            [this](bool checked) { m_cfgRequestProxyUrlRow->setVisible(checked); });

    m_cfgSslEnabled = new Switch(netCard);
    netBody->addWidget(configSettingRow(QStringLiteral("启用 HTTPS / SSL"),
                                        QStringLiteral("ssl.enabled"), m_cfgSslEnabled, netCard));
    m_cfgSslCertPath = makeTextInput(QStringLiteral("./certs/cert.pem"), netCard);
    m_cfgSslCertRow = configSettingRow(QStringLiteral("SSL 证书路径"),
                                       QStringLiteral("ssl.certPath"), m_cfgSslCertPath, netCard);
    m_cfgSslCertRow->hide();
    netBody->addWidget(m_cfgSslCertRow);
    m_cfgSslKeyPath = makeTextInput(QStringLiteral("./certs/privkey.pem"), netCard);
    m_cfgSslKeyRow = configSettingRow(QStringLiteral("SSL 私钥路径"),
                                      QStringLiteral("ssl.keyPath"), m_cfgSslKeyPath, netCard);
    m_cfgSslKeyRow->hide();
    netBody->addWidget(m_cfgSslKeyRow);
    connect(m_cfgSslEnabled, &QAbstractButton::toggled, this, [this](bool checked) {
        m_cfgSslCertRow->setVisible(checked);
        m_cfgSslKeyRow->setVisible(checked);
    });
    content->insertWidget(qMax(0, content->count() - 1), netCard);

    // 3. 安全与账号
    auto* secCard = new Card(container);
    auto* secBody = secCard->body();
    secBody->addWidget(new SectionHeader(QStringLiteral("安全与账号"), QString(), nullptr, secCard));
    m_cfgWhitelistMode = new Switch(secCard);
    secBody->addWidget(configSettingRow(QStringLiteral("启用 IP 白名单"),
                                        QStringLiteral("whitelistMode"), m_cfgWhitelistMode, secCard));
    m_cfgEnableForwardedWhitelist = new Switch(secCard);
    secBody->addWidget(configSettingRow(QStringLiteral("检查代理转发头 IP"),
                                        QStringLiteral("enableForwardedWhitelist"),
                                        m_cfgEnableForwardedWhitelist, secCard));
    m_cfgBasicAuthMode = new Switch(secCard);
    secBody->addWidget(configSettingRow(QStringLiteral("启用基础登录认证"),
                                        QStringLiteral("basicAuthMode"), m_cfgBasicAuthMode, secCard));
    m_cfgBasicAuthUsername = makeTextInput(QStringLiteral("user"), secCard);
    m_cfgBasicAuthUserRow = configSettingRow(QStringLiteral("认证用户名"),
                                             QStringLiteral("basicAuthUser.username"),
                                             m_cfgBasicAuthUsername, secCard);
    m_cfgBasicAuthUserRow->hide();
    secBody->addWidget(m_cfgBasicAuthUserRow);
    m_cfgBasicAuthPassword = makeTextInput(QStringLiteral("password"), secCard, true);
    m_cfgBasicAuthPassRow = configSettingRow(QStringLiteral("认证密码"),
                                             QStringLiteral("basicAuthUser.password"),
                                             m_cfgBasicAuthPassword, secCard);
    m_cfgBasicAuthPassRow->hide();
    secBody->addWidget(m_cfgBasicAuthPassRow);
    connect(m_cfgBasicAuthMode, &QAbstractButton::toggled, this, [this](bool checked) {
        m_cfgBasicAuthUserRow->setVisible(checked);
        m_cfgBasicAuthPassRow->setVisible(checked);
    });
    m_cfgEnableUserAccounts = new Switch(secCard);
    secBody->addWidget(configSettingRow(QStringLiteral("启用多用户账号"),
                                        QStringLiteral("enableUserAccounts"), m_cfgEnableUserAccounts, secCard));
    m_cfgEnableDiscreetLogin = new Switch(secCard);
    secBody->addWidget(configSettingRow(QStringLiteral("隐藏登录页用户列表"),
                                        QStringLiteral("enableDiscreetLogin"), m_cfgEnableDiscreetLogin, secCard));
    m_cfgSessionTimeout = makeNumericSpin(-1, 31536000, -1, secCard);
    m_cfgSessionTimeout->setSpecialValueText(QStringLiteral("不过期 (-1)"));
    secBody->addWidget(configSettingRow(QStringLiteral("会话超时时间（秒）"),
                                        QStringLiteral("sessionTimeout"), m_cfgSessionTimeout, secCard));
    m_cfgAllowKeysExposure = new Switch(secCard);
    secBody->addWidget(configSettingRow(QStringLiteral("允许界面查看 API Key"),
                                        QStringLiteral("allowKeysExposure"), m_cfgAllowKeysExposure, secCard));
    content->insertWidget(qMax(0, content->count() - 1), secCard);

    // 4. 性能与缩略图
    auto* perfCard = new Card(container);
    auto* perfBody = perfCard->body();
    perfBody->addWidget(new SectionHeader(QStringLiteral("性能与缩略图"), QString(), nullptr, perfCard));
    m_cfgLazyLoadCharacters = new Switch(perfCard);
    perfBody->addWidget(configSettingRow(QStringLiteral("角色卡懒加载"),
                                         QStringLiteral("performance.lazyLoadCharacters"),
                                         m_cfgLazyLoadCharacters, perfCard));
    m_cfgUseDiskCache = new Switch(perfCard);
    perfBody->addWidget(configSettingRow(QStringLiteral("启用磁盘缓存"),
                                         QStringLiteral("performance.useDiskCache"),
                                         m_cfgUseDiskCache, perfCard));
    m_cfgMemoryCacheCapacity = makeTextInput(QStringLiteral("100mb"), perfCard);
    m_cfgMemoryCacheCapacity->setFixedWidth(theme.scaled(112.0));
    m_cfgMemoryCacheCapacity->setAlignment(Qt::AlignRight);
    perfBody->addWidget(configSettingRow(QStringLiteral("内存缓存上限"),
                                         QStringLiteral("performance.memoryCacheCapacity"),
                                         m_cfgMemoryCacheCapacity, perfCard));
    m_cfgRequestCompressionEnabled = new Switch(perfCard);
    perfBody->addWidget(configSettingRow(QStringLiteral("启用大请求 Gzip 压缩"),
                                         QStringLiteral("performance.requestCompression.enabled"),
                                         m_cfgRequestCompressionEnabled, perfCard));
    m_cfgThumbnailsEnabled = new Switch(perfCard);
    perfBody->addWidget(configSettingRow(QStringLiteral("启用缩略图缓存"),
                                         QStringLiteral("thumbnails.enabled"),
                                         m_cfgThumbnailsEnabled, perfCard));
    m_cfgThumbnailsQuality = makeNumericSpin(1, 100, 95, perfCard);
    m_cfgThumbnailsQualityRow = configSettingRow(QStringLiteral("缩略图质量"),
                                                 QStringLiteral("thumbnails.quality"),
                                                 m_cfgThumbnailsQuality, perfCard);
    perfBody->addWidget(m_cfgThumbnailsQualityRow);
    m_cfgThumbnailsFormat = new SegmentedControl(perfCard);
    m_cfgThumbnailsFormat->addSegment(QStringLiteral("JPG"));
    m_cfgThumbnailsFormat->addSegment(QStringLiteral("PNG"));
    m_cfgThumbnailsFormatRow = configSettingRow(QStringLiteral("缩略图格式"),
                                                QStringLiteral("thumbnails.format"),
                                                m_cfgThumbnailsFormat, perfCard);
    perfBody->addWidget(m_cfgThumbnailsFormatRow);
    connect(m_cfgThumbnailsEnabled, &QAbstractButton::toggled, this, [this](bool checked) {
        m_cfgThumbnailsQualityRow->setVisible(checked);
        m_cfgThumbnailsFormatRow->setVisible(checked);
    });
    content->insertWidget(qMax(0, content->count() - 1), perfCard);

    // 5. 自动备份
    auto* backupCard = new Card(container);
    auto* backupBody = backupCard->body();
    backupBody->addWidget(new SectionHeader(QStringLiteral("自动备份"), QString(), nullptr, backupCard));
    m_cfgAllowFullDataBackup = new Switch(backupCard);
    backupBody->addWidget(configSettingRow(QStringLiteral("允许完整数据备份"),
                                           QStringLiteral("backups.allowFullDataBackup"),
                                           m_cfgAllowFullDataBackup, backupCard));
    m_cfgNumberOfBackups = makeNumericSpin(0, 1000, 50, backupCard);
    backupBody->addWidget(configSettingRow(QStringLiteral("通用备份保留份数"),
                                           QStringLiteral("backups.common.numberOfBackups"),
                                           m_cfgNumberOfBackups, backupCard));
    m_cfgChatBackupEnabled = new Switch(backupCard);
    backupBody->addWidget(configSettingRow(QStringLiteral("启用聊天自动备份"),
                                           QStringLiteral("backups.chat.enabled"),
                                           m_cfgChatBackupEnabled, backupCard));
    m_cfgChatBackupCheckIntegrity = new Switch(backupCard);
    backupBody->addWidget(configSettingRow(QStringLiteral("保存前校验聊天完整性"),
                                           QStringLiteral("backups.chat.checkIntegrity"),
                                           m_cfgChatBackupCheckIntegrity, backupCard));
    m_cfgChatBackupMaxTotal = makeNumericSpin(-1, 10000, -1, backupCard);
    m_cfgChatBackupMaxTotal->setSpecialValueText(QStringLiteral("不限 (-1)"));
    backupBody->addWidget(configSettingRow(QStringLiteral("聊天备份总量上限"),
                                           QStringLiteral("backups.chat.maxTotalBackups"),
                                           m_cfgChatBackupMaxTotal, backupCard));
    content->insertWidget(qMax(0, content->count() - 1), backupCard);

    // 6. AI 接口专项
    auto* apiCard = new Card(container);
    auto* apiBody = apiCard->body();
    apiBody->addWidget(new SectionHeader(QStringLiteral("AI 接口专项"), QString(), nullptr, apiCard));
    m_cfgClaudeSystemPromptCache = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("Claude 系统提示词缓存"),
                                        QStringLiteral("claude.enableSystemPromptCache"),
                                        m_cfgClaudeSystemPromptCache, apiCard));
    m_cfgClaudeCachingAtDepth = makeNumericSpin(-1, 100, -1, apiCard);
    m_cfgClaudeCachingAtDepth->setSpecialValueText(QStringLiteral("关闭 (-1)"));
    apiBody->addWidget(configSettingRow(QStringLiteral("Claude 历史消息缓存深度"),
                                        QStringLiteral("claude.cachingAtDepth"),
                                        m_cfgClaudeCachingAtDepth, apiCard));
    m_cfgClaudeExtendedTtl = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("Claude 1 小时缓存 TTL"),
                                        QStringLiteral("claude.extendedTTL"),
                                        m_cfgClaudeExtendedTtl, apiCard));
    m_cfgClaudeAdaptiveThinking = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("Claude 自适应思考"),
                                        QStringLiteral("claude.enableAdaptiveThinking"),
                                        m_cfgClaudeAdaptiveThinking, apiCard));
    m_cfgGeminiApiVersion = new SegmentedControl(apiCard);
    m_cfgGeminiApiVersion->addSegment(QStringLiteral("v1beta"));
    m_cfgGeminiApiVersion->addSegment(QStringLiteral("v1alpha"));
    apiBody->addWidget(configSettingRow(QStringLiteral("Gemini API 版本"),
                                        QStringLiteral("gemini.apiVersion"),
                                        m_cfgGeminiApiVersion, apiCard));
    m_cfgGeminiThoughtSignatures = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("Gemini 思考签名"),
                                        QStringLiteral("gemini.thoughtSignatures"),
                                        m_cfgGeminiThoughtSignatures, apiCard));
    m_cfgGeminiSystemPromptCache = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("Gemini 系统提示词缓存"),
                                        QStringLiteral("gemini.enableSystemPromptCache"),
                                        m_cfgGeminiSystemPromptCache, apiCard));
    m_cfgOpenAiRandomizeUserId = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("OpenAI 随机 User ID"),
                                        QStringLiteral("openai.randomizeUserId"),
                                        m_cfgOpenAiRandomizeUserId, apiCard));
    m_cfgMistralEnablePrefix = new Switch(apiCard);
    apiBody->addWidget(configSettingRow(QStringLiteral("Mistral 允许助手回复预填"),
                                        QStringLiteral("mistral.enablePrefix"),
                                        m_cfgMistralEnablePrefix, apiCard));
    m_cfgOllamaKeepAlive = makeNumericSpin(-1, 86400, -1, apiCard);
    m_cfgOllamaKeepAlive->setSpecialValueText(QStringLiteral("常驻 (-1)"));
    apiBody->addWidget(configSettingRow(QStringLiteral("Ollama 模型驻留时间（秒）"),
                                        QStringLiteral("ollama.keepAlive"),
                                        m_cfgOllamaKeepAlive, apiCard));
    content->insertWidget(qMax(0, content->count() - 1), apiCard);

    // 7. 日志与系统
    auto* sysCard = new Card(container);
    auto* sysBody = sysCard->body();
    sysBody->addWidget(new SectionHeader(QStringLiteral("日志与系统"), QString(), nullptr, sysCard));
    m_cfgLoggingAccessLog = new Switch(sysCard);
    sysBody->addWidget(configSettingRow(QStringLiteral("记录访问日志"),
                                        QStringLiteral("logging.enableAccessLog"),
                                        m_cfgLoggingAccessLog, sysCard));
    m_cfgLoggingMinLevel = new SegmentedControl(sysCard);
    m_cfgLoggingMinLevel->addSegment(QStringLiteral("DEBUG"));
    m_cfgLoggingMinLevel->addSegment(QStringLiteral("INFO"));
    m_cfgLoggingMinLevel->addSegment(QStringLiteral("WARN"));
    m_cfgLoggingMinLevel->addSegment(QStringLiteral("ERROR"));
    sysBody->addWidget(configSettingRow(QStringLiteral("终端最低日志级别"),
                                        QStringLiteral("logging.minLogLevel"),
                                        m_cfgLoggingMinLevel, sysCard));
    m_cfgSkipContentCheck = new Switch(sysCard);
    sysBody->addWidget(configSettingRow(QStringLiteral("跳过默认内容更新检查"),
                                        QStringLiteral("skipContentCheck"),
                                        m_cfgSkipContentCheck, sysCard));
    m_cfgEnableDownloadableTokenizers = new Switch(sysCard);
    sysBody->addWidget(configSettingRow(QStringLiteral("按需下载分词器"),
                                        QStringLiteral("enableDownloadableTokenizers"),
                                        m_cfgEnableDownloadableTokenizers, sysCard));
    content->insertWidget(qMax(0, content->count() - 1), sysCard);

    m_cfgModeStack->addWidget(visualBody);

    // ==================== Page 1: Raw YAML Editor ====================
    auto* rawPage = new QWidget(m_cfgModeStack);
    auto* rawWrapLayout = new QHBoxLayout(rawPage);
    rawWrapLayout->setContentsMargins(0, 0, 0, 0);
    rawWrapLayout->addStretch(1);

    auto* rawInner = new QWidget(rawPage);
    rawInner->setMaximumWidth(theme.scaled(760.0 + 2.0 * t.contentMargin));
    auto* rawInnerLayout = new QVBoxLayout(rawInner);
    rawInnerLayout->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceXs),
                                       theme.scaled(t.contentMargin), theme.scaled(t.spaceXl));
    rawInnerLayout->setSpacing(theme.scaled(t.spaceMd));

    auto* rawCard = new Card(rawInner);
    auto* rawBody = rawCard->body();

    auto* rawHeadRow = new QHBoxLayout();
    rawHeadRow->setContentsMargins(0, 0, 0, 0);
    rawHeadRow->setSpacing(theme.scaled(t.spaceSm));
    auto* rawTitle = new Label(QStringLiteral("原始 config.yaml"), TextRole::kBody, rawCard);
    QFont rawTitleFont = theme.fontBody();
    rawTitleFont.setWeight(QFont::DemiBold);
    rawTitle->setFont(rawTitleFont);
    rawHeadRow->addWidget(rawTitle, 0, Qt::AlignVCenter);
    rawHeadRow->addStretch(1);
    m_configPathLabel = new Label(QString(), TextRole::kCaption, rawCard);
    m_configPathLabel->setSelectable(true);
    rawHeadRow->addWidget(m_configPathLabel, 0, Qt::AlignVCenter);
    rawBody->addLayout(rawHeadRow);

    m_cfgRawEdit = new QPlainTextEdit(rawCard);
    m_cfgRawEdit->setFont(theme.fontMono());
    m_cfgRawEdit->setMinimumHeight(theme.scaled(360.0));
    m_cfgRawEdit->setPlaceholderText(QStringLiteral("# config.yaml"));
    rawBody->addWidget(m_cfgRawEdit, 1);

    rawInnerLayout->addWidget(rawCard, 1);
    rawWrapLayout->addWidget(rawInner, 1000);
    rawWrapLayout->addStretch(1);
    m_cfgModeStack->addWidget(rawPage);

    connect(m_cfgModeSwitch, &SegmentedControl::currentChanged, this, [this](int index) {
        if (m_cfgModeStack != nullptr && index >= 0 && index < m_cfgModeStack->count()) {
            m_cfgModeStack->setCurrentIndex(index);
        }
    });

    m_stack->addWidget(m_configView);
}

std::filesystem::path InstallPage::activeConfigYamlPath() const {
    const ActiveInstanceInfo info = inspect_active_instance(m_profile);
    if (!info.valid || info.instanceDir.isEmpty()) {
        return {};
    }
    const std::filesystem::path instConfig =
        path_from_utf8(utf8_from_text(QDir(info.instanceDir).filePath(QStringLiteral("config.yaml"))));
    std::error_code ec;
    if (std::filesystem::exists(instConfig, ec) && !ec) {
        return instConfig;
    }
    const TavernInstance* active = m_profile.active_instance();
    if (active != nullptr && !active->data_relative_path.empty()) {
        const std::filesystem::path dataConfig = path_from_utf8(resolve_relative(
            resolve_relative(m_profile.data_space_root, active->data_relative_path), "config.yaml"));
        ec.clear();
        if (std::filesystem::exists(dataConfig, ec) && !ec) {
            return dataConfig;
        }
    }
    return instConfig;
}

void InstallPage::openConfigSubpage() {
    loadConfigIntoUi();
    if (m_cfgRestartBanner != nullptr) {
        m_cfgRestartBanner->hide();
    }
    if (m_stack != nullptr && m_configView != nullptr) {
        animateStackedSwitch(m_stack, m_configView, PageTransition::kDrillPush);
    }
}

void InstallPage::showRootView() {
    if (m_stack != nullptr && m_rootView != nullptr) {
        animateStackedSwitch(m_stack, m_rootView, PageTransition::kDrillPop);
    }
}

void InstallPage::loadConfigIntoUi() {
    const std::filesystem::path path = activeConfigYamlPath();
    if (m_configPathLabel != nullptr) {
        m_configPathLabel->setText(
            path.empty() ? QStringLiteral("尚未定位到 config.yaml")
                         : QDir::toNativeSeparators(text_from_utf8(path_to_utf8(path))));
    }
    const TavernConfigLoadResult loaded = load_tavern_config(path);
    if (!loaded.ok) {
        ToastHost::show(this, QStringLiteral("读取配置失败"),
                        text_from_utf8(loaded.error), ToastTone::kWarning);
        return;
    }
    m_cfgBaseline = loaded.values;
    // 1. 扩展与插件
    if (m_cfgExtensionsEnabled != nullptr) m_cfgExtensionsEnabled->setChecked(loaded.values.extensions_enabled);
    if (m_cfgExtensionsAutoUpdate != nullptr) m_cfgExtensionsAutoUpdate->setChecked(loaded.values.extensions_auto_update);
    if (m_cfgExtensionsModelsAutoDownload != nullptr) {
        m_cfgExtensionsModelsAutoDownload->setChecked(loaded.values.extensions_models_auto_download);
    }
    if (m_cfgEnableServerPlugins != nullptr) m_cfgEnableServerPlugins->setChecked(loaded.values.enable_server_plugins);
    if (m_cfgEnableServerPluginsAutoUpdate != nullptr) {
        m_cfgEnableServerPluginsAutoUpdate->setChecked(loaded.values.enable_server_plugins_auto_update);
    }
    if (m_cfgGitBackend != nullptr) {
        const int idx = loaded.values.git_backend == "system" ? 1 : (loaded.values.git_backend == "builtin" ? 2 : 0);
        m_cfgGitBackend->setCurrentIndex(idx);
    }
    // 2. 访问与网络
    if (m_cfgPort != nullptr) m_cfgPort->setValue(loaded.values.port);
    if (m_cfgListen != nullptr) m_cfgListen->setChecked(loaded.values.listen);
    if (m_cfgBrowserLaunchEnabled != nullptr) m_cfgBrowserLaunchEnabled->setChecked(loaded.values.browser_launch_enabled);
    if (m_cfgEnableKeepAlive != nullptr) m_cfgEnableKeepAlive->setChecked(loaded.values.enable_keep_alive);
    if (m_cfgEnableCorsProxy != nullptr) m_cfgEnableCorsProxy->setChecked(loaded.values.enable_cors_proxy);
    if (m_cfgRequestProxyEnabled != nullptr) m_cfgRequestProxyEnabled->setChecked(loaded.values.request_proxy_enabled);
    if (m_cfgRequestProxyUrl != nullptr) m_cfgRequestProxyUrl->setText(text_from_utf8(loaded.values.request_proxy_url));
    if (m_cfgRequestProxyUrlRow != nullptr) m_cfgRequestProxyUrlRow->setVisible(loaded.values.request_proxy_enabled);
    if (m_cfgSslEnabled != nullptr) m_cfgSslEnabled->setChecked(loaded.values.ssl_enabled);
    if (m_cfgSslCertPath != nullptr) m_cfgSslCertPath->setText(text_from_utf8(loaded.values.ssl_cert_path));
    if (m_cfgSslKeyPath != nullptr) m_cfgSslKeyPath->setText(text_from_utf8(loaded.values.ssl_key_path));
    if (m_cfgSslCertRow != nullptr) m_cfgSslCertRow->setVisible(loaded.values.ssl_enabled);
    if (m_cfgSslKeyRow != nullptr) m_cfgSslKeyRow->setVisible(loaded.values.ssl_enabled);
    // 3. 安全与账号
    if (m_cfgWhitelistMode != nullptr) m_cfgWhitelistMode->setChecked(loaded.values.whitelist_mode);
    if (m_cfgEnableForwardedWhitelist != nullptr) {
        m_cfgEnableForwardedWhitelist->setChecked(loaded.values.enable_forwarded_whitelist);
    }
    if (m_cfgBasicAuthMode != nullptr) m_cfgBasicAuthMode->setChecked(loaded.values.basic_auth_mode);
    if (m_cfgBasicAuthUsername != nullptr) {
        m_cfgBasicAuthUsername->setText(text_from_utf8(loaded.values.basic_auth_username));
    }
    if (m_cfgBasicAuthPassword != nullptr) {
        m_cfgBasicAuthPassword->setText(text_from_utf8(loaded.values.basic_auth_password));
    }
    if (m_cfgBasicAuthUserRow != nullptr) m_cfgBasicAuthUserRow->setVisible(loaded.values.basic_auth_mode);
    if (m_cfgBasicAuthPassRow != nullptr) m_cfgBasicAuthPassRow->setVisible(loaded.values.basic_auth_mode);
    if (m_cfgEnableUserAccounts != nullptr) m_cfgEnableUserAccounts->setChecked(loaded.values.enable_user_accounts);
    if (m_cfgEnableDiscreetLogin != nullptr) m_cfgEnableDiscreetLogin->setChecked(loaded.values.enable_discreet_login);
    if (m_cfgSessionTimeout != nullptr) m_cfgSessionTimeout->setValue(loaded.values.session_timeout);
    if (m_cfgAllowKeysExposure != nullptr) m_cfgAllowKeysExposure->setChecked(loaded.values.allow_keys_exposure);
    // 4. 性能与缩略图
    if (m_cfgLazyLoadCharacters != nullptr) m_cfgLazyLoadCharacters->setChecked(loaded.values.lazy_load_characters);
    if (m_cfgUseDiskCache != nullptr) m_cfgUseDiskCache->setChecked(loaded.values.use_disk_cache);
    if (m_cfgMemoryCacheCapacity != nullptr) {
        m_cfgMemoryCacheCapacity->setText(text_from_utf8(loaded.values.memory_cache_capacity));
    }
    if (m_cfgRequestCompressionEnabled != nullptr) {
        m_cfgRequestCompressionEnabled->setChecked(loaded.values.request_compression_enabled);
    }
    if (m_cfgThumbnailsEnabled != nullptr) m_cfgThumbnailsEnabled->setChecked(loaded.values.thumbnails_enabled);
    if (m_cfgThumbnailsQuality != nullptr) m_cfgThumbnailsQuality->setValue(loaded.values.thumbnails_quality);
    if (m_cfgThumbnailsFormat != nullptr) {
        m_cfgThumbnailsFormat->setCurrentIndex(loaded.values.thumbnails_format == "png" ? 1 : 0);
    }
    if (m_cfgThumbnailsQualityRow != nullptr) m_cfgThumbnailsQualityRow->setVisible(loaded.values.thumbnails_enabled);
    if (m_cfgThumbnailsFormatRow != nullptr) m_cfgThumbnailsFormatRow->setVisible(loaded.values.thumbnails_enabled);
    // 5. 自动备份
    if (m_cfgAllowFullDataBackup != nullptr) m_cfgAllowFullDataBackup->setChecked(loaded.values.allow_full_data_backup);
    if (m_cfgNumberOfBackups != nullptr) m_cfgNumberOfBackups->setValue(loaded.values.number_of_backups);
    if (m_cfgChatBackupEnabled != nullptr) m_cfgChatBackupEnabled->setChecked(loaded.values.chat_backup_enabled);
    if (m_cfgChatBackupCheckIntegrity != nullptr) {
        m_cfgChatBackupCheckIntegrity->setChecked(loaded.values.chat_backup_check_integrity);
    }
    if (m_cfgChatBackupMaxTotal != nullptr) m_cfgChatBackupMaxTotal->setValue(loaded.values.chat_backup_max_total);
    // 6. AI 接口专项
    if (m_cfgClaudeSystemPromptCache != nullptr) {
        m_cfgClaudeSystemPromptCache->setChecked(loaded.values.claude_system_prompt_cache);
    }
    if (m_cfgClaudeCachingAtDepth != nullptr) m_cfgClaudeCachingAtDepth->setValue(loaded.values.claude_caching_at_depth);
    if (m_cfgClaudeExtendedTtl != nullptr) m_cfgClaudeExtendedTtl->setChecked(loaded.values.claude_extended_ttl);
    if (m_cfgClaudeAdaptiveThinking != nullptr) {
        m_cfgClaudeAdaptiveThinking->setChecked(loaded.values.claude_adaptive_thinking);
    }
    if (m_cfgGeminiApiVersion != nullptr) {
        m_cfgGeminiApiVersion->setCurrentIndex(loaded.values.gemini_api_version == "v1alpha" ? 1 : 0);
    }
    if (m_cfgGeminiThoughtSignatures != nullptr) {
        m_cfgGeminiThoughtSignatures->setChecked(loaded.values.gemini_thought_signatures);
    }
    if (m_cfgGeminiSystemPromptCache != nullptr) {
        m_cfgGeminiSystemPromptCache->setChecked(loaded.values.gemini_system_prompt_cache);
    }
    if (m_cfgOpenAiRandomizeUserId != nullptr) {
        m_cfgOpenAiRandomizeUserId->setChecked(loaded.values.openai_randomize_user_id);
    }
    if (m_cfgMistralEnablePrefix != nullptr) m_cfgMistralEnablePrefix->setChecked(loaded.values.mistral_enable_prefix);
    if (m_cfgOllamaKeepAlive != nullptr) m_cfgOllamaKeepAlive->setValue(loaded.values.ollama_keep_alive);
    // 7. 日志与系统
    if (m_cfgLoggingAccessLog != nullptr) m_cfgLoggingAccessLog->setChecked(loaded.values.logging_access_log);
    if (m_cfgLoggingMinLevel != nullptr) m_cfgLoggingMinLevel->setCurrentIndex(loaded.values.logging_min_level);
    if (m_cfgSkipContentCheck != nullptr) m_cfgSkipContentCheck->setChecked(loaded.values.skip_content_check);
    if (m_cfgEnableDownloadableTokenizers != nullptr) {
        m_cfgEnableDownloadableTokenizers->setChecked(loaded.values.enable_downloadable_tokenizers);
    }

    if (m_cfgRawEdit != nullptr) m_cfgRawEdit->setPlainText(text_from_utf8(loaded.raw_text));
}

void InstallPage::saveVisualConfig() {
    const std::filesystem::path path = activeConfigYamlPath();
    if (path.empty()) {
        ToastHost::show(this, QStringLiteral("无法保存"),
                        QStringLiteral("未检测到活动酒馆目录。"), ToastTone::kWarning);
        return;
    }
    TavernConfigValues updated;
    // 1. 扩展与插件
    updated.extensions_enabled = m_cfgExtensionsEnabled->isChecked();
    updated.extensions_auto_update = m_cfgExtensionsAutoUpdate->isChecked();
    updated.extensions_models_auto_download = m_cfgExtensionsModelsAutoDownload->isChecked();
    updated.enable_server_plugins = m_cfgEnableServerPlugins->isChecked();
    updated.enable_server_plugins_auto_update = m_cfgEnableServerPluginsAutoUpdate->isChecked();
    updated.git_backend = m_cfgGitBackend->currentIndex() == 1 ? "system"
                          : (m_cfgGitBackend->currentIndex() == 2 ? "builtin" : "auto");
    // 2. 访问与网络
    updated.port = m_cfgPort->value();
    updated.listen = m_cfgListen->isChecked();
    updated.browser_launch_enabled = m_cfgBrowserLaunchEnabled->isChecked();
    updated.enable_keep_alive = m_cfgEnableKeepAlive->isChecked();
    updated.enable_cors_proxy = m_cfgEnableCorsProxy->isChecked();
    updated.request_proxy_enabled = m_cfgRequestProxyEnabled->isChecked();
    updated.request_proxy_url = utf8_from_text(m_cfgRequestProxyUrl->text().trimmed());
    updated.ssl_enabled = m_cfgSslEnabled->isChecked();
    updated.ssl_cert_path = utf8_from_text(m_cfgSslCertPath->text().trimmed());
    updated.ssl_key_path = utf8_from_text(m_cfgSslKeyPath->text().trimmed());
    // 3. 安全与账号
    updated.whitelist_mode = m_cfgWhitelistMode->isChecked();
    updated.enable_forwarded_whitelist = m_cfgEnableForwardedWhitelist->isChecked();
    updated.basic_auth_mode = m_cfgBasicAuthMode->isChecked();
    updated.basic_auth_username = utf8_from_text(m_cfgBasicAuthUsername->text().trimmed());
    updated.basic_auth_password = utf8_from_text(m_cfgBasicAuthPassword->text());
    updated.enable_user_accounts = m_cfgEnableUserAccounts->isChecked();
    updated.enable_discreet_login = m_cfgEnableDiscreetLogin->isChecked();
    updated.session_timeout = m_cfgSessionTimeout->value();
    updated.allow_keys_exposure = m_cfgAllowKeysExposure->isChecked();
    // 4. 性能与缩略图
    updated.lazy_load_characters = m_cfgLazyLoadCharacters->isChecked();
    updated.use_disk_cache = m_cfgUseDiskCache->isChecked();
    updated.memory_cache_capacity = utf8_from_text(m_cfgMemoryCacheCapacity->text().trimmed());
    if (updated.memory_cache_capacity.empty()) updated.memory_cache_capacity = "100mb";
    updated.request_compression_enabled = m_cfgRequestCompressionEnabled->isChecked();
    updated.thumbnails_enabled = m_cfgThumbnailsEnabled->isChecked();
    updated.thumbnails_quality = m_cfgThumbnailsQuality->value();
    updated.thumbnails_format = (m_cfgThumbnailsFormat->currentIndex() == 1) ? "png" : "jpg";
    // 5. 自动备份
    updated.allow_full_data_backup = m_cfgAllowFullDataBackup->isChecked();
    updated.number_of_backups = m_cfgNumberOfBackups->value();
    updated.chat_backup_enabled = m_cfgChatBackupEnabled->isChecked();
    updated.chat_backup_check_integrity = m_cfgChatBackupCheckIntegrity->isChecked();
    updated.chat_backup_max_total = m_cfgChatBackupMaxTotal->value();
    // 6. AI 接口专项
    updated.claude_system_prompt_cache = m_cfgClaudeSystemPromptCache->isChecked();
    updated.claude_caching_at_depth = m_cfgClaudeCachingAtDepth->value();
    updated.claude_extended_ttl = m_cfgClaudeExtendedTtl->isChecked();
    updated.claude_adaptive_thinking = m_cfgClaudeAdaptiveThinking->isChecked();
    updated.gemini_api_version = (m_cfgGeminiApiVersion->currentIndex() == 1) ? "v1alpha" : "v1beta";
    updated.gemini_thought_signatures = m_cfgGeminiThoughtSignatures->isChecked();
    updated.gemini_system_prompt_cache = m_cfgGeminiSystemPromptCache->isChecked();
    updated.openai_randomize_user_id = m_cfgOpenAiRandomizeUserId->isChecked();
    updated.mistral_enable_prefix = m_cfgMistralEnablePrefix->isChecked();
    updated.ollama_keep_alive = m_cfgOllamaKeepAlive->value();
    // 7. 日志与系统
    updated.logging_access_log = m_cfgLoggingAccessLog->isChecked();
    updated.logging_min_level = m_cfgLoggingMinLevel->currentIndex();
    updated.skip_content_check = m_cfgSkipContentCheck->isChecked();
    updated.enable_downloadable_tokenizers = m_cfgEnableDownloadableTokenizers->isChecked();

    std::string err;
    if (!save_tavern_config(path, m_cfgBaseline, updated, &err)) {
        ToastHost::show(this, QStringLiteral("保存配置失败"),
                        text_from_utf8(err), ToastTone::kDanger);
        return;
    }
    loadConfigIntoUi();
    const bool runningNow = m_runner != nullptr && m_runner->status().process_live;
    if (m_cfgRestartBanner != nullptr) {
        m_cfgRestartBanner->setVisible(runningNow);
    }
    ToastHost::show(this, QStringLiteral("酒馆配置已保存"),
                    runningNow ? QStringLiteral("已自动备份 config.yaml.bak，重启酒馆后生效。")
                               : QStringLiteral("已自动备份 config.yaml.bak。"),
                    ToastTone::kSuccess);
}

void InstallPage::saveRawConfig() {
    const std::filesystem::path path = activeConfigYamlPath();
    if (path.empty() || m_cfgRawEdit == nullptr) {
        ToastHost::show(this, QStringLiteral("无法保存"),
                        QStringLiteral("未检测到活动酒馆目录。"), ToastTone::kWarning);
        return;
    }
    std::string err;
    if (!save_tavern_config_raw(path, utf8_from_text(m_cfgRawEdit->toPlainText()), &err)) {
        ToastHost::show(this, QStringLiteral("原始 YAML 保存失败"),
                        text_from_utf8(err), ToastTone::kDanger);
        return;
    }
    loadConfigIntoUi();
    const bool runningNow = m_runner != nullptr && m_runner->status().process_live;
    if (m_cfgRestartBanner != nullptr) {
        m_cfgRestartBanner->setVisible(runningNow);
    }
    ToastHost::show(this, QStringLiteral("原始 config.yaml 已保存"),
                    runningNow ? QStringLiteral("已自动备份 config.yaml.bak，重启酒馆后生效。")
                               : QStringLiteral("已自动备份 config.yaml.bak。"),
                    ToastTone::kSuccess);
}

void InstallPage::triggerRestartAfterConfig() {
    if (m_runner == nullptr) return;
    if (!m_runner->status().process_live) {
        m_runner->request_start(false);
        if (m_cfgRestartBanner != nullptr) m_cfgRestartBanner->hide();
        ToastHost::show(this, QStringLiteral("正在启动酒馆"), QString(), ToastTone::kInfo);
        return;
    }
    m_restartingAfterConfig = true;
    if (m_cfgRestartButton != nullptr) {
        m_cfgRestartButton->setEnabled(false);
        m_cfgRestartButton->setSpinning(true);
        m_cfgRestartButton->setText(QStringLiteral("正在重启…"));
    }
    if (!m_runner->request_stop(false)) {
        m_restartingAfterConfig = false;
        if (m_cfgRestartButton != nullptr) {
            m_cfgRestartButton->setEnabled(true);
            m_cfgRestartButton->setSpinning(false);
            m_cfgRestartButton->setText(QStringLiteral("重启酒馆以生效"));
        }
        ToastHost::show(this, QStringLiteral("无法重启酒馆"),
                        QStringLiteral("请先在主页手动停止后再启动。"), ToastTone::kWarning);
    }
}

void InstallPage::buildReconfigureCard(QWidget* container, QVBoxLayout* content) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* card = new Card(container);
    auto* body = card->body();
    m_reconfigureCard = card;

    auto* headerRow = new QWidget(card);
    auto* headerLayout = new QHBoxLayout(headerRow);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(theme.scaled(t.spaceSm));
    m_reconfigureTitle = new Label(QStringLiteral("配置酒馆"), TextRole::kTitle, headerRow);
    headerLayout->addWidget(m_reconfigureTitle);
    headerLayout->addStretch(1);
    m_detectionPill = new StatusPill(headerRow);
    headerLayout->addWidget(m_detectionPill, 0, Qt::AlignVCenter);
    body->addWidget(headerRow);

    // Three install / replace choices: take over an existing folder, fresh install
    // from official ST, or import from a .stsync.zip backup package.
    m_modeBox = new QComboBox(card);
    m_modeBox->addItem(QStringLiteral("导入已有目录"));
    m_modeBox->addItem(QStringLiteral("全新安装官方 ST"));
    m_modeBox->addItem(QStringLiteral("从备份包导入（.stsync.zip）"));
    connect(m_modeBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (m_pathField != nullptr) m_pathField->clearError();
        if (m_archiveField != nullptr) m_archiveField->clearError();
        updateSourceVisibility();
        refresh();
    });
    m_modeField = new FormField(QStringLiteral("配置方式"), m_modeBox, card);
    body->addWidget(m_modeField);

    m_archiveEdit = new QLineEdit(card);
    m_archiveEdit->setPlaceholderText(QStringLiteral("选择 .stsync.zip 备份包"));
    m_archiveEdit->setAccessibleName(QStringLiteral("备份包文件"));
    connect(m_archiveEdit, &QLineEdit::editingFinished, this, &InstallPage::inspectSelectedArchive);
    auto* archiveRow = new QWidget(card);
    auto* archiveLayout = new QHBoxLayout(archiveRow);
    archiveLayout->setContentsMargins(0, 0, 0, 0);
    archiveLayout->setSpacing(theme.scaled(t.spaceSm));
    archiveLayout->addWidget(m_archiveEdit, 1);
    m_chooseArchiveButton->setParent(archiveRow);
    archiveLayout->addWidget(m_chooseArchiveButton);
    m_archiveField = new FormField(QStringLiteral("备份包"), archiveRow, card);
    m_archiveField->setErrorTarget(m_archiveEdit);
    m_archiveField->hide();
    body->addWidget(m_archiveField);

    m_archiveMetaLabel = new Label(QString(), TextRole::kSecondary, card);
    m_archiveMetaLabel->setWordWrap(true);
    m_archiveMetaLabel->hide();
    body->addWidget(m_archiveMetaLabel);

    m_pathEdit = new QLineEdit(card);
    m_pathEdit->setPlaceholderText(QStringLiteral("选择酒馆目录或安装位置"));
    m_pathEdit->setAccessibleName(QStringLiteral("酒馆目录"));
    connect(m_pathEdit, &QLineEdit::textEdited, this, [this] { refresh(); });
    auto* pathRow = new QWidget(card);
    auto* pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(theme.scaled(t.spaceSm));
    pathLayout->addWidget(m_pathEdit, 1);
    m_chooseButton->setParent(pathRow);
    pathLayout->addWidget(m_chooseButton);
    m_pathField = new FormField(QStringLiteral("目录"), pathRow, card);
    m_pathField->setErrorTarget(m_pathEdit);
    body->addWidget(m_pathField);

    m_branchEdit = new QLineEdit(card);
    m_branchEdit->setText(QStringLiteral("release"));
    m_branchEdit->setAccessibleName(QStringLiteral("分支"));
    connect(m_branchEdit, &QLineEdit::textEdited, this, [this] { refresh(); });
    m_branchField = new FormField(QStringLiteral("分支"), m_branchEdit, card);
    body->addWidget(m_branchField);

    m_networkSummaryRow = new QWidget(card);
    auto* netLayout = new QHBoxLayout(m_networkSummaryRow);
    netLayout->setContentsMargins(0, 0, 0, 0);
    netLayout->setSpacing(theme.scaled(t.spaceSm));
    m_reconfigureNetworkValue = new Label(QString(), TextRole::kSecondary, m_networkSummaryRow);
    netLayout->addWidget(infoRow(QStringLiteral("网络与镜像"), m_reconfigureNetworkValue, m_networkSummaryRow), 1);
    auto* netBtn = new Button(QStringLiteral("网络设置"), m_networkSummaryRow);
    netBtn->setVariant(Button::Variant::kGhost);
    netBtn->setIcon(Icon::kArrowRight);
    netBtn->setCompact(true);
    connect(netBtn, &QAbstractButton::clicked, this, &InstallPage::networkSettingsRequested);
    netLayout->addWidget(netBtn, 0, Qt::AlignBottom);
    body->addWidget(m_networkSummaryRow);

    body->addWidget(new Divider(card));

    auto* actions = new QWidget(card);
    auto* actionsLayout = new FlowLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->setSpacing(theme.scaled(t.spaceMd));
    m_installButton->setParent(actions);
    m_cancelButton->setParent(actions);
    m_cancelReconfigureButton = new Button(QStringLiteral("返回"), actions);
    m_cancelReconfigureButton->setVariant(Button::Variant::kSecondary);
    connect(m_cancelReconfigureButton, &QAbstractButton::clicked, this, [this] {
        m_reconfigureMode = false;
        m_pathField->clearError();
        m_blockers->hide();
        refresh();
    });

    actionsLayout->addWidget(m_installButton);
    actionsLayout->addWidget(m_cancelButton);
    actionsLayout->addWidget(m_cancelReconfigureButton);
    body->addWidget(actions);

    content->insertWidget(qMax(0, content->count() - 1), card);
}

QString InstallPage::pageSubtitle() const {
    return QString();
}

void InstallPage::activate() {
    refreshRuntimeTools();
    refresh();
}

InstallSource InstallPage::selectedSource() const {
    return m_modeBox->currentIndex() == 1 ? InstallSource::kOfficialGit
                                          : InstallSource::kExistingDirectory;
}

bool InstallPage::isArchiveMode() const {
    return m_modeBox != nullptr && m_modeBox->currentIndex() == 2;
}

bool InstallPage::isLockedView() const {
    const bool hasActive = !m_profile.data_space_root.empty() && m_profile.active_instance() != nullptr;
    return hasActive && !m_reconfigureMode && !m_firstInstallPending && !m_recoveryRequest.has_value();
}

void InstallPage::updateSourceVisibility() {
    const bool isArchive = isArchiveMode();
    const bool isFreshOfficial = !isArchive && selectedSource() == InstallSource::kOfficialGit;
    if (m_archiveField != nullptr) {
        m_archiveField->setVisible(isArchive);
    }
    if (m_archiveMetaLabel != nullptr) {
        m_archiveMetaLabel->setVisible(isArchive && !m_archiveMetaLabel->text().isEmpty());
    }
    m_branchField->setVisible(isFreshOfficial);
    m_networkSummaryRow->setVisible(isFreshOfficial);

    const QString defaultRoot = QDir::toNativeSeparators(default_tavern_install_root());
    if (isArchive) {
        const bool dataOnlyWithActive = m_archiveInfo.valid &&
                                        m_archiveInfo.layout == QLatin1String("data-only") &&
                                        inspect_active_instance(m_profile).valid;
        m_pathEdit->setPlaceholderText(
            dataOnlyWithActive ? QStringLiteral("留空默认导入到当前酒馆的 data 目录")
                               : QStringLiteral("留空默认安装到软件目录（%1）").arg(defaultRoot));
        m_pathEdit->setToolTip(defaultRoot);
    } else if (isFreshOfficial) {
        m_pathEdit->setPlaceholderText(
            QStringLiteral("留空默认安装到软件目录（%1）").arg(defaultRoot));
        m_pathEdit->setToolTip(defaultRoot);
    } else {
        m_pathEdit->setPlaceholderText(QStringLiteral("选择已有的酒馆目录"));
        m_pathEdit->setToolTip(QString());
    }
}

void InstallPage::chooseArchiveFile() {
    const QString chosen = QFileDialog::getOpenFileName(
        this, QStringLiteral("选择 ST-Sync 备份包"),
        m_archiveEdit->text().trimmed().isEmpty()
            ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
            : QFileInfo(m_archiveEdit->text().trimmed()).absolutePath(),
        QStringLiteral("ST-Sync 备份包 (*.stsync.zip *.zip);;所有文件 (*)"));
    if (chosen.isEmpty()) {
        return;
    }
    m_archiveEdit->setText(QDir::toNativeSeparators(chosen));
    if (m_archiveField != nullptr) m_archiveField->clearError();
    inspectSelectedArchive();
    refresh();
}

void InstallPage::inspectSelectedArchive() {
    m_archiveInfo = ArchiveManifestInfo{};
    if (m_archiveEdit == nullptr || m_archiveMetaLabel == nullptr) return;
    const QString path = m_archiveEdit->text().trimmed();
    if (path.isEmpty()) {
        m_archiveMetaLabel->clear();
        m_archiveMetaLabel->hide();
        return;
    }
    if (!QFileInfo::exists(path)) {
        m_archiveInfo.error = QStringLiteral("所选备份包文件不存在。");
        m_archiveMetaLabel->setRole(TextRole::kDanger);
        m_archiveMetaLabel->setText(m_archiveInfo.error);
        m_archiveMetaLabel->show();
        return;
    }
    m_archiveInfo = inspect_stsync_archive(path);
    if (!m_archiveInfo.valid) {
        m_archiveMetaLabel->setRole(TextRole::kDanger);
        m_archiveMetaLabel->setText(m_archiveInfo.error.isEmpty()
                                        ? QStringLiteral("无法识别该备份包，请确认选择了标准的 .stsync.zip 文件。")
                                        : m_archiveInfo.error);
        m_archiveMetaLabel->show();
        return;
    }
    const QString layoutLabel = m_archiveInfo.layout == QLatin1String("data-only")
                                    ? QStringLiteral("仅用户资料（data）")
                                    : QStringLiteral("完整备份（酒馆与附加目录）");
    QStringList parts;
    parts.append(layoutLabel);
    if (!m_archiveInfo.tavernVersion.isEmpty()) {
        parts.append(QStringLiteral("版本 %1").arg(m_archiveInfo.tavernVersion));
    }
    if (!m_archiveInfo.sourceDevice.isEmpty()) {
        parts.append(QStringLiteral("来自 %1").arg(m_archiveInfo.sourceDevice));
    }
    m_archiveMetaLabel->setRole(TextRole::kSecondary);
    m_archiveMetaLabel->setText(parts.join(QStringLiteral(" / ")));
    m_archiveMetaLabel->show();
}

void InstallPage::chooseFolder() {
    const QString chosen = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择酒馆目录"), m_pathEdit->text(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (chosen.isEmpty()) {
        return;
    }
    m_pathEdit->setText(QDir::toNativeSeparators(chosen));
    m_pathField->clearError();
    refresh();
}

void InstallPage::setProfile(const Profile& profile) {
    m_profile = profile;
    if (!m_running && m_profile.active_instance() != nullptr && !m_profile.data_space_root.empty()) {
        const QString instDir = QDir::toNativeSeparators(text_from_utf8(
            resolve_relative(m_profile.data_space_root, m_profile.active_instance()->relative_path)));
        if (m_pathEdit->text().trimmed().isEmpty()) {
            m_pathEdit->setText(instDir);
        }
    }
    refresh();
}

void InstallPage::beginFirstInstall(const QString& data_space_root) {
    m_firstInstallPending = true;
    m_reconfigureMode = true;
    m_pathEdit->setText(QDir::toNativeSeparators(QDir::cleanPath(data_space_root)));
    m_modeBox->setCurrentIndex(1);
    refresh();
}

void InstallPage::beginPeerInstall(const QString& instance_directory) {
    m_firstInstallPending = true;
    m_reconfigureMode = true;
    m_pathEdit->setText(QDir::toNativeSeparators(QDir::cleanPath(instance_directory)));
    m_modeBox->setCurrentIndex(0);
    refresh();
}

void InstallPage::beginArchiveInstall(const QString& archive_file, const QString& install_root) {
    if (!AppSettings::instance().onboardingCompleted()) {
        m_firstInstallPending = true;
    }
    m_reconfigureMode = true;
    m_modeBox->setCurrentIndex(2);
    m_archiveEdit->setText(archive_file.trimmed().isEmpty()
                               ? QString()
                               : QDir::toNativeSeparators(QDir::cleanPath(archive_file.trimmed())));
    m_pathEdit->setText(install_root.trimmed().isEmpty()
                            ? QString()
                            : QDir::toNativeSeparators(QDir::cleanPath(install_root.trimmed())));
    if (m_pathField != nullptr) m_pathField->clearError();
    if (m_archiveField != nullptr) m_archiveField->clearError();
    m_blockers->hide();
    inspectSelectedArchive();
    refresh();
}

void InstallPage::beginUpdateExisting() {
    // Return to the locked view of the active instance so the user sees the
    // detected management mode (ST-Launcher vs standard ST) and one-click Update.
    m_reconfigureMode = false;
    m_pathField->clearError();
    refresh();
}

void InstallPage::beginReconfigure() {
    m_reconfigureMode = true;
    m_modeBox->setCurrentIndex(0);
    m_pathEdit->clear();
    m_pathField->clearError();
    m_blockers->hide();
    refresh();
}

void InstallPage::confirmFirstInstallProfileStored(bool stored, const QString& error) {
    if (!stored) {
        m_resultText->setText(QStringLiteral("操作已完成，但目录档案未能保存：%1")
                                  .arg(error.isEmpty() ? QStringLiteral("未知保存错误") : error));
        m_resultText->show();
        return;
    }
    if (m_installAwaitingProfileSave && m_install != nullptr) {
        QString journal_error;
        if (!m_install->acknowledge_profile_saved(&journal_error)) {
            m_resultText->setText(journal_error);
            m_resultText->show();
        }
    }
    if (m_installAwaitingProfileSave) m_recoveryRequest.reset();
    m_installAwaitingProfileSave = false;
    m_reconfigureMode = false;
    if (m_firstInstallPending) {
        m_firstInstallPending = false;
        AppSettings::instance().setOnboardingCompleted(true);
    }
    refresh();
}

void InstallPage::setControllers(TaskController* tasks, InstallController* install) {
    m_tasks = tasks;
    if (m_install == install) {
        return;
    }
    if (m_install != nullptr) {
        disconnect(m_install, nullptr, this, nullptr);
    }
    m_install = install;
    if (m_install != nullptr) {
        QString recovery_error;
        m_recoveryRequest = m_install->pending_request(&recovery_error);
        if (m_recoveryRequest) {
            m_firstInstallPending = !AppSettings::instance().onboardingCompleted();
            m_reconfigureMode = true;
            const auto& r = *m_recoveryRequest;
            m_modeBox->setCurrentIndex(r.source == InstallSource::kExistingDirectory ? 0 : 1);
            const auto root = r.source == InstallSource::kExistingDirectory ? r.instance_directory
                                                                            : r.data_space_root;
            m_pathEdit->setText(QDir::toNativeSeparators(text_from_utf8(path_to_utf8(root))));
            m_branchEdit->setText(text_from_utf8(r.branch));
            m_resultText->setText(QStringLiteral("发现上次未完成的安装或更新，核对后可继续执行。"));
            m_resultText->show();
        } else if (!recovery_error.isEmpty()) {
            m_resultText->setText(recovery_error);
            m_resultText->show();
        }
        connect(m_install, &InstallController::stage_detail, this,
                [this](const QString& stage_id, const QString& detail) {
                    showStageDetail(stage_id, detail);
                });
        connect(m_install, &InstallController::running_changed, this, [this](bool running) {
            m_running = running;
            refresh();
        });
        connect(m_install, &InstallController::finished, this,
                [this](const InstallOutcome& outcome) {
                    handleFinished(outcome.ok, outcome.cancelled, outcome.error, outcome.failed_stage,
                                   outcome.instance, outcome.commit, outcome.version,
                                   outcome.dependencies_ready);
                });
    }
    refresh();
}

void InstallPage::setRunner(TavernRunner* runner) {
    if (m_runner == runner) return;
    if (m_runner) disconnect(m_runner, nullptr, this, nullptr);
    m_runner = runner;
    if (m_runner) {
        connect(m_runner, &TavernRunner::state_changed, this, [this](const TavernStatus& status) {
            if (m_restartingAfterConfig && !status.process_live && !m_runner->stop_pending() && !m_closing) {
                m_restartingAfterConfig = false;
                if (m_cfgRestartButton != nullptr) {
                    m_cfgRestartButton->setEnabled(true);
                    m_cfgRestartButton->setSpinning(false);
                    m_cfgRestartButton->setText(QStringLiteral("重启酒馆以生效"));
                }
                if (m_cfgRestartBanner != nullptr) {
                    m_cfgRestartBanner->hide();
                }
                m_runner->request_start(false);
                ToastHost::show(this, QStringLiteral("正在重新启动酒馆"),
                                QStringLiteral("新配置将在启动完成后生效。"), ToastTone::kInfo);
                return;
            }
            if (!m_waitingForStop || status.process_live || m_runner->stop_pending() || m_closing) return;
            const auto request = *m_waitingForStop;
            const QString root = m_waitingRoot;
            m_waitingForStop.reset();
            m_waitingRoot.clear();
            if (m_runner->status().intent_version != m_maintenanceIntentVersion) {
                if (m_maintenanceHeld) m_runner->set_maintenance(false);
                m_maintenanceHeld = false;
                m_serviceWasRunning = false;
                m_running = false;
                refresh();
                return;
            }
            startPreparedInstall(request, root);
        });
        connect(m_runner, &TavernRunner::attention_required, this, [this](const QString& detail) {
            if (!m_waitingForStop) return;
            m_waitingForStop.reset();
            m_waitingRoot.clear();
            if (m_maintenanceHeld) m_runner->set_maintenance(false);
            m_maintenanceHeld = false;
            m_serviceWasRunning = false;
            m_running = false;
            m_resultText->setText(QStringLiteral("无法先停止正在运行的酒馆：%1").arg(detail));
            m_resultText->show();
            ToastHost::show(this, QStringLiteral("更新已中止"), detail, ToastTone::kWarning);
            refresh();
        });
    }
}

void InstallPage::cancelForWindowClose() {
    m_closing = true;
    m_waitingForStop.reset();
    m_waitingRoot.clear();
    m_serviceWasRunning = false;
    m_running = m_install && m_install->running();
    if (!m_running && m_maintenanceHeld && m_runner) {
        m_runner->set_maintenance(false);
        m_maintenanceHeld = false;
    }
    if (m_install && m_install->running()) {
        m_install->cancel();
    }
    refresh();
}

QString InstallPage::restoreServiceAfterMaintenance(bool updateSucceeded) {
    if (!m_serviceWasRunning) return {};
    m_serviceWasRunning = false;
    if (m_closing || !m_runner) return {};
    if (m_runner->status().intent_version != m_maintenanceIntentVersion) {
        return {};
    }
    if (updateSucceeded && m_runner->request_start(true)) {
        return QStringLiteral("已自动恢复酒馆运行。");
    }
    return QStringLiteral("请手动重新启动酒馆。");
}

void InstallPage::setBlockers(const InstallPlan& plan) {
    m_blockedCount = 0;
    QStringList lines;
    for (const InstallBlocker& blocker : plan.blockers) {
        if (blocker.requirement == ToolRequirement::kRequired) {
            ++m_blockedCount;
        }
        lines.append(text_from_utf8(blocker.detail));
    }
    m_blockersText = lines.join(QLatin1Char('\n'));
    m_blockers->setText(m_blockersText);
    m_blockers->setVisible(!m_blockersText.isEmpty());
    m_planSummary = plan.ok() ? QStringLiteral("共 %1 个阶段").arg(plan.steps.size())
                              : QStringLiteral("%1 项阻塞").arg(m_blockedCount);
}

void InstallPage::resetStepStates() {
    m_activeStep = -1;
    m_failedStage = -1;
    m_resumableStage = -1;
}

void InstallPage::setStepState(int index, TaskStageState state, const QString& detail) {
    if (index < 0 || index >= m_steps.size()) {
        return;
    }
    Q_UNUSED(state);
    Q_UNUSED(detail);
}

int InstallPage::index_for_stage_id(const QString& stage_id) const {
    const std::string wanted = utf8_from_text(stage_id);
    for (int index = 0; index < m_steps.size(); ++index) {
        if (wanted == to_string(m_steps[index].stage)) {
            return index;
        }
    }
    return -1;
}

void InstallPage::showStageDetail(const QString& stage_id, const QString& detail) {
    const int index = index_for_stage_id(stage_id);
    if (index < 0) {
        return;
    }
    m_activeStep = index;
    setStepState(index, TaskStageState::kRunning, detail);
}

void InstallPage::startLockedUpdate() {
    if (m_running || m_closing) return;
    const ActiveInstanceInfo activeInfo = inspect_active_instance(m_profile);
    const TavernInstance* active = m_profile.active_instance();
    if (!activeInfo.valid || active == nullptr) {
        beginReconfigure();
        return;
    }

    m_resultText->clear();
    m_resultText->hide();
    m_blockers->hide();
    m_failedStage = -1;
    m_resumableStage = -1;

    InstallRequest request;
    request.instance_id = active->instance_id;
    request.instance_directory = path_from_utf8(utf8_from_text(activeInfo.instanceDir));
    request.data_space_root = path_from_utf8(utf8_from_text(activeInfo.dataSpaceRoot));
    request.branch = utf8_from_text(activeInfo.branch);
    request.entry_relative_path =
        active->entry_relative_path.empty() ? std::string("server.js") : active->entry_relative_path;

    if (activeInfo.isLauncherManaged) {
        request.source = InstallSource::kLauncherInstall;
        request.install_launcher = true;
        request.launcher_directory = path_from_utf8(utf8_from_text(activeInfo.launcherDir));
        // Builtin Gitee mirror is only verified for SillyTavern itself; for ST-Launcher
        // updates, use the official source unless a custom repository is explicitly set.
        apply_global_network_settings(&request, false);
    } else {
        request.source = InstallSource::kOfficialGit;
        apply_global_network_settings(&request, true);
    }

    if (m_install == nullptr) {
        ToastHost::show(this, QStringLiteral("无法更新"), QStringLiteral("服务尚未就绪，请重启应用后再试。"),
                        ToastTone::kWarning);
        return;
    }

    const InstallTools tools = locate_install_tools(request);
#ifdef Q_OS_WIN
    if (!tools.git.ok() || !tools.node.ok() || !tools.npm.ok()) {
        const auto answer = QMessageBox::question(
            this, QStringLiteral("安装缺少的组件？"),
            QStringLiteral("缺少必要的运行组件（Git / Node.js），是否自动下载安装？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        request.prepare_missing_tools = answer == QMessageBox::Yes;
    }
#endif

    const bool existing_repository =
        QFileInfo(QDir(activeInfo.instanceDir).filePath(QStringLiteral(".git"))).isDir();
    if (!existing_repository) {
        const QString msg = QStringLiteral("当前酒馆目录不含 Git 仓库（.git），无法自动拉取更新。");
        m_blockers->setText(msg);
        m_blockers->show();
        ToastHost::show(this, QStringLiteral("无法自动更新"), msg, ToastTone::kWarning);
        return;
    }

    const bool dependencies_present = has_dependency_tree(request.instance_directory);
    m_plan = plan_install(request, tools, existing_repository, dependencies_present);
    setBlockers(m_plan);
    if (!m_plan.ok()) {
        ToastHost::show(this, QStringLiteral("更新受阻"), m_blockersText, ToastTone::kWarning);
        return;
    }

    resetStepStates();
    if (m_runner && m_runner->status().process_live) {
        m_serviceWasRunning = true;
        m_runner->set_maintenance(true);
        m_maintenanceHeld = true;
        if (!m_runner->request_stop(false)) {
            m_runner->set_maintenance(false);
            m_maintenanceHeld = false;
            m_serviceWasRunning = false;
            ToastHost::show(this, QStringLiteral("无法停止酒馆"),
                            QStringLiteral("请先手动停止酒馆后再更新。"), ToastTone::kWarning);
            return;
        }
        m_maintenanceIntentVersion = m_runner->status().intent_version;
        m_waitingForStop = request;
        m_waitingRoot = activeInfo.dataSpaceRoot;
        m_running = true;
        refresh();
        return;
    }

    startPreparedInstall(request, activeInfo.dataSpaceRoot);
}

void InstallPage::startInstall() {
    if (m_running || m_closing) return;
    if (isLockedView()) {
        startLockedUpdate();
        return;
    }
    if (isArchiveMode()) {
        startArchiveImport();
        return;
    }
    if (m_recoveryRequest &&
        (!m_recoveryRequest->git_mirror_prefix.empty() ||
         (!m_recoveryRequest->mirror_url.empty() &&
          m_recoveryRequest->mirror_url != kBuiltinGitMirror))) {
        m_resultText->setText(QStringLiteral(
            "旧任务使用自填镜像地址，任务记录与原地址已保留。请先在设置中调整酒馆源码源后再试。"));
        m_resultText->show();
        refresh();
        return;
    }

    m_pathField->clearError();
    m_resultText->clear();
    m_resultText->hide();
    m_blockers->hide();
    m_failedStage = -1;
    m_resumableStage = -1;

    QString typed = m_pathEdit->text().trimmed();
    if (typed.isEmpty()) {
        if (selectedSource() == InstallSource::kOfficialGit) {
            typed = QDir::toNativeSeparators(default_tavern_install_root());
            QDir().mkpath(typed);
        } else {
            m_pathField->setError(QStringLiteral("请先选择目录。"));
            m_pathEdit->setFocus();
            return;
        }
    }
    const QFileInfo info(typed);
    if (selectedSource() == InstallSource::kExistingDirectory && !info.isDir()) {
        m_pathField->setError(QStringLiteral("所选路径不是有效目录：%1").arg(typed));
        m_pathEdit->setFocus();
        return;
    }
    if (selectedSource() == InstallSource::kOfficialGit) {
        if (!info.exists()) {
            QDir().mkpath(typed);
        }
        const QString writable_root = QFileInfo::exists(typed) ? typed : info.absolutePath();
        if (!QFileInfo(writable_root).isWritable()) {
            m_pathField->setError(
                QStringLiteral("安装位置不可写：%1").arg(writable_root));
            m_pathEdit->setFocus();
            return;
        }
    }

    const TavernInstance* active = m_profile.active_instance();
    const QString native_root = QDir::toNativeSeparators(QDir::cleanPath(typed));
    InstallRequest request;
    request.source = selectedSource();
    request.branch = m_branchEdit->text().trimmed().isEmpty()
                         ? std::string("release")
                         : utf8_from_text(m_branchEdit->text().trimmed());
    request.entry_relative_path = std::string("server.js");

    if (request.source == InstallSource::kExistingDirectory) {
        const TavernDetection detected =
            detect_tavern_directory(path_from_utf8(utf8_from_text(native_root)));
        if (!detected.valid) {
            const QString msg = QStringLiteral("未在所选目录找到酒馆程序（缺少 server.js / package.json）。");
            m_pathField->setError(msg);
            m_pathEdit->setFocus();
            ToastHost::show(this, QStringLiteral("目录无效"), msg, ToastTone::kWarning);
            return;
        }
        request.instance_directory = detected.instance_directory;
        request.data_space_root = detected.data_space_root;
        if (detected.is_launcher_managed) {
            request.launcher_directory = detected.launcher_directory;
        }
        request.repository_url = "https://github.com/SillyTavern/SillyTavern";
        request.proxy = utf8_from_text(AppSettings::instance().proxy().trimmed());
        const QString npmReg = AppSettings::instance().npmRegistry().trimmed();
        if (!npmReg.isEmpty()) {
            request.npm_registry = utf8_from_text(npmReg);
        }
        m_pathEdit->setText(
            QDir::toNativeSeparators(text_from_utf8(path_to_utf8(detected.instance_directory))));
    } else {
        // Fresh installation ONLY fetches official SillyTavern (never ST-Launcher).
        apply_global_network_settings(&request, true);
        request.data_space_root = path_from_utf8(utf8_from_text(native_root));
        request.instance_directory =
            path_from_utf8(utf8_from_text(QDir::toNativeSeparators(
                QDir(native_root).filePath(QStringLiteral("SillyTavern")))));

        std::error_code dir_error;
        if (std::filesystem::is_directory(request.instance_directory, dir_error) && !dir_error) {
            std::error_code it_error;
            std::filesystem::directory_iterator it(request.instance_directory, it_error);
            if (it_error || it != std::filesystem::directory_iterator{}) {
                const QString msg = QStringLiteral(
                    "目标位置已存在非空的 SillyTavern 目录。如需接管已有酒馆，请切换到「接管已有目录」。");
                m_pathField->setError(msg);
                m_pathEdit->setFocus();
                ToastHost::show(this, QStringLiteral("目录非空"), msg, ToastTone::kWarning);
                return;
            }
        }
    }

    const QString relative_root =
        QDir::toNativeSeparators(text_from_utf8(path_to_utf8(request.data_space_root)));
    bool updates_active_instance = false;
    if (active != nullptr && !active->relative_path.empty()) {
        const QString active_path = QDir::cleanPath(QFileInfo(QDir::toNativeSeparators(
            text_from_utf8(resolve_relative(m_profile.data_space_root, active->relative_path))))
                                                        .absoluteFilePath());
        const QString request_path = QDir::cleanPath(QFileInfo(QDir::toNativeSeparators(
            text_from_utf8(path_to_utf8(request.instance_directory))))
                                                         .absoluteFilePath());
#if defined(Q_OS_WIN)
        updates_active_instance = QString::compare(active_path, request_path, Qt::CaseInsensitive) == 0;
#else
        updates_active_instance = active_path == request_path;
#endif
    }
    if (updates_active_instance) {
        request.instance_id = active->instance_id;
    } else {
        request.instance_id = utf8_from_text(stable_id(
            QStringLiteral("instance-"),
            relative_root + QLatin1Char('|') + text_from_utf8(path_to_utf8(request.instance_directory))));
    }

    if (m_recoveryRequest && request.source == m_recoveryRequest->source &&
        request.data_space_root.lexically_normal() == m_recoveryRequest->data_space_root.lexically_normal() &&
        (request.source != InstallSource::kExistingDirectory ||
         request.instance_directory.lexically_normal() ==
             m_recoveryRequest->instance_directory.lexically_normal())) {
        request.instance_id = m_recoveryRequest->instance_id;
        request.instance_directory = m_recoveryRequest->instance_directory;
        request.entry_relative_path = m_recoveryRequest->entry_relative_path;
        request.launcher_directory = m_recoveryRequest->launcher_directory;
        request.install_launcher = m_recoveryRequest->install_launcher;
        request.launcher_repository_url = m_recoveryRequest->launcher_repository_url;
        request.npm_registry = m_recoveryRequest->npm_registry;
    }

    if (m_install == nullptr) {
        ToastHost::show(this, QStringLiteral("无法执行"), QStringLiteral("服务尚未就绪，请重启应用后再试。"),
                        ToastTone::kWarning);
        return;
    }

    const InstallTools tools = locate_install_tools(request);
#ifdef Q_OS_WIN
    const bool missing_git = !tools.git.ok() && request.source != InstallSource::kExistingDirectory;
    if (missing_git || !tools.node.ok() || !tools.npm.ok()) {
        const auto answer = QMessageBox::question(
            this, QStringLiteral("安装缺少的组件？"),
            QStringLiteral("缺少必要的运行组件（Git / Node.js），是否自动下载安装？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        request.prepare_missing_tools = answer == QMessageBox::Yes;
    }
#endif

    const bool existing_repository = QFileInfo(
        QDir::toNativeSeparators(text_from_utf8(path_to_utf8(request.instance_directory))) +
        QStringLiteral("/.git")).exists();
    const bool dependencies_present = has_dependency_tree(request.instance_directory);
    m_plan = plan_install(request, tools, existing_repository, dependencies_present);
    setBlockers(m_plan);
    if (!m_plan.ok()) {
        ToastHost::show(this, QStringLiteral("无法开始"), m_blockersText, ToastTone::kWarning);
        return;
    }

    resetStepStates();
    if (m_runner && m_runner->status().process_live && updates_active_instance) {
        m_serviceWasRunning = true;
        m_runner->set_maintenance(true);
        m_maintenanceHeld = true;
        if (!m_runner->request_stop(false)) {
            m_runner->set_maintenance(false);
            m_maintenanceHeld = false;
            m_serviceWasRunning = false;
            ToastHost::show(this, QStringLiteral("无法停止酒馆"),
                            QStringLiteral("请先手动停止酒馆后再操作。"), ToastTone::kWarning);
            return;
        }
        m_maintenanceIntentVersion = m_runner->status().intent_version;
        m_waitingForStop = request;
        m_waitingRoot = native_root;
        m_running = true;
        refresh();
        return;
    }

    startPreparedInstall(request, native_root);
}

void InstallPage::startArchiveImport() {
    if (m_running || m_closing) return;
    if (m_archiveField != nullptr) m_archiveField->clearError();
    if (m_pathField != nullptr) m_pathField->clearError();
    m_resultText->clear();
    m_resultText->hide();
    m_blockers->hide();

    const QString archivePath = m_archiveEdit != nullptr ? m_archiveEdit->text().trimmed() : QString();
    if (archivePath.isEmpty()) {
        if (m_archiveField != nullptr) m_archiveField->setError(QStringLiteral("请先选择 .stsync.zip 备份包。"));
        if (m_archiveEdit != nullptr) m_archiveEdit->setFocus();
        return;
    }
    inspectSelectedArchive();
    if (!m_archiveInfo.valid) {
        if (m_archiveField != nullptr) {
            m_archiveField->setError(m_archiveInfo.error.isEmpty()
                                         ? QStringLiteral("无法识别该备份包，请确认选择了标准的 .stsync.zip 文件。")
                                         : m_archiveInfo.error);
        }
        return;
    }

    const bool isDataOnly = m_archiveInfo.layout == QLatin1String("data-only");
    QString targetDir = m_pathEdit != nullptr ? m_pathEdit->text().trimmed() : QString();
    if (isDataOnly) {
        if (targetDir.isEmpty()) {
            const ActiveInstanceInfo activeInfo = inspect_active_instance(m_profile);
            if (!activeInfo.valid) {
                m_pathField->setError(QStringLiteral("该备份包仅含用户资料（data），请先选择目标酒馆目录。"));
                m_pathEdit->setFocus();
                return;
            }
            const TavernInstance* active = m_profile.active_instance();
            if (active != nullptr && !active->data_relative_path.empty() &&
                !m_profile.data_space_root.empty()) {
                const QString spaceRoot = QDir::cleanPath(QString::fromUtf8(
                    m_profile.data_space_root.data(),
                    static_cast<qsizetype>(m_profile.data_space_root.size())));
                const QString dataRel = QString::fromUtf8(
                    active->data_relative_path.data(),
                    static_cast<qsizetype>(active->data_relative_path.size()))
                    .replace(QLatin1Char('\\'), QLatin1Char('/'));
                const QStringList segs = dataRel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
                const bool relSafe = !QDir::isAbsolutePath(dataRel) && !dataRel.contains(QLatin1Char(':')) &&
                                     !segs.contains(QStringLiteral("..")) && !segs.contains(QStringLiteral("."));
                const QString candidate = QDir::cleanPath(QDir(spaceRoot).filePath(dataRel));
                const QString rootPrefix = spaceRoot.endsWith(QLatin1Char('/'))
                                               ? spaceRoot
                                               : (spaceRoot + QLatin1Char('/'));
                if (!relSafe ||
                    (!candidate.startsWith(rootPrefix, Qt::CaseInsensitive) &&
                     candidate.compare(spaceRoot, Qt::CaseInsensitive) != 0)) {
                    m_pathField->setError(QStringLiteral("档案中的资料目录路径无效或超出空间范围，请手动选择目标目录。"));
                    m_pathEdit->setFocus();
                    return;
                }
                targetDir = candidate;
            } else {
                targetDir = QDir(activeInfo.instanceDir).filePath(QStringLiteral("data"));
            }
        } else if (QFileInfo::exists(QDir(targetDir).filePath(QStringLiteral("server.js")))) {
            targetDir = QDir(targetDir).filePath(QStringLiteral("data"));
        }
    } else {
        if (targetDir.isEmpty()) {
            targetDir = QDir::toNativeSeparators(default_tavern_install_root());
        }
    }

    const QFileInfo targetInfo(targetDir);
    if (targetInfo.exists() && !targetInfo.isDir()) {
        m_pathField->setError(QStringLiteral("目标路径已存在同名文件：%1").arg(targetDir));
        m_pathEdit->setFocus();
        return;
    }
    if (!targetInfo.exists() && !QDir().mkpath(targetDir)) {
        m_pathField->setError(QStringLiteral("无法创建安装目录：%1").arg(targetDir));
        m_pathEdit->setFocus();
        return;
    }
    if (!QFileInfo(targetDir).isWritable()) {
        m_pathField->setError(QStringLiteral("安装位置不可写：%1").arg(targetDir));
        m_pathEdit->setFocus();
        return;
    }

    const QString nativeTarget = QDir::toNativeSeparators(QDir::cleanPath(targetDir));
    if (m_runner && m_runner->status().process_live) {
        const ActiveInstanceInfo activeInfo = inspect_active_instance(m_profile);
        if (activeInfo.valid &&
            nativeTarget.startsWith(activeInfo.dataSpaceRoot, Qt::CaseInsensitive)) {
            m_runner->request_stop(false);
        }
    }

    m_running = true;
    refresh();
    if (m_installButton != nullptr) {
        m_installButton->setSpinning(true);
        m_installButton->setText(QStringLiteral("正在解包…"));
    }

    auto* thread = QThread::create([this, archivePath, nativeTarget] {
        ArchiveManifestInfo outManifest;
        QString err;
        const bool ok = import_stsync_archive(archivePath, nativeTarget, &outManifest, &err);
        QMetaObject::invokeMethod(this, [this, ok, err, outManifest, nativeTarget] {
            if (m_installButton != nullptr) {
                m_installButton->setSpinning(false);
            }
            if (!ok) {
                m_running = false;
                m_resultText->setText(QStringLiteral("导入备份包失败：%1").arg(err));
                m_resultText->show();
                ToastHost::show(this, QStringLiteral("导入备份包失败"), err, ToastTone::kDanger);
                refresh();
                return;
            }
            if (outManifest.layout == QLatin1String("data-only")) {
                m_running = false;
                m_reconfigureMode = false;
                ToastHost::show(this, QStringLiteral("用户资料已导入"), nativeTarget, ToastTone::kSuccess);
                refresh();
                return;
            }

            // Full backup: locate the unpacked tavern directory (respecting tavernSubpath if present).
            TavernDetection detected;
            if (!outManifest.tavernSubpath.isEmpty()) {
                const QString hinted = QDir::cleanPath(QDir(nativeTarget).filePath(outManifest.tavernSubpath));
                detected = detect_tavern_directory(path_from_utf8(utf8_from_text(hinted)));
                if (detected.valid) {
                    detected.data_space_root = path_from_utf8(utf8_from_text(nativeTarget));
                }
            }
            if (!detected.valid) {
                detected = detect_tavern_directory(path_from_utf8(utf8_from_text(nativeTarget)));
            }
            if (!detected.valid) {
                m_running = false;
                const QString msg = QStringLiteral("备份包已解包到 %1，但未检测到酒馆入口（server.js / package.json）。")
                                        .arg(nativeTarget);
                m_resultText->setText(msg);
                m_resultText->show();
                ToastHost::show(this, QStringLiteral("未找到酒馆入口"), msg, ToastTone::kWarning);
                refresh();
                return;
            }

            if (m_install == nullptr) {
                m_running = false;
                ToastHost::show(this, QStringLiteral("无法完成导入"),
                                QStringLiteral("服务尚未就绪，请重启应用后再试。"), ToastTone::kWarning);
                refresh();
                return;
            }

            InstallRequest request;
            request.source = InstallSource::kExistingDirectory;
            request.data_space_root = path_from_utf8(utf8_from_text(nativeTarget));
            request.instance_directory = detected.instance_directory;
            if (detected.is_launcher_managed) {
                request.launcher_directory = detected.launcher_directory;
            }
            request.entry_relative_path = std::string("server.js");
            request.branch = std::string("release");
            request.repository_url = "https://github.com/SillyTavern/SillyTavern";
            request.proxy = utf8_from_text(AppSettings::instance().proxy().trimmed());
            const QString npmReg = AppSettings::instance().npmRegistry().trimmed();
            if (!npmReg.isEmpty()) {
                request.npm_registry = utf8_from_text(npmReg);
            }
            request.instance_id = utf8_from_text(stable_id(
                QStringLiteral("instance-"),
                nativeTarget + QLatin1Char('|') + text_from_utf8(path_to_utf8(request.instance_directory))));

            const InstallTools tools = locate_install_tools(request);
#ifdef Q_OS_WIN
            if (!tools.node.ok() || !tools.npm.ok()) {
                const auto answer = QMessageBox::question(
                    this, QStringLiteral("安装缺少的组件？"),
                    QStringLiteral("缺少必要的运行组件（Node.js），是否自动下载安装？"),
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
                request.prepare_missing_tools = answer == QMessageBox::Yes;
            }
#endif
            const bool existing_repo = QFileInfo(
                QDir::toNativeSeparators(text_from_utf8(path_to_utf8(request.instance_directory))) +
                QStringLiteral("/.git")).exists();
            const bool deps_present = has_dependency_tree(request.instance_directory);
            m_plan = plan_install(request, tools, existing_repo, deps_present);
            setBlockers(m_plan);
            if (!m_plan.ok()) {
                m_running = false;
                ToastHost::show(this, QStringLiteral("无法完成导入"), m_blockersText, ToastTone::kWarning);
                refresh();
                return;
            }

            resetStepStates();
            startPreparedInstall(request, nativeTarget);
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void InstallPage::startPreparedInstall(const InstallRequest& request, const QString& native_root) {
    if (!m_install->start(request)) {
        if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
        m_maintenanceHeld = false;
        m_serviceWasRunning = false;
        ToastHost::show(this, QStringLiteral("已有任务在运行"), QString(), ToastTone::kWarning);
        return;
    }
    AppSettings::instance().setProfileOrigin(
        request.source == InstallSource::kExistingDirectory ? QStringLiteral("existing")
                                                            : QStringLiteral("github"));
    AppSettings::instance().setProfilePath(native_root);
    if (AppSettings::instance().profileName().isEmpty()) {
        const QString leaf = QFileInfo(native_root).fileName();
        AppSettings::instance().setProfileName(leaf.isEmpty() ? native_root : leaf);
    }
    m_running = true;
    refresh();
}

void InstallPage::cancelInstall() {
    if (m_waitingForStop) {
        m_waitingForStop.reset();
        m_waitingRoot.clear();
        if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
        m_maintenanceHeld = false;
        m_serviceWasRunning = false;
        m_running = false;
        ToastHost::show(this, QStringLiteral("已取消"), QString(), ToastTone::kWarning);
        refresh();
        return;
    }
    if (m_install == nullptr || !m_running) {
        return;
    }
    m_install->cancel();
}

void InstallPage::handleFinished(bool ok, bool cancelled, const QString& error, InstallStage failed_stage,
                                 const TavernInstance& instance, const std::string& commit,
                                 const std::string& version, bool dependencies_ready) {
    if (m_maintenanceHeld && m_runner) m_runner->set_maintenance(false);
    m_maintenanceHeld = false;
    m_running = false;

    if (ok) {
        TavernInstance stored = instance;
        if (stored.instance_id.empty()) {
            stored.instance_id = utf8_from_text(stable_id(
                QStringLiteral("instance-"),
                text_from_utf8(path_to_utf8(m_plan.request.data_space_root)) + QLatin1Char('|') +
                    text_from_utf8(path_to_utf8(m_plan.request.instance_directory))));
        }
        if (!commit.empty()) stored.commit = commit;
        if (!version.empty()) stored.version_hint = version;
        if (stored.entry_relative_path.empty()) {
            stored.entry_relative_path = m_plan.request.entry_relative_path.empty()
                                             ? std::string("server.js")
                                             : m_plan.request.entry_relative_path;
        }
        if (stored.branch.empty()) {
            stored.branch = m_plan.request.branch.empty() ? std::string("release")
                                                          : m_plan.request.branch;
        }
        if (stored.relative_path.empty()) {
            if (const auto relative = relative_inside(
                    path_to_utf8(m_plan.request.data_space_root),
                    path_to_utf8(m_plan.request.instance_directory))) {
                stored.relative_path = *relative;
            }
        }
        stored.active = true;

        const bool can_record = !stored.relative_path.empty() && !stored.instance_id.empty() &&
                                !m_plan.request.data_space_root.empty();
        if (can_record) {
            Profile profile = m_profile;
            profile.data_space_root = path_to_utf8(m_plan.request.data_space_root);
            if (profile.display_name.empty()) {
                const QString root_text =
                    QDir::toNativeSeparators(text_from_utf8(profile.data_space_root));
                const QString leaf = QFileInfo(root_text).fileName();
                profile.display_name = utf8_from_text(leaf.isEmpty() ? root_text : leaf);
            }
            for (TavernInstance& existing : profile.instances) {
                if (existing.instance_id == stored.instance_id ||
                    (!stored.relative_path.empty() &&
                     existing.relative_path == stored.relative_path)) {
                    existing = stored;
                } else {
                    existing.active = false;
                }
            }
            bool present = false;
            for (const TavernInstance& existing : profile.instances) {
                if (existing.instance_id == stored.instance_id) {
                    present = true;
                }
            }
            if (!present) {
                profile.instances.push_back(stored);
            }
            profile.launcher_root = stored.launcher_relative_path;
            profile.scope.kind = core::ScopeKind::kTavernOnly;
            profile.scope.tavern_relative_path = stored.relative_path;
            profile.updated_utc =
                QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toStdString();
            m_profile = profile;
        }

        const QString resumed = restoreServiceAfterMaintenance(true);
        QStringList summary;
        if (!stored.version_hint.empty()) {
            summary.append(QStringLiteral("版本 %1").arg(text_from_utf8(stored.version_hint)));
        }
        summary.append(stored.launcher_relative_path.empty() ? QStringLiteral("标准 SillyTavern")
                                                             : QStringLiteral("ST-Launcher 托管"));
        summary.append(dependencies_ready ? QStringLiteral("依赖已就绪") : QStringLiteral("依赖未准备"));
        if (!resumed.isEmpty()) summary.append(resumed);

        m_reconfigureMode = false;
        m_resultText->clear();
        m_resultText->hide();
        ToastHost::show(this, QStringLiteral("操作完成"), summary.join(QStringLiteral("，")),
                        ToastTone::kSuccess);
        if (can_record) {
            m_installAwaitingProfileSave = true;
            emit profileSaveRequested(m_profile);
        }
        refresh();
        return;
    }

    if (cancelled) {
        restoreServiceAfterMaintenance(false);
        ToastHost::show(this, QStringLiteral("任务已取消"), QString(), ToastTone::kWarning);
        refresh();
        return;
    }

    const std::vector<InstallStage> order = install_stage_order();
    for (std::size_t index = 0; index < order.size(); ++index) {
        if (order[index] == failed_stage) {
            m_failedStage = static_cast<int>(index);
        }
    }
    if (const InstallStep* step = m_plan.find(failed_stage)) {
        if (step->resumable) {
            m_resumableStage = m_failedStage;
        }
    }

    restoreServiceAfterMaintenance(false);
    const QString detail = error.isEmpty() ? stage_title(failed_stage) : error;
    m_resultText->setText(QStringLiteral("%1：%2").arg(stage_title(failed_stage), detail));
    m_resultText->show();
    refresh();
}

bool InstallPage::hasInstallationContext() const {
    return (!m_profile.data_space_root.empty() && m_profile.active_instance() != nullptr) ||
           m_firstInstallPending || m_recoveryRequest.has_value() || m_reconfigureMode;
}

void InstallPage::refresh() {
    const bool hasActive =
        !m_profile.data_space_root.empty() && m_profile.active_instance() != nullptr;
    const bool locked = isLockedView();
    const QString networkSummary = current_network_summary();

    m_lockedCard->setVisible(locked);
    m_reconfigureCard->setVisible(!locked);
    if (m_lockedPathRow != nullptr) {
        m_lockedPathRow->setVisible(hasActive);
    }
    if (m_configEntryCard != nullptr) {
        m_configEntryCard->setEnabled(hasActive && !m_running);
    }
    if (!hasActive && m_stack != nullptr && m_rootView != nullptr && m_stack->currentWidget() == m_configView) {
        m_stack->setCurrentWidget(m_rootView);
    }

    if (locked) {
        const ActiveInstanceInfo info = inspect_active_instance(m_profile);
        const bool hasVersion = !info.version.isEmpty() && info.version != QStringLiteral("未知");
        m_lockedTitle->setText(
            hasVersion ? QStringLiteral("SillyTavern %1").arg(info.version)
                       : QStringLiteral("SillyTavern"));
        m_lockedSubtitle->setText(
            info.isLauncherManaged
                ? QStringLiteral("ST-Launcher 托管")
                : (info.branch.isEmpty()
                       ? QStringLiteral("标准安装")
                       : QStringLiteral("标准安装（%1 分支）").arg(info.branch)));
        if (m_lockedPathValue != nullptr) m_lockedPathValue->setText(info.instanceDir);
        if (m_lockedNetworkValue != nullptr) m_lockedNetworkValue->setText(networkSummary);
        if (m_setNetworkTrailing) m_setNetworkTrailing(networkSummary);

        m_updateButton->setText(m_running ? QStringLiteral("更新中…") : QStringLiteral("更新酒馆"));
        m_updateButton->setEnabled(!m_running);
        m_updateButton->setSpinning(m_running);
        if (m_createBackupButton != nullptr) {
            m_createBackupButton->setEnabled(!m_running);
        }
        m_reconfigureButton->setEnabled(!m_running);
        m_lockedCancelButton->setVisible(m_running);
    } else {
        m_reconfigureTitle->setText(
            hasActive ? QStringLiteral("更换或重装酒馆") : QStringLiteral("配置酒馆"));
        m_reconfigureNetworkValue->setText(networkSummary);

        const QString path = m_pathEdit->text().trimmed();
        if (isArchiveMode()) {
            const QString archivePath = m_archiveEdit != nullptr ? m_archiveEdit->text().trimmed() : QString();
            if (archivePath.isEmpty()) {
                m_detectionPill->setStatus(Icon::kInfo, QStringLiteral("请选择备份包"),
                                           StatusPill::Tone::kNeutral);
            } else if (!m_archiveInfo.valid) {
                m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("备份包无效"),
                                           StatusPill::Tone::kDanger);
            } else if (m_archiveInfo.layout == QLatin1String("data-only")) {
                m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("仅用户资料"),
                                           StatusPill::Tone::kInfo);
            } else {
                m_detectionPill->setStatus(Icon::kCheck,
                                           path.isEmpty() ? QStringLiteral("默认安装到软件目录")
                                                          : QStringLiteral("可导入备份包"),
                                           StatusPill::Tone::kSuccess);
            }
        } else if (selectedSource() == InstallSource::kExistingDirectory) {
            if (path.isEmpty()) {
                m_detectionPill->setStatus(Icon::kInfo, QStringLiteral("未选择"),
                                           StatusPill::Tone::kNeutral);
            } else if (!QFileInfo(path).isDir()) {
                m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("目录不存在"),
                                           StatusPill::Tone::kDanger);
            } else {
                const TavernDetection det =
                    detect_tavern_directory(path_from_utf8(utf8_from_text(path)));
                if (det.valid && det.is_launcher_managed) {
                    m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("ST-Launcher 托管"),
                                               StatusPill::Tone::kInfo);
                } else if (det.valid) {
                    m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("标准 SillyTavern"),
                                               StatusPill::Tone::kSuccess);
                } else {
                    m_detectionPill->setStatus(Icon::kAlert, QStringLiteral("未找到酒馆"),
                                               StatusPill::Tone::kWarning);
                }
            }
        } else {
            if (path.isEmpty()) {
                m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("默认安装到软件目录"),
                                           StatusPill::Tone::kSuccess);
            } else if (!QFileInfo::exists(path)) {
                m_detectionPill->setStatus(Icon::kInfo, QStringLiteral("将新建目录"),
                                           StatusPill::Tone::kNeutral);
            } else {
                m_detectionPill->setStatus(Icon::kCheck, QStringLiteral("可安装官方 ST"),
                                           StatusPill::Tone::kSuccess);
            }
        }

        m_installButton->setText(m_running ? QStringLiteral("处理中…")
                                 : m_recoveryRequest ? QStringLiteral("继续任务")
                                 : isArchiveMode() ? QStringLiteral("开始导入")
                                 : selectedSource() == InstallSource::kExistingDirectory
                                     ? QStringLiteral("确认接管")
                                     : QStringLiteral("开始安装"));
        m_installButton->setEnabled(!m_running);
        m_cancelButton->setVisible(m_running);
        m_cancelReconfigureButton->setVisible(hasActive && !m_running && !m_recoveryRequest);
        m_modeBox->setEnabled(!m_running);
        if (m_archiveEdit != nullptr) m_archiveEdit->setEnabled(!m_running);
        if (m_chooseArchiveButton != nullptr) m_chooseArchiveButton->setEnabled(!m_running);
        m_pathEdit->setEnabled(!m_running);
        m_chooseButton->setEnabled(!m_running);
        m_branchEdit->setEnabled(!m_running);
        updateSourceVisibility();
    }

    const bool hasContext = hasInstallationContext();
    if (!m_presentedContext || *m_presentedContext != hasContext) {
        m_presentedContext = hasContext;
        emit setupContextChanged();
    }
}

void InstallPage::beginCreateBackup() {
    runCreateBackupFlow();
}

void InstallPage::runCreateBackupFlow() {
    if (m_createBackupButton == nullptr) return;
    const TavernInstance* active = m_profile.active_instance();
    if (active == nullptr || m_profile.data_space_root.empty()) {
        ToastHost::show(this, QStringLiteral("尚未配置酒馆"),
                        QStringLiteral("请先完成酒馆配置后再创建备份。"), ToastTone::kWarning);
        return;
    }

    class ScopeOptionCard final : public QAbstractButton {
    public:
        ScopeOptionCard(Icon icon, const QString& title, const QString& subtitle, QWidget* parent)
            : QAbstractButton(parent), m_icon(icon), m_subtitle(subtitle) {
            setText(title);
            setCheckable(true);
            setCursor(Qt::PointingHandCursor);
            setAttribute(Qt::WA_Hover, true);
            setFocusPolicy(Qt::StrongFocus);
            setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            setFixedHeight(Theme::instance().scaled(76.0));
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
            const bool selected = isChecked();
            const bool isDark = theme.isDark();

            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing, true);
            const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
            const double radius = theme.scaled(12.0);

            QColor bg = t.surface;
            if (selected) {
                bg = blend(t.surface, t.accent, isDark ? 0.16 : 0.08);
            } else if (m_hovered) {
                bg = blend(t.surface, t.hover, 0.7);
            }
            painter.setPen(Qt::NoPen);
            painter.setBrush(bg);
            painter.drawRoundedRect(r, radius, radius);

            QPen borderPen(selected ? t.accent : (m_hovered ? t.borderStrong : t.border));
            borderPen.setWidthF(selected ? 1.5 : 1.0);
            painter.setPen(borderPen);
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(r, radius, radius);

            const double padX = theme.scaled(16.0);
            const double badgeSz = theme.scaled(38.0);
            const QRectF badgeRect(r.left() + padX, r.center().y() - badgeSz / 2.0, badgeSz, badgeSz);
            QColor badgeBg = t.accent;
            badgeBg.setAlphaF(selected ? (isDark ? 0.24f : 0.14f) : (isDark ? 0.14f : 0.08f));
            painter.setPen(Qt::NoPen);
            painter.setBrush(badgeBg);
            painter.drawRoundedRect(badgeRect, theme.scaled(10.0), theme.scaled(10.0));
            paintAnimatedIcon(painter, m_icon, badgeRect.center(), theme.scaled(18.0), t.accent,
                              m_hovered ? 1.0 : 0.0, isDown() ? 1.0 : 0.0, theme.reduceMotion(), 0.0);

            const double rightIconSz = theme.scaled(16.0);
            const QPointF rightCenter(r.right() - padX - rightIconSz / 2.0, r.center().y());
            if (selected) {
                paintAnimatedIcon(painter, Icon::kCheck, rightCenter, rightIconSz, t.accent,
                                  0.0, 0.0, true, 0.0);
            }

            const double textLeft = badgeRect.right() + theme.scaled(14.0);
            const double textRight = rightCenter.x() - rightIconSz / 2.0 - theme.scaled(10.0);
            const double textW = std::max(0.0, textRight - textLeft);

            const QFont titleFont = theme.fontSection();
            const QFont subFont = theme.fontCaption();
            const QFontMetricsF titleFm(titleFont);
            const QFontMetricsF subFm(subFont);
            const double gap = theme.scaled(3.0);
            const double totalH = titleFm.height() + gap + subFm.height();
            const double top = r.center().y() - totalH / 2.0;

            painter.setFont(titleFont);
            painter.setPen(t.textPrimary);
            painter.drawText(QRectF(textLeft, top, textW, titleFm.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             titleFm.elidedText(text(), Qt::ElideRight, textW));
            painter.setFont(subFont);
            painter.setPen(t.textSecondary);
            painter.drawText(QRectF(textLeft, top + titleFm.height() + gap, textW, subFm.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             subFm.elidedText(m_subtitle, Qt::ElideRight, textW));
        }

    private:
        Icon m_icon;
        QString m_subtitle;
        bool m_hovered = false;
    };

    const Theme& theme = Theme::instance();
    auto* content = new QWidget();
    auto* contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, theme.scaled(4.0), 0, theme.scaled(4.0));
    contentLayout->setSpacing(theme.scaled(12.0));

    auto* introLbl = new Label(
        QStringLiteral("选择备份范围"),
        TextRole::kSecondary, content);
    contentLayout->addWidget(introLbl);

    auto* fullCard = new ScopeOptionCard(
        Icon::kPackage, QStringLiteral("完整备份"),
        QStringLiteral("包含酒馆本体、角色卡、聊天记录与附加目录"),
        content);
    auto* dataCard = new ScopeOptionCard(
        Icon::kFolder, QStringLiteral("仅用户资料"),
        QStringLiteral("仅打包 data 目录（角色卡、聊天记录与配置）"),
        content);
    fullCard->setChecked(true);
    connect(fullCard, &QAbstractButton::clicked, content, [fullCard, dataCard] {
        fullCard->setChecked(true);
        dataCard->setChecked(false);
    });
    connect(dataCard, &QAbstractButton::clicked, content, [fullCard, dataCard] {
        dataCard->setChecked(true);
        fullCard->setChecked(false);
    });
    contentLayout->addWidget(fullCard);
    contentLayout->addWidget(dataCard);

    TaskSheetConfig taskCfg;
    taskCfg.variant = TaskSheetConfig::Variant::kWizard;
    taskCfg.title = QStringLiteral("创建酒馆备份");
    taskCfg.size = SheetSize{540, 0, 420, 32};
    taskCfg.cancelText = QStringLiteral("取消");
    taskCfg.nextText = QStringLiteral("开始备份");

    auto* sheet = new TaskSheet(taskCfg, content);
    sheet->setSheetId(QStringLiteral("task:create_backup"));
    sheet->setBackVisible(false);

    QPointer<InstallPage> pageGuard(this);
    sheet->setOnNext([this, pageGuard, sheet, fullCard] {
        if (!pageGuard) return;
        const QString layoutChoice = fullCard->isChecked() ? QStringLiteral("full")
                                                           : QStringLiteral("data-only");
        sheet->closeSheet(SheetResult::kAccepted);

        const TavernInstance* curActive = m_profile.active_instance();
        if (curActive == nullptr || m_profile.data_space_root.empty()) {
            ToastHost::show(this, QStringLiteral("尚未配置酒馆"),
                            QStringLiteral("请先完成酒馆配置后再创建备份。"), ToastTone::kWarning);
            return;
        }
        const QString backupsDir = QDir(app_state_directory(QStandardPaths::AppLocalDataLocation))
                                       .filePath(QStringLiteral("backups"));
        QDir().mkpath(backupsDir);
        const QString fileName = suggested_archive_filename(QStringLiteral("backup"), layoutChoice, QString());
        const QString outPath = QDir(backupsDir).filePath(fileName);

        const Profile snapshot = m_profile;
        ArchiveExportOptions opts;
        opts.layout = layoutChoice;
        opts.kind = QStringLiteral("backup");
        opts.outputPath = outPath;

        if (m_createBackupButton != nullptr) {
            m_createBackupButton->setEnabled(false);
        }
        auto* thread = QThread::create([this, pageGuard, snapshot, opts, fileName] {
            QString err;
            const bool ok = export_stsync_archive(snapshot, opts, &err);
            QMetaObject::invokeMethod(this, [this, pageGuard, ok, err, fileName] {
                if (!pageGuard) return;
                if (m_createBackupButton != nullptr) {
                    m_createBackupButton->setEnabled(!m_running);
                }
                if (ok) {
                    ToastHost::show(
                        this, QStringLiteral("备份创建完成"),
                        QStringLiteral("%1 已保存，可在「设置 › 数据与存储管理」中导出或删除。").arg(fileName),
                        ToastTone::kSuccess);
                } else {
                    ToastHost::show(this, QStringLiteral("创建备份失败"), err, ToastTone::kDanger);
                }
            }, Qt::QueuedConnection);
        });
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
    });

    sheet->showInWindow(this);

    // After the backup TaskSheet enters, animate the InfoSheet tutorial on top (InfoLayer > TaskLayer).
    if (!AppSettings::instance().isGuideDismissed(QStringLiteral("backup"))) {
        QPointer<TaskSheet> sheetGuard(sheet);
        QTimer::singleShot(theme.reduceMotion() ? 0 : 200, this, [this, pageGuard, sheetGuard] {
            if (!pageGuard || !sheetGuard || sheetGuard->state() == ModalSheet::State::kClosed ||
                sheetGuard->state() == ModalSheet::State::kExiting) {
                return;
            }
            const QVector<GuideTip> tips{
                {Icon::kPackage, QStringLiteral("自动保存到本地备份库"),
                 QStringLiteral("备份包保存在本机 ST-Sync 备份目录，随时可用于迁移或恢复。")},
                {Icon::kFolder, QStringLiteral("分享、导出与删除"),
                 QStringLiteral("如需导出分享给其他设备或清理旧备份，可前往「设置 › 数据与存储管理」。")},
                {Icon::kShield, QStringLiteral("安全无损打包"),
                 QStringLiteral("支持「完整备份」与「仅用户资料」两种范围，不会改动当前酒馆。")},
            };
            InfoSheetConfig infoCfg;
            infoCfg.variant = InfoSheetConfig::Variant::kAcknowledge;
            infoCfg.guideKey = QStringLiteral("backup");
            infoCfg.dontShowText = QStringLiteral("不再显示");
            infoCfg.confirmText = QStringLiteral("确认");
            infoCfg.size = SheetSize{520, 0, 380, 32};

            auto* tipsView = new GuideTipsView(
                Icon::kPackage, QStringLiteral("创建酒馆备份"),
                QStringLiteral("将当前酒馆打包为 .stsync.zip 并保存到本地备份库"), tips);
            InfoSheet::showOnce(this, infoCfg, tipsView);
        });
    }
}

}  // namespace stsync::desktop
