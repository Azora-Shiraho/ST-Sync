#include "runtime/user_error.hpp"
#include "pages/native_connection_dialog.hpp"
#include "runtime/verification_policy.hpp"

#include <QFile>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QPushButton>
#include "runtime/task_controller.hpp"
#include <QPromise>
#include <QPointer>
#include <QThreadPool>
#include <QShowEvent>
#include <QHideEvent>
#include <algorithm>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <cmath>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QScrollArea>
#include <QSettings>
#include <QScopedValueRollback>
#include <QSet>
#include <QSpinBox>
#include <QThread>
#include <QVBoxLayout>
#include "app/icons.hpp"
#include "app/settings.hpp"
#include "app/theme.hpp"
#include "pages/native_deployment_dialog.hpp"
#include "runtime/tavern_runner.hpp"
#include "widgets/primitives.hpp"

namespace stsync::desktop {
namespace {

QString format_byte_size(std::uint64_t bytes) {
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        return QStringLiteral("%1 GB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024ULL * 1024ULL) {
        return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    }
    if (bytes >= 1024ULL) {
        return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

class InlineConnectSpinner final : public QWidget {
public:
    explicit InlineConnectSpinner(QWidget* parent = nullptr) : QWidget(parent) {
        const int sz = Theme::instance().scaled(18.0);
        setFixedSize(sz, sz);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_timer.setInterval(16);
        connect(&m_timer, &QTimer::timeout, this, [this] { update(); });
    }

    void setActive(bool active) {
        setVisible(active);
        if (active) {
            if (!m_clock.isValid()) m_clock.start();
            if (!Theme::instance().reduceMotion() && !m_timer.isActive()) m_timer.start();
            update();
        } else {
            m_timer.stop();
        }
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const double stroke = std::max(1.8, static_cast<double>(theme.scaled(2.0)));
        const QRectF r = QRectF(rect()).adjusted(stroke, stroke, -stroke, -stroke);
        QColor track = t.accent;
        track.setAlphaF(0.18f);
        painter.setPen(QPen(track, stroke, Qt::SolidLine, Qt::RoundCap));
        painter.drawEllipse(r);

        const double sec = m_clock.isValid() ? static_cast<double>(m_clock.elapsed()) / 1000.0 : 0.0;
        const double angleDeg = theme.reduceMotion() ? 45.0 : std::fmod(sec * 300.0, 360.0);
        const double spanDeg = theme.reduceMotion() ? 110.0 : (90.0 + 70.0 * (0.5 + 0.5 * std::sin(sec * 3.8)));
        painter.setPen(QPen(t.accent, stroke, Qt::SolidLine, Qt::RoundCap));
        painter.drawArc(r, static_cast<int>(-angleDeg * 16.0), static_cast<int>(-spanDeg * 16.0));
    }

private:
    QElapsedTimer m_clock;
    QTimer m_timer;
};

class CandidateRowWidget : public QWidget {
public:
    enum class RowState { kIdle, kConnecting, kFailed };

    CandidateRowWidget(QString rowKey,
                       const QString& title,
                       const QString& subtitle,
                       bool trusted,
                       std::function<void()> onClick,
                       std::function<void()> onRemove,
                       QWidget* parent)
        : QWidget(parent),
          m_rowKey(std::move(rowKey)),
          m_baseSubtitle(subtitle),
          m_onClick(std::move(onClick)) {
        const auto& theme = Theme::instance();
        const auto& t = theme.tokens();
        setStyleSheet(QStringLiteral("background: transparent;"));
        setCursor(Qt::PointingHandCursor);
        auto* h = new QHBoxLayout(this);
        h->setContentsMargins(theme.scaled(12.0), theme.scaled(8.0),
                              theme.scaled(12.0), theme.scaled(8.0));
        h->setSpacing(theme.scaled(12.0));

        auto* badge = new QLabel(this);
        const int badgeSize = theme.scaled(34.0);
        badge->setFixedSize(badgeSize, badgeSize);
        badge->setAlignment(Qt::AlignCenter);
        const QColor badgeBg = trusted ? t.accentSoft : t.surfaceSunken;
        const QColor iconColor = trusted ? t.accent : t.textSecondary;
        badge->setStyleSheet(QStringLiteral("background: %1; border-radius: %2px;")
                                 .arg(badgeBg.name(QColor::HexArgb))
                                 .arg(theme.scaled(9.0)));
        badge->setPixmap(iconPixmap(Icon::kPhone, theme.scaled(18.0), iconColor));
        badge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        h->addWidget(badge, 0, Qt::AlignVCenter);

        auto* textCol = new QVBoxLayout();
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(theme.scaled(2.0));
        auto* titleLabel = new Label(title, TextRole::kBody, this);
        QFont tf = titleLabel->font();
        tf.setWeight(QFont::DemiBold);
        titleLabel->setFont(tf);
        titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_subLabel = new Label(subtitle, TextRole::kCaption, this);
        m_subLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        textCol->addWidget(titleLabel);
        textCol->addWidget(m_subLabel);
        h->addLayout(textCol, 1);

        if (trusted && onRemove) {
            m_removeBtn = new Button(QString(), this);
            m_removeBtn->setVariant(Button::Variant::kGhost);
            m_removeBtn->setIcon(Icon::kTrash);
            m_removeBtn->setCompact(true);
            m_removeBtn->setFocusPolicy(Qt::NoFocus);
            m_removeBtn->setToolTip(QStringLiteral("移除此已配对设备"));
            m_removeBtn->setAccessibleName(QStringLiteral("移除 %1").arg(title));
            m_removeBtn->setCursor(Qt::PointingHandCursor);
            QObject::connect(m_removeBtn, &QAbstractButton::clicked, this,
                             [fn = std::move(onRemove)]() { fn(); });
            h->addWidget(m_removeBtn, 0, Qt::AlignVCenter);
        }

        m_spinner = new InlineConnectSpinner(this);
        m_spinner->setActive(false);
        h->addWidget(m_spinner, 0, Qt::AlignVCenter);

        m_chevron = new QLabel(this);
        m_chevron->setPixmap(iconPixmap(Icon::kChevronRight, theme.scaled(14.0), t.textSecondary));
        m_chevron->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        h->addWidget(m_chevron, 0, Qt::AlignVCenter);
    }

    const QString& rowKey() const { return m_rowKey; }

    void setConnectionState(RowState state, const QString& statusOverride = QString(), bool busyLocked = false) {
        if (m_state == state && m_overrideText == statusOverride && m_busyLocked == busyLocked) return;
        m_state = state;
        m_overrideText = statusOverride;
        m_busyLocked = busyLocked;
        const auto& t = Theme::instance().tokens();
        if (state == RowState::kConnecting) {
            m_subLabel->setText(statusOverride.isEmpty() ? QStringLiteral("正在连接…") : statusOverride);
            m_subLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;")
                                          .arg(t.accent.name(QColor::HexArgb)));
            m_spinner->setActive(true);
            m_chevron->hide();
            if (m_removeBtn != nullptr) m_removeBtn->hide();
            setCursor(Qt::ArrowCursor);
        } else if (state == RowState::kFailed) {
            m_subLabel->setText(statusOverride.isEmpty() ? m_baseSubtitle : statusOverride);
            m_subLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent;")
                                          .arg(t.danger.name(QColor::HexArgb)));
            m_spinner->setActive(false);
            m_chevron->show();
            if (m_removeBtn != nullptr) m_removeBtn->setVisible(!busyLocked);
            setCursor(busyLocked ? Qt::ArrowCursor : Qt::PointingHandCursor);
        } else {
            m_subLabel->setText(m_baseSubtitle);
            m_subLabel->setStyleSheet(QStringLiteral("background: transparent;"));
            m_spinner->setActive(false);
            m_chevron->show();
            if (m_removeBtn != nullptr) m_removeBtn->setVisible(!busyLocked);
            setCursor(busyLocked ? Qt::ArrowCursor : Qt::PointingHandCursor);
        }
        update();
    }

protected:
    void paintEvent(QPaintEvent* event) override {
        const auto& theme = Theme::instance();
        const auto& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        QColor bg = t.surface;
        QColor border = t.border;
        if (m_state == RowState::kConnecting) {
            bg = blend(t.surface, t.accent, theme.isDark() ? 0.14 : 0.06);
            border = t.accent;
            border.setAlphaF(theme.isDark() ? 0.45f : 0.32f);
        } else if (m_hovered && !m_busyLocked) {
            bg = blend(t.surface, t.hover, 0.7);
            border = t.borderStrong;
        }
        painter.setPen(QPen(border, 1.0));
        painter.setBrush(bg);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                                theme.scaled(10.0), theme.scaled(10.0));
        QWidget::paintEvent(event);
    }

    void enterEvent(QEnterEvent* event) override {
        m_hovered = true;
        update();
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        m_hovered = false;
        update();
        QWidget::leaveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (!m_busyLocked && m_state != RowState::kConnecting && event->button() == Qt::LeftButton &&
            rect().contains(event->pos()) && m_onClick) {
            m_onClick();
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

private:
    QString m_rowKey;
    QString m_baseSubtitle;
    RowState m_state = RowState::kIdle;
    bool m_busyLocked = false;
    bool m_hovered = false;
    QString m_overrideText;
    Label* m_subLabel = nullptr;
    Button* m_removeBtn = nullptr;
    InlineConnectSpinner* m_spinner = nullptr;
    QLabel* m_chevron = nullptr;
    std::function<void()> m_onClick;
};

}  // namespace

NativeConnectionDialog::NativeConnectionDialog(QString identity_path, QWidget* parent)
    : QDialog(parent), m_path(std::move(identity_path)) {
    setObjectName("nativeConnectionDialog");
    setWindowTitle(QStringLiteral("连接手机"));
    const auto& theme = Theme::instance();
    const auto& t = theme.tokens();
    resize(qMax(540, theme.scaled(520.0)), qMax(480, theme.scaled(460.0)));
    const int margin = theme.scaled(t.spaceLg);
    applyDialogChromeStyle();
    connect(&Theme::instance(), &Theme::changed, this, [this] { applyDialogChromeStyle(); });
    // §14 stores live next to the identity file: share grants and both
    // directions of task records survive a dialog closure and a reconnect.
    m_shares = std::make_shared<NativeShareStore>(m_path + QStringLiteral(".shares"));
    m_tasks = std::make_unique<NativeTaskStore>(m_path + QStringLiteral(".tasks"));
    QString store_error;
    if (!m_shares->load(&store_error) || !store_error.isEmpty()) {
        m_diagnostic = store_error;
    }
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    // Sheet header: title, current step and a labeled close. The step line is
    // the wayfinding for the three-step connection flow.
    auto* header = new QWidget(this);
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(margin, theme.scaled(t.spaceMd), margin,
                                     theme.scaled(t.spaceSm));
    headerLayout->setSpacing(theme.scaled(t.spaceSm));
    auto* titleColumn = new QVBoxLayout();
    titleColumn->setContentsMargins(0, 0, 0, 0);
    titleColumn->setSpacing(theme.scaled(2.0));
    m_headerTitle = new Label(QStringLiteral("连接手机"), TextRole::kTitle, header);
    titleColumn->addWidget(m_headerTitle);
    m_step_label = new Label(QStringLiteral("在同一局域网下选择并信任你的手机"), TextRole::kCaption,
                             header);
    m_step_label->setObjectName(QStringLiteral("nativeStepLabel"));
    titleColumn->addWidget(m_step_label);
    headerLayout->addLayout(titleColumn, 1);
    m_authorization = new StatusPill(header);
    m_authorization->setObjectName(QStringLiteral("nativeAuthorization"));
    m_authorization->setStatus(Icon::kLink, QStringLiteral("未授权"), StatusPill::Tone::kNeutral);
    headerLayout->addWidget(m_authorization, 0, Qt::AlignVCenter);
    auto* close = new Button(QStringLiteral("关闭"), this);
    m_closeButton = close;
    close->setObjectName(QStringLiteral("nativeConnectionClose"));
    close->setVariant(Button::Variant::kSecondary);
    close->setFocusPolicy(Qt::NoFocus);
    outer->addWidget(header);
    outer->addWidget(new Divider(this));

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(margin, theme.scaled(t.spaceSm), margin, margin);
    layout->setSpacing(theme.scaled(t.spaceMd));

    auto makeSection = [&](QWidget* parent) -> std::pair<QWidget*, QVBoxLayout*> {
        auto* box = new QWidget(parent);
        auto* boxLayout = new QVBoxLayout(box);
        boxLayout->setContentsMargins(0, 0, 0, 0);
        boxLayout->setSpacing(theme.scaled(t.spaceSm));
        return {box, boxLayout};
    };

    // Step 1) Select or enter the phone to connect to.
    auto* deviceCard = new Card(content);
    deviceCard->setElevated(true);
    auto* deviceBody = deviceCard->body();
    m_deviceCard = deviceCard;
    m_discover = new Button(QStringLiteral("刷新"), deviceCard);
    m_discover->setObjectName("nativeDiscover");
    m_discover->setVariant(Button::Variant::kGhost);
    m_discover->setIcon(Icon::kRefresh);
    m_discover->setCompact(true);
    m_discover->setFocusPolicy(Qt::NoFocus);
    m_discover->setVisible(!m_loopbackOnly);
    deviceBody->addWidget(new SectionHeader(
        m_loopbackOnly ? QStringLiteral("本机手动连接") : QStringLiteral("可用设备"),
        m_loopbackOnly ? QStringLiteral("仅允许 127.0.0.1 / ::1") : QString(),
        m_loopbackOnly ? nullptr : m_discover, deviceCard));
    m_device_info = new Label(QStringLiteral("尚未选择设备"), TextRole::kCaption, deviceCard);
    m_device_info->setObjectName(QStringLiteral("nativeDeviceSummary"));
    m_device_info->hide();
    deviceBody->addWidget(m_device_info);
    m_candidates = new QListWidget(deviceCard);
    m_candidates->setObjectName("nativeCandidates");
    m_candidates->setVisible(!m_loopbackOnly);
    m_candidates->setAccessibleName(QStringLiteral("选择手机"));
    m_candidates->setFrameShape(QFrame::NoFrame);
    m_candidates->setSpacing(theme.scaled(6.0));
    m_candidates->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_candidates->setSelectionMode(QAbstractItemView::NoSelection);
    m_candidates->setFocusPolicy(Qt::NoFocus);
    m_candidates->setFixedHeight(theme.scaled(74.0));
    deviceBody->addWidget(m_candidates);

    auto* manualToggle = new Button(QStringLiteral("手动输入地址"), deviceCard);
    manualToggle->setVariant(Button::Variant::kGhost);
    manualToggle->setIcon(m_loopbackOnly ? Icon::kChevronDown : Icon::kChevronRight);
    manualToggle->setCompact(true);
    manualToggle->setCheckable(true);
    manualToggle->setChecked(m_loopbackOnly);
    manualToggle->setFocusPolicy(Qt::NoFocus);
    deviceBody->addWidget(manualToggle, 0, Qt::AlignLeft);

    m_manualBox = new QWidget(deviceCard);
    auto* manualForm = new QFormLayout(m_manualBox);
    manualForm->setContentsMargins(0, theme.scaled(t.spaceXs), 0, 0);
    manualForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_host = new QLineEdit(m_manualBox);
    m_host->setObjectName("nativeHost");
    if (m_loopbackOnly) m_host->setText(QStringLiteral("127.0.0.1"));
    m_host->setAccessibleName(QStringLiteral("设备地址"));
    m_host->setPlaceholderText(QStringLiteral("手机「同步」页显示的局域网地址"));
    m_port = new QSpinBox(m_manualBox);
    m_port->setObjectName("nativePort");
    m_port->setAccessibleName(QStringLiteral("设备端口"));
    m_port->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_port->setRange(1, 65535);
    m_port->setValue(8443);
    manualForm->addRow(QStringLiteral("设备地址"), m_host);
    manualForm->addRow(QStringLiteral("端口"), m_port);
    m_manualBox->setVisible(m_loopbackOnly);
    connect(manualToggle, &QAbstractButton::toggled, this, [this, manualToggle](bool checked) {
        m_manualBox->setVisible(checked);
        manualToggle->setIcon(checked ? Icon::kChevronDown : Icon::kChevronRight);
        refreshDisplay();
    });
    deviceBody->addWidget(m_manualBox);

    m_inlineStatusRow = new QWidget(deviceCard);
    auto* inlineStatusLayout = new QHBoxLayout(m_inlineStatusRow);
    inlineStatusLayout->setContentsMargins(0, theme.scaled(t.spaceXs), 0, 0);
    inlineStatusLayout->setSpacing(theme.scaled(8.0));
    m_inlineStatusLabel = new Label(QString(), TextRole::kCaption, m_inlineStatusRow);
    m_inlineStatusLabel->setWordWrap(true);
    inlineStatusLayout->addWidget(m_inlineStatusLabel, 1);
    m_inlineStatusRow->hide();
    deviceBody->addWidget(m_inlineStatusRow);
    layout->addWidget(deviceCard);

    // Step 2) Confirmation: focused elevated card shown only while connecting or confirming code.
    auto* confirmCard = new Card(content);
    confirmCard->setElevated(true);
    auto* confirmBody = confirmCard->body();
    m_confirmCard = confirmCard;
    confirmBody->addWidget(new SectionHeader(
        QStringLiteral("核对确认码"), QString(), nullptr, confirmCard));
    m_connectProgress = new QProgressBar(confirmCard);
    m_connectProgress->setRange(0, 0);
    m_connectProgress->setFixedHeight(4);
    m_connectProgress->setTextVisible(false);
    m_connectProgress->hide();
    confirmBody->addWidget(m_connectProgress);
    m_status = new Label({}, TextRole::kSecondary, confirmCard);
    m_status->setObjectName("nativeConnectionStatus");
    m_status->setWordWrap(true);
    confirmBody->addWidget(m_status);
    m_code = new Label({}, TextRole::kTitle, confirmCard);
    m_code->setObjectName("nativeConfirmationCode");
    QFont codeFont = theme.fontMono();
    codeFont.setPointSizeF(codeFont.pointSizeF() * 1.9);
    codeFont.setWeight(QFont::Bold);
    codeFont.setLetterSpacing(QFont::AbsoluteSpacing, 6.0);
    m_code->setFont(codeFont);
    m_code->setWordWrap(true);
    m_code->setAlignment(Qt::AlignCenter);
    m_code->setMinimumHeight(theme.scaled(72.0));
    m_code->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    confirmBody->addWidget(m_code);
    layout->addWidget(confirmCard);

    // Step 3) Connected device highlight card (compact, clear focal point).
    class PhoneIconBadge final : public QWidget {
    public:
        explicit PhoneIconBadge(QWidget* parent = nullptr) : QWidget(parent) {
            const int sz = Theme::instance().scaled(40.0);
            setFixedSize(sz, sz);
        }
    protected:
        void paintEvent(QPaintEvent*) override {
            const Theme& theme = Theme::instance();
            const ThemeTokens& t = theme.tokens();
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing, true);
            QColor bg = t.accent;
            bg.setAlphaF(theme.isDark() ? 0.18f : 0.10f);
            painter.setPen(Qt::NoPen);
            painter.setBrush(bg);
            painter.drawRoundedRect(QRectF(rect()), theme.scaled(11.0), theme.scaled(11.0));
            paintAnimatedIcon(painter, Icon::kPhone, QRectF(rect()).center(), theme.scaled(20.0),
                              t.accent, 0.0, 0.0, true, 0.0);
        }
    };
    auto* connectedCard = new Card(content);
    connectedCard->setElevated(true);
    m_connectedCard = connectedCard;
    auto* connectedRow = new QWidget(connectedCard);
    auto* connectedRowLayout = new QHBoxLayout(connectedRow);
    connectedRowLayout->setContentsMargins(0, 0, 0, 0);
    connectedRowLayout->setSpacing(theme.scaled(t.spaceMd));
    connectedRowLayout->addWidget(new PhoneIconBadge(connectedRow), 0, Qt::AlignVCenter);
    m_connectedSummary = new Label(QString(), TextRole::kSection, connectedRow);
    m_connectedSummary->setWordWrap(true);
    connectedRowLayout->addWidget(m_connectedSummary, 1, Qt::AlignVCenter);
    auto* renameBtn = new Button(QStringLiteral("修改备注"), connectedRow);
    renameBtn->setVariant(Button::Variant::kSecondary);
    renameBtn->setCompact(true);
    renameBtn->setFocusPolicy(Qt::ClickFocus);
    connect(renameBtn, &QAbstractButton::clicked, this, &NativeConnectionDialog::rename_device);
    connectedRowLayout->addWidget(renameBtn, 0, Qt::AlignVCenter);
    connectedCard->body()->addWidget(connectedRow);
    layout->addWidget(connectedCard);

    // Collapsible advanced manual file transfer section (kept intact for power users & tests).
    m_transferToggle = new Button(QStringLiteral("单向文件传收"), content);
    m_transferToggle->setVariant(Button::Variant::kGhost);
    m_transferToggle->setIcon(Icon::kChevronRight);
    m_transferToggle->setCompact(true);
    m_transferToggle->setCheckable(true);
    m_transferToggle->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(m_transferToggle, 0, Qt::AlignLeft);

    m_transferPanel = new QWidget(content);
    auto* transferLayout = new QVBoxLayout(m_transferPanel);
    transferLayout->setContentsMargins(0, 0, 0, 0);
    transferLayout->setSpacing(theme.scaled(t.spaceLg));
    m_transferPanel->hide();
    connect(m_transferToggle, &QAbstractButton::toggled, this, [this](bool checked) {
        m_transferPanel->setVisible(checked);
        m_transferToggle->setIcon(checked ? Icon::kChevronDown : Icon::kChevronRight);
    });
    layout->addWidget(m_transferPanel);

    // 3) Share this computer's folder with the paired phone (§14 serve side).
    auto [shareCard, shareBody] = makeSection(m_transferPanel);
    shareBody->addWidget(new SectionHeader(
        QStringLiteral("共享给手机"), QStringLiteral("按设备授权一个文件夹；撤销后立即失效"),
        nullptr, shareCard));
    m_share_status = new Label(QStringLiteral("连接手机后可授权共享文件夹。"), TextRole::kBody,
                               shareCard);
    m_share_status->setObjectName(QStringLiteral("nativeShareStatus"));
    m_share_status->setWordWrap(true);
    shareBody->addWidget(m_share_status);
    m_share_detail = new Label(QString(), TextRole::kCaption, shareCard);
    m_share_detail->setObjectName(QStringLiteral("nativeShareDetail"));
    m_share_detail->setWordWrap(true);
    shareBody->addWidget(m_share_detail);
    auto* shareButtons = new QHBoxLayout();
    shareButtons->setContentsMargins(0, 0, 0, 0);
    shareButtons->setSpacing(theme.scaled(t.spaceSm));
    m_share_choose = new Button(QStringLiteral("选择共享文件夹"), shareCard);
    m_share_choose->setObjectName(QStringLiteral("nativeShareChoose"));
    m_share_choose->setVariant(Button::Variant::kSecondary);
    connect(m_share_choose, &QAbstractButton::clicked, this, [this] {
        const QString path = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择共享给手机的文件夹"), QString());
        if (!path.isEmpty()) {
            grant_share(path);
        }
    });
    m_share_stop = new Button(QStringLiteral("停止共享"), shareCard);
    m_share_stop->setObjectName(QStringLiteral("nativeShareStop"));
    m_share_stop->setVariant(Button::Variant::kGhost);
    connect(m_share_stop, &QAbstractButton::clicked, this, [this] { stop_sharing(); });
    shareButtons->addWidget(m_share_choose);
    shareButtons->addWidget(m_share_stop);
    shareButtons->addStretch(1);
    shareBody->addLayout(shareButtons);
    m_share_progress = new QProgressBar(shareCard);
    m_share_progress->setObjectName(QStringLiteral("nativeShareProgress"));
    m_share_progress->setAccessibleName(QStringLiteral("手机接收进度"));
    m_share_progress->setTextVisible(false);
    m_share_progress->setFixedHeight(theme.scaled(5.0));
    m_share_progress->setVisible(false);
    shareBody->addWidget(m_share_progress);
    m_share_progress_label = new Label(QString(), TextRole::kCaption, shareCard);
    m_share_progress_label->setObjectName(QStringLiteral("nativeShareProgressLabel"));
    m_share_progress_label->setWordWrap(true);
    shareBody->addWidget(m_share_progress_label);
    m_share_result = new Label(QString(), TextRole::kBody, shareCard);
    m_share_result->setObjectName(QStringLiteral("nativeShareResult"));
    m_share_result->setWordWrap(true);
    m_share_result->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                             Qt::TextSelectableByKeyboard);
    shareBody->addWidget(m_share_result);

    // Cross-device task query: the phone's received-task list, on demand.
    auto* queryRow = new QHBoxLayout();
    queryRow->setContentsMargins(0, 0, 0, 0);
    queryRow->setSpacing(theme.scaled(t.spaceSm));
    m_query_tasks = new Button(QStringLiteral("查询手机任务"), shareCard);
    m_query_tasks->setObjectName(QStringLiteral("nativeQueryTasks"));
    m_query_tasks->setVariant(Button::Variant::kSecondary);
    connect(m_query_tasks, &QAbstractButton::clicked, this, [this] { query_remote_tasks(); });
    queryRow->addWidget(m_query_tasks);
    queryRow->addStretch(1);
    shareBody->addLayout(queryRow);
    m_remote_tasks = new QListWidget(shareCard);
    m_remote_tasks->setObjectName(QStringLiteral("nativeRemoteTasks"));
    m_remote_tasks->setAccessibleName(QStringLiteral("手机接收任务"));
    m_remote_tasks->setMinimumHeight(theme.scaled(80));
    m_remote_tasks->setMaximumHeight(theme.scaled(150));
    m_remote_tasks->hide();
    shareBody->addWidget(m_remote_tasks);
    m_remote_tasks_empty = new Label(QStringLiteral("尚未查询手机任务。"), TextRole::kCaption,
                                     shareCard);
    m_remote_tasks_empty->setObjectName(QStringLiteral("nativeRemoteTasksEmpty"));
    m_remote_tasks_empty->setWordWrap(true);
    shareBody->addWidget(m_remote_tasks_empty);
    transferLayout->addWidget(shareCard);
    transferLayout->addWidget(new Divider(m_transferPanel));

    // 4) Receive side: the phone authorizes its own content for this computer.
    auto [scopeCard, scopeBody] = makeSection(m_transferPanel);
    scopeBody->addWidget(new SectionHeader(
        QStringLiteral("从手机接收"), QStringLiteral("由手机授权；接收文件先校验并暂存"), nullptr,
        scopeCard));
    auto* scope = new Label(
        QStringLiteral("共享内容由手机上的“选择同步内容”授权。接收文件会先校验并暂存。"),
        TextRole::kBody, scopeCard);
    scope->setWordWrap(true);
    scopeBody->addWidget(scope);
    m_files = new QWidget(scopeCard);
    auto* files = new QVBoxLayout(m_files);
    files->setContentsMargins(0, 0, 0, 0);
    files->setSpacing(theme.scaled(t.spaceSm));
    auto* choose = new Button(QStringLiteral("选择电脑接收位置"), m_files);
    m_chooseDestination = choose;
    choose->setObjectName(QStringLiteral("nativeReceiveDestination"));
    files->addWidget(choose);
    m_read_files = new Button(QStringLiteral("查看手机共享内容"), m_files);
    m_read_files->setObjectName("nativeReadFiles");
    files->addWidget(m_read_files);
    m_select_all_files = new Button(QStringLiteral("全选"), m_files);
    m_select_all_files->setObjectName("nativeSelectAllFiles");
    m_select_all_files->setVariant(Button::Variant::kGhost);
    files->addWidget(m_select_all_files);
    connect(m_select_all_files, &QAbstractButton::clicked, this, [this] {
        m_file_list->selectAll();
        refresh();
    });
    m_file_list = new QListWidget(m_files);
    m_file_list->setObjectName("nativeFiles");
    m_file_list->setAccessibleName(QStringLiteral("手机共享文件"));
    m_file_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_file_list->setMinimumHeight(theme.scaled(120));
    m_file_list->setMaximumHeight(theme.scaled(200));
    files->addWidget(m_file_list);
    m_receive_progress = new QProgressBar(m_files);
    m_receive_progress->setObjectName(QStringLiteral("nativeReceiveProgress"));
    m_receive_progress->setAccessibleName(QStringLiteral("接收进度"));
    m_receive_progress->setRange(0, 1000);
    m_receive_progress->setTextVisible(false);
    m_receive_progress->setFixedHeight(theme.scaled(5.0));
    m_receive_progress->setVisible(false);
    files->addWidget(m_receive_progress);
    m_receive_file = new Button(QStringLiteral("接收选中内容"), m_files);
    m_receive_file->setObjectName("nativeReceiveFile");
    files->addWidget(m_receive_file);
    m_file_status = new Label({}, TextRole::kBody, m_files);
    m_file_status->setWordWrap(true);
    m_file_status->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    files->addWidget(m_file_status);
    scopeBody->addWidget(m_files);
    transferLayout->addWidget(scopeCard);
    transferLayout->addWidget(new Divider(m_transferPanel));

    // Verified receive tasks remain available after the phone disconnects.
    // This is the user-facing entry to the separate deployment gate.
    auto [stagedCard, stagedBody] = makeSection(m_transferPanel);
    m_staged_card = stagedCard;
    m_staged_card->setObjectName(QStringLiteral("nativeStagedTasksCard"));
    stagedBody->addWidget(new SectionHeader(
        QStringLiteral("电脑上的已接收资料"),
        QStringLiteral("待导入酒馆"), nullptr, m_staged_card));
    m_staged_status = new Label(QStringLiteral("暂无已校验暂存。"), TextRole::kBody,
                                m_staged_card);
    m_staged_status->setObjectName(QStringLiteral("nativeStagedTasksStatus"));
    m_staged_status->setWordWrap(true);
    stagedBody->addWidget(m_staged_status);
    m_staged_tasks = new QListWidget(m_staged_card);
    m_staged_tasks->setObjectName(QStringLiteral("nativeStagedTasks"));
    m_staged_tasks->setAccessibleName(QStringLiteral("电脑上的已校验接收文件"));
    m_staged_tasks->setMinimumHeight(theme.scaled(72));
    m_staged_tasks->setMaximumHeight(theme.scaled(140));
    stagedBody->addWidget(m_staged_tasks);
    m_deploy_received = new Button(QStringLiteral("同步到酒馆"), m_staged_card);
    m_deploy_received->setObjectName(QStringLiteral("nativeDeployReceived"));
    m_deploy_received->setVariant(Button::Variant::kPrimary);
    stagedBody->addWidget(m_deploy_received);
    connect(m_deploy_received, &QAbstractButton::clicked, this, [this] {
        if (m_receiveLeaseGeneration || operationBusy()) return;
        QScopedValueRollback<bool> deploymentGuard(m_deploymentActive, true);
        if (m_target_peer.isEmpty() || m_tasks == nullptr || !m_tasks->usable()) return;
        NativeDeploymentDialog deployment(m_path, m_target_peer, device_name(), m_destination,
                                           m_tasks.get(), m_profile, m_runner, this);
        deployment.exec();
        refresh();
    });
    transferLayout->addWidget(m_staged_card);

    connect(choose, &QAbstractButton::clicked, this, [this] {
        if (m_receiveLeaseGeneration || operationBusy()) return;
        const auto path = QFileDialog::getExistingDirectory(this, QStringLiteral("选择接收位置"), m_destination);
        if (path.isEmpty()) return;
        if (m_receiveLeaseGeneration || operationBusy()) return;
        m_destination = path;
        QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
        settings.setValue(m_target_peer + "/destination", path);
        refresh();
    });
    connect(m_read_files, &QAbstractButton::clicked, this, [this] {
        if (m_receiveLeaseFinishing || m_applicationClosing) return;
        m_list_loaded = false; m_file_list->clear();
        m_batch_result.clear();
        if (!m_session || !m_session->request_manifest())
            m_file_status->setText(QStringLiteral("当前手机版本暂不支持读取，请更新手机应用。"));
        refresh();
    });
    connect(m_receive_file, &QAbstractButton::clicked, this, [this] {
        if (m_receiveLeaseFinishing || m_applicationClosing) return;
        QVector<int> selected;
        for (QListWidgetItem* item : m_file_list->selectedItems()) {
            const int row = m_file_list->row(item);
            if (row >= 0) selected.push_back(row);
        }
        std::sort(selected.begin(), selected.end());
        if (!selected.isEmpty() && m_session && !m_batch_receiving) {
            m_receive_queue = selected;
            m_receive_queue_cursor = 0;
            m_receive_queue_completed = 0;
            m_receive_queue_failed = 0;
            m_batch_receiving = true;
            m_batch_waiting_file = false;
            m_batch_incomplete = false;
            m_batch_result.clear();
            receive_next_batch_file();
        }
        refresh();
    });
    m_connect = new Button(QStringLiteral("连接手机"), content);
    m_connect->setObjectName("nativeConnect");
    m_connect->setVariant(Button::Variant::kPrimary);
    m_confirm = new Button(QStringLiteral("确认码一致，允许连接"), content);
    m_confirm->setObjectName("nativeConfirmPairing");
    m_confirm->setVariant(Button::Variant::kPrimary);
    m_reject = new Button(QStringLiteral("拒绝连接"), content);
    m_disconnect = new Button(QStringLiteral("取消连接"), content);
    m_disconnect->setObjectName("nativeDisconnect");
    m_remove = new Button(QStringLiteral("移除当前设备"), content);
    m_remove->setObjectName("nativeRemoveDevice");
    m_remove->setVariant(Button::Variant::kGhost);
    auto* advancedToggle = new Button(QStringLiteral("开发诊断"), content);
    advancedToggle->setObjectName("nativeDiagnosticsToggle");
    advancedToggle->setVariant(Button::Variant::kGhost);
    advancedToggle->setIcon(Icon::kChevronRight);
    advancedToggle->setCompact(true);
    advancedToggle->setCheckable(true);
    advancedToggle->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(advancedToggle, 0, Qt::AlignLeft);
    m_advanced = new QWidget(content);
    m_advanced->setObjectName("nativeDiagnostics");
    auto* advanced = new QVBoxLayout(m_advanced);
    advanced->setContentsMargins(theme.scaled(14.0), theme.scaled(12.0),
                                 theme.scaled(14.0), theme.scaled(12.0));
    advanced->setSpacing(theme.scaled(6.0));
    QFont diagMono = theme.fontMono();
    diagMono.setPointSizeF(std::max(9.0, diagMono.pointSizeF() - 0.5));
    m_local = new Label({}, TextRole::kCaption, m_advanced);
    m_local->setObjectName("nativeLocalIdentity");
    m_peer = new Label({}, TextRole::kCaption, m_advanced);
    m_peer->setObjectName("nativeVerifiedPeer");
    m_diagnostics = new Label({}, TextRole::kCaption, m_advanced);
    for (auto* label : {m_local, m_peer, m_diagnostics}) {
        label->setFont(diagMono);
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        advanced->addWidget(label);
    }
    m_peer->hide();
    m_prepare = new Button(QStringLiteral("重试准备连接"), m_advanced);
    m_prepare->setObjectName("nativePrepareIdentity");
    m_prepare->setVariant(Button::Variant::kSecondary);
    m_prepare->setCompact(true);
    m_prepare->setFocusPolicy(Qt::NoFocus);
    m_prepare->hide();
    advanced->addWidget(m_prepare, 0, Qt::AlignLeft);
    auto* form = new QFormLayout();
    form->setContentsMargins(0, theme.scaled(4.0), 0, 0);
    form->setHorizontalSpacing(theme.scaled(10.0));
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    m_pin = new QLineEdit(m_advanced);
    m_pin->setObjectName("nativePeerFingerprint");
    m_pin->setAccessibleName(QStringLiteral("对方设备指纹"));
    m_pin->setFont(diagMono);
    m_pin->setMaxLength(64);
    m_pin->setFocusPolicy(Qt::ClickFocus);
    m_pin->setPlaceholderText(QStringLiteral("留空使用确认码；兼容验证可填完整指纹"));
    auto* pinLabel = new Label(QStringLiteral("对端指纹"), TextRole::kCaption, m_advanced);
    form->addRow(pinLabel, m_pin);
    advanced->addLayout(form);
    layout->addWidget(m_advanced);
    m_advanced->hide();
    connect(advancedToggle, &QAbstractButton::toggled, this, [this, advancedToggle](bool checked) {
        m_advanced->setVisible(checked);
        advancedToggle->setIcon(checked ? Icon::kChevronDown : Icon::kChevronRight);
    });
    layout->addStretch(1);
    scroll->setWidget(content);
    outer->addWidget(scroll, 1);

    // Sticky footer: secondary actions left, the step's primary action right.
    // The footer is outside the scroll area so the primary action is reachable at
    // 150% text scale without scrolling to the end of the form.
    auto* footer = new QWidget(this);
    auto* footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(margin, theme.scaled(t.spaceSm), margin,
                                     theme.scaled(t.spaceMd));
    footerLayout->setSpacing(theme.scaled(t.spaceSm));
    for (Button* secondary : {m_disconnect, m_reject, m_remove}) {
        secondary->setParent(footer);
        secondary->setFocusPolicy(Qt::NoFocus);
        footerLayout->addWidget(secondary);
    }
    footerLayout->addStretch(1);
    m_closeButton->setParent(footer);
    footerLayout->addWidget(m_closeButton);
    m_confirm->setParent(footer);
    footerLayout->addWidget(m_confirm);
    m_connect->setParent(footer);
    footerLayout->addWidget(m_connect);
    outer->addWidget(footer);
    connect(m_prepare, &QAbstractButton::clicked, this, [this] { prepare_identity(); });
    connect(m_connect, &QAbstractButton::clicked, this, [this] {
        m_failedCandidateKey.clear();
        m_failedCandidateMessage.clear();
        if (m_activeCandidateKey.isEmpty()) {
            m_activeCandidateKey = m_target_peer.isEmpty()
                                       ? QStringLiteral("manual")
                                       : QStringLiteral("peer:%1").arg(m_target_peer);
        }
        connect_node();
    });
    connect(m_confirm, &QAbstractButton::clicked, this, [this] {
        if (m_session) m_session->confirm_pairing(true);
        m_confirmed = true;
        refresh();
    });
    connect(m_reject, &QAbstractButton::clicked, this, [this] {
        m_reconnect = false;
        if (m_session) m_session->confirm_pairing(false);
        refresh();
    });
    connect(m_disconnect, &QAbstractButton::clicked, this, &NativeConnectionDialog::disconnect_node);
    connect(m_remove, &QAbstractButton::clicked, this, [this] {
        remove_peer(m_target_peer, device_name());
    });
    connect(close, &QAbstractButton::clicked, this, [this] {
        if (m_receiveLeaseGeneration) finishReceiveLease(m_receiveLeaseGeneration, false);
        else if (isModal()) reject();
        else hide();
    });
    connect(m_discover, &QAbstractButton::clicked, this, [this] {
        if (m_discover->property("stsyncManualRefresh").toBool()) return;
        m_failedCandidateKey.clear();
        m_failedCandidateMessage.clear();
        if (startDiscovery()) {
            m_discover->setProperty("stsyncManualRefresh", true);
            m_discover->setText(QStringLiteral("刷新中"));
            m_discover->setSpinning(true);
            m_report = QStringLiteral("正在查找手机，请保持手机应用打开。");
        } else {
            m_discover->flashFeedback(Icon::kAlert, Button::FeedbackTone::kDanger, 1500);
            m_report = QStringLiteral("暂时找不到设备，请检查 Wi-Fi 或使用手动连接。");
        }
        refresh();
    });
    connect(&m_discovery, &NativeDiscovery::finished, this, [this] {
        if (m_discover->property("stsyncManualRefresh").toBool()) {
            m_discover->setProperty("stsyncManualRefresh", false);
            m_discover->setSpinning(false);
            m_discover->setText(QStringLiteral("刷新"));
            m_discover->flashFeedback(Icon::kCheck, Button::FeedbackTone::kSuccess, 1200);
        }
        if(m_session && m_session->state()!=NativeSession::State::Failed &&
           m_session->state()!=NativeSession::State::Closed)return;
        m_report=m_discovery.candidates().isEmpty()
            ? QStringLiteral("未找到附近设备，可输入手机地址连接。")
            : QStringLiteral("查找完成，请选择手机。");
        refresh();
    });
    connect(&m_discovery, &NativeDiscovery::changed, this, [this] {
        const auto& theme = Theme::instance();
        const int rowH = theme.scaled(58.0);
        struct RowSpec {
            QString key;
            QString title;
            QString subtitle;
            bool trusted = false;
            QString peerId;
            QString host;
            int port = 0;
            QString service;
        };
        QVector<RowSpec> specs;
        QSet<QString> savedServices;
        QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
        for (auto it = m_identity.peers.cbegin(); it != m_identity.peers.cend(); ++it) {
            const auto service = settings.value(it.key() + "/service").toString();
            if (!service.isEmpty()) savedServices.insert(service);
            const auto alias = settings.value(it.key() + "/alias").toString().trimmed();
            const auto rawName = settings.value(it.key() + "/name", QStringLiteral("已保存的手机")).toString();
            const auto name = alias.isEmpty() ? rawName : alias;
            const QString peerId = it.key();
            specs.push_back({QStringLiteral("peer:%1").arg(peerId), name, QStringLiteral("已配对设备"),
                             true, peerId, QString(), 0, service});
        }
        auto candidates = m_discovery.candidates();
        std::stable_sort(candidates.begin(), candidates.end(), [](const NativeCandidate& a, const NativeCandidate& b) {
            return a.address.protocol() == QAbstractSocket::IPv4Protocol && b.address.protocol() != QAbstractSocket::IPv4Protocol;
        });
        QSet<QString> seen;
        for (const auto& candidate : candidates) {
            if (seen.contains(candidate.service)) continue;
            seen.insert(candidate.service);
            if (m_reconnect && !m_service.isEmpty() && candidate.service == m_service) {
                // An address hint never changes the saved authentication pin.
                m_host->setText(candidate.address.toString()); m_port->setValue(candidate.port);
            }
            if (savedServices.contains(candidate.service)) continue;
            const auto name = candidate.service.section("._stsync", 0, 0);
            const QString hostStr = candidate.address.toString();
            specs.push_back({QStringLiteral("svc:%1").arg(candidate.service), name,
                             QStringLiteral("局域网设备  %1").arg(hostStr), false, QString(),
                             hostStr, candidate.port, candidate.service});
        }

        // Preserve existing row widgets (and any active spinner animation) when the roster is unchanged.
        QStringList nextKeys;
        nextKeys.reserve(specs.size());
        for (const auto& s : specs) {
            nextKeys.push_back(s.key + QLatin1Char('|') + s.title + QLatin1Char('|') + s.subtitle);
        }
        const QString fingerprint = nextKeys.isEmpty() ? QStringLiteral("<empty>") : nextKeys.join(QLatin1Char('\n'));
        if (m_candidates->property("stsyncRosterFp").toString() == fingerprint) {
            using State = NativeSession::State;
            const bool active = m_session && m_session->state() != State::Failed && m_session->state() != State::Closed;
            const bool retrying = m_retry_at != 0 || (m_retries > 0 && active);
            updateCandidateRowStates((active && !authenticated()) || m_retry_at != 0, retrying);
            return;
        }
        m_candidates->setProperty("stsyncRosterFp", fingerprint);
        m_candidates->clear();
        for (const auto& s : specs) {
            auto* item = new QListWidgetItem(m_candidates);
            item->setSizeHint(QSize(0, rowH));
            if (s.trusted) {
                item->setData(Qt::UserRole + 2, s.peerId);
                m_candidates->setItemWidget(
                    item,
                    new CandidateRowWidget(
                        s.key, s.title, s.subtitle, true,
                        [this, peerId = s.peerId]() {
                            m_failedCandidateKey.clear();
                            m_failedCandidateMessage.clear();
                            m_activeCandidateKey = QStringLiteral("peer:%1").arg(peerId);
                            select_saved_peer(peerId);
                            connect_node();
                        },
                        [this, peerId = s.peerId, name = s.title]() { remove_peer(peerId, name); },
                        m_candidates));
            } else {
                item->setData(Qt::UserRole, s.host);
                item->setData(Qt::UserRole + 1, s.port);
                item->setData(Qt::UserRole + 3, s.service);
                m_candidates->setItemWidget(
                    item,
                    new CandidateRowWidget(
                        s.key, s.title, s.subtitle, false,
                        [this, hostStr = s.host, portVal = s.port, svcStr = s.service]() {
                            m_failedCandidateKey.clear();
                            m_failedCandidateMessage.clear();
                            m_activeCandidateKey = QStringLiteral("svc:%1").arg(svcStr);
                            m_target_peer.clear();
                            m_service = svcStr;
                            m_host->setText(hostStr);
                            m_port->setValue(portVal);
                            m_pin->clear();
                            connect_node();
                        },
                        {},
                        m_candidates));
            }
        }
        if (m_candidates->count() == 0) {
            auto* empty = new QListWidgetItem(m_candidates);
            empty->setFlags(Qt::NoItemFlags);
            empty->setSizeHint(QSize(0, theme.scaled(64.0)));
            auto* emptyWidget = new QWidget(m_candidates);
            emptyWidget->setStyleSheet(QStringLiteral("background: transparent;"));
            auto* ev = new QVBoxLayout(emptyWidget);
            ev->setContentsMargins(theme.scaled(12.0), theme.scaled(10.0),
                                   theme.scaled(12.0), theme.scaled(10.0));
            ev->setSpacing(theme.scaled(2.0));
            auto* l1 = new Label(QStringLiteral("暂未发现附近手机"), TextRole::kSecondary, emptyWidget);
            l1->setAlignment(Qt::AlignCenter);
            auto* l2 = new Label(QStringLiteral("请确认手机已打开「同步」页，或点击下方手动输入地址"),
                                 TextRole::kCaption, emptyWidget);
            l2->setAlignment(Qt::AlignCenter);
            ev->addWidget(l1);
            ev->addWidget(l2);
            m_candidates->setItemWidget(empty, emptyWidget);
        }
        const int visibleRows = std::clamp(m_candidates->count(), 1, 3);
        const int gap = m_candidates->spacing();
        m_candidates->setFixedHeight(visibleRows * rowH + (visibleRows + 1) * gap + theme.scaled(4.0));
        using State = NativeSession::State;
        const bool active = m_session && m_session->state() != State::Failed && m_session->state() != State::Closed;
        const bool retrying = m_retry_at != 0 || (m_retries > 0 && active);
        updateCandidateRowStates((active && !authenticated()) || m_retry_at != 0, retrying);
    });
    connect(m_candidates, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        using State = NativeSession::State;
        const bool active = m_session && m_session->state() != State::Failed && m_session->state() != State::Closed;
        if (m_disconnect_pending || active || m_retry_at != 0) return;
        m_failedCandidateKey.clear();
        m_failedCandidateMessage.clear();
        if (!item->data(Qt::UserRole + 2).toString().isEmpty()) {
            const QString peerId = item->data(Qt::UserRole + 2).toString();
            m_activeCandidateKey = QStringLiteral("peer:%1").arg(peerId);
            select_saved_peer(peerId);
        } else {
            m_target_peer.clear(); m_service = item->data(Qt::UserRole + 3).toString();
            m_activeCandidateKey = QStringLiteral("svc:%1").arg(m_service);
            m_host->setText(item->data(Qt::UserRole).toString());
            m_port->setValue(item->data(Qt::UserRole + 1).toInt());
            m_pin->clear();
        }
        connect_node();
    });
    if (QFile::exists(m_path)) {
        QString error;
        if (!load_native_identity(m_path, &m_identity, &error)) m_diagnostic = error;
    }
    connect(&m_timer, &QTimer::timeout, this, &NativeConnectionDialog::maintainConnection);
    m_displayTimer.setInterval(100);
    connect(&m_displayTimer, &QTimer::timeout, this, [this] {
        requestDisplaySnapshot();
        refreshDisplay();
    });
    connect(&m_displayWatcher, &QFutureWatcher<StoreDisplaySnapshot>::finished, this, [this] {
        m_displayInFlight = false;
        const auto snapshot = m_displayWatcher.result();
        syncDisplayContext();
        if (isVisible() && snapshot.generation == m_displayGeneration &&
            snapshot.target_peer == m_target_peer &&
            snapshot.share_peer == (authenticated() ? m_session->peer_id() : QString())) {
            m_displaySnapshot = snapshot;
            refreshDisplay();
        }
        const bool pending = m_displayPending;
        m_displayPending = false;
        if (pending && isVisible()) requestDisplaySnapshot();
    });
    m_timer.start(100);
    QTimer::singleShot(0, this, [this] {
        if (m_applicationClosing) return;
        if (m_identity.certificate.isNull()) prepare_identity();
        startDiscovery();
        QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
        const auto id = settings.value("last").toString();
        if (!m_loopbackOnly && m_identity.peers.contains(id)) {
            m_activeCandidateKey = QStringLiteral("peer:%1").arg(id);
            select_saved_peer(id);
            connect_node();
        }
    });
    refresh();
}

NativeConnectionDialog::~NativeConnectionDialog() {
    m_displayTimer.stop();
    invalidateDisplaySnapshot();
    // Presentation workers own only values and their promise. Destroying the
    // watcher disconnects delivery; no GUI-thread wait for store I/O is needed.
    m_discovery.stop();
    if (m_worker) m_worker->wait();
    // The session is owned by the socket; drop it before the stores it points at
    // are destroyed with this dialog.
    m_session = nullptr;
    m_socket.reset();
}

bool NativeConnectionDialog::operationBusy() const {
    return m_captureAuthorizing || m_deploymentActive || m_paired_stage_active || m_worker != nullptr || m_disconnect_pending ||
        m_batch_receiving || m_receiveLeaseFinishing || (m_session && m_session->file_busy());
}

bool NativeConnectionDialog::beginReceiveLease(quint64 generation, const QString& destination, QString* error) {
    if (!generation || m_receiveLeaseGeneration || m_applicationClosing || operationBusy()) {
        if (error) *error = QStringLiteral("连接仍有未完成操作，未改变当前接收位置。");
        return false;
    }
    const QFileInfo root(destination);
    if (!root.isDir() || root.isSymLink() || !QDir::isAbsolutePath(destination)) {
        if (error) *error = QStringLiteral("首次接收暂存目录不可用。");
        return false;
    }
    invalidateDisplaySnapshot();
    m_receiveLeaseGeneration = generation;
    m_receiveLeaseRoot = root.canonicalFilePath();
    m_previousModality = windowModality();
    m_receiveLeaseCancelled = m_receiveLeaseFinishing = false;
    m_destination = m_forced_destination = m_receiveLeaseRoot;
    hide();
    setWindowModality(Qt::ApplicationModal);
    m_closeButton->setText(QStringLiteral("返回首次设置"));
    emit sessionAuthorityChanged();
    refresh();
    return true;
}

QVector<NativeTaskRecord> NativeConnectionDialog::receiveLeaseRecords() const {
    QVector<NativeTaskRecord> result;
    if (m_receiveLeaseCancelled || m_batch_incomplete || !m_tasks || !m_tasks->usable() || m_target_peer.isEmpty()) return result;
    const QString root = QFileInfo(m_receiveLeaseRoot).canonicalFilePath();
    if (root.isEmpty()) return result;
    // Filter by this request's fresh staging root before choosing a task group;
    // historical receipts from another request cannot satisfy this lease.
    const auto records = m_tasks->query(m_target_peer, {}, QStringLiteral("receive"), 4096);
    for (const auto& record : records) {
        const QFileInfo staged(record.staged_content_path);
        const QString path = staged.canonicalFilePath();
        if (record.state != QStringLiteral("verified") || staged.isSymLink() ||
            !staged.isFile() || !path.startsWith(root + QLatin1Char('/'))) continue;
        if (!result.isEmpty() && (record.mapping_id != result.first().mapping_id || record.root_id != result.first().root_id)) continue;
        result.push_back(record);
    }
    return result;
}

void NativeConnectionDialog::finishReceiveLease(quint64 generation, bool cancelled) {
    if (!generation || generation != m_receiveLeaseGeneration) return;
    m_receiveLeaseCancelled = m_receiveLeaseCancelled || cancelled;
    if (m_receiveLeaseFinishing) return;
    m_receiveLeaseFinishing = true;
    m_closeButton->setText(QStringLiteral("正在结束接收…"));
    m_closeButton->setEnabled(false);
    // Stop batch advancement and reconnect before letting the existing session
    // drain. Even a completed worker remains exclusive until publication ends.
    if (m_batch_receiving || m_disconnect_pending || (m_session && m_session->file_busy())) disconnect_node();
    completeReceiveLeaseIfDrained();
    QTimer::singleShot(0, this, &NativeConnectionDialog::refresh);
}

void NativeConnectionDialog::completeReceiveLeaseIfDrained() {
    if (!m_receiveLeaseGeneration || !m_receiveLeaseFinishing || m_worker ||
        m_disconnect_pending || m_batch_receiving || (m_session && m_session->file_busy())) return;
    const auto generation = m_receiveLeaseGeneration;
    const bool cancelled = m_receiveLeaseCancelled;
    const auto records = receiveLeaseRecords();
    hide();
    setWindowModality(m_previousModality);
    // The selected peer may already be B while the displayed ordinary
    // destination still belongs to A, including during B's handshake. Do not
    // restore that snapshot or a caller's forced destination. Only a currently
    // authenticated identity may resolve its own saved ordinary destination.
    m_forced_destination.clear();
    m_destination = ordinaryReceiveDestination(authenticated() ? m_session->peer_id() : QString());
    // A stale status report must not suppress the normal Ready transition
    // when a handshake finishes after the lease has already returned.
    m_report.clear();
    m_receiveLeaseRoot.clear();
    m_receiveLeaseGeneration = 0;
    m_receiveLeaseFinishing = m_receiveLeaseCancelled = false;
    m_closeButton->setText(QStringLiteral("关闭"));
    m_closeButton->setEnabled(true);
    emit sessionAuthorityChanged();
    QTimer::singleShot(0, this, [this, generation, records, cancelled] {
        emit receiveLeaseFinished(generation, records, cancelled);
    });
}

QString NativeConnectionDialog::ordinaryReceiveDestination(const QString& authenticatedPeer) const {
    if (authenticatedPeer.isEmpty()) return {};
    QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
    return settings.value(authenticatedPeer + "/destination").toString();
}

void NativeConnectionDialog::setReceiveDestination(const QString& path) {
    if (m_applicationClosing || m_receiveLeaseGeneration || operationBusy()) {
        m_report = QStringLiteral("当前操作尚未结束，请稍后再更改接收目录。");
        refresh();
        return;
    }
    const auto destination = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    m_forced_destination = destination;
    m_destination = m_forced_destination;
}

QVector<NativeTaskRecord> NativeConnectionDialog::latestVerifiedReceivedTasks() const {
    if (m_batch_receiving || m_batch_incomplete || m_target_peer.isEmpty() ||
        m_tasks == nullptr || !m_tasks->usable()) return {};
    const QVector<NativeTaskRecord> records =
        m_tasks->query(m_target_peer, {}, QStringLiteral("receive"), 4096);
    const auto newest = std::find_if(records.cbegin(), records.cend(), [](const auto& record) {
        return record.state == QStringLiteral("verified");
    });
    if (newest == records.cend()) return {};
    QVector<NativeTaskRecord> result;
    for (const NativeTaskRecord& record : records) {
        if (record.state == QStringLiteral("verified") &&
            record.mapping_id == newest->mapping_id && record.root_id == newest->root_id) {
            result.push_back(record);
        }
    }
    return result;
}

void NativeConnectionDialog::receive_next_batch_file() {
    if (!m_batch_receiving || m_session == nullptr ||
        m_session->state() != NativeSession::State::Ready) {
        m_batch_receiving = false;
        m_batch_waiting_file = false;
        m_receive_current_index = -1;
        m_batch_incomplete = true;
        m_batch_result = QStringLiteral("已校验暂存 %1 项，失败 %2 项。接收内容仍在暂存区。")
                             .arg(m_receive_queue_completed).arg(m_receive_queue_failed);
        m_file_status->setText(m_batch_result);
        return;
    }
    if (m_session->file_busy()) return;
    while (m_receive_queue_cursor < m_receive_queue.size()) {
        const int row = m_receive_queue.at(m_receive_queue_cursor++);
        if (row < 0 || row >= static_cast<int>(m_session->manifest().entries.size())) {
            ++m_receive_queue_failed;
            continue;
        }
        m_receive_current_index = row;
        m_file_list->setCurrentRow(row);
        if (m_session->receive_file(static_cast<std::size_t>(row), m_destination)) {
            m_batch_waiting_file = true;
            m_file_status->setText(QStringLiteral("正在接收第 %1 / %2 项…")
                                      .arg(m_receive_queue_cursor).arg(m_receive_queue.size()));
            return;
        }
        ++m_receive_queue_failed;
    }
    m_batch_receiving = false;
    m_batch_waiting_file = false;
    m_receive_current_index = -1;
    m_batch_incomplete = m_receive_queue_failed > 0;
    m_batch_result = QStringLiteral("已校验暂存 %1 项，失败 %2 项。接收内容仍在暂存区。")
                         .arg(m_receive_queue_completed).arg(m_receive_queue_failed);
    m_file_status->setText(m_batch_result);
}

void NativeConnectionDialog::advance_batch_receive() {
    if (!m_batch_receiving || m_session == nullptr || m_session->file_busy()) return;
    if (!m_batch_waiting_file) {
        receive_next_batch_file();
        return;
    }
    if (!m_session->received_path().isEmpty()) {
        ++m_receive_queue_completed;
    } else {
        ++m_receive_queue_failed;
    }
    m_batch_waiting_file = false;
    receive_next_batch_file();
}

void NativeConnectionDialog::select_saved_peer(const QString& id) {
    QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
    m_target_peer = id;
    m_service = settings.value(id + "/service").toString();
    m_host->setText(settings.value(id + "/host").toString());
    m_port->setValue(settings.value(id + "/port", 8443).toInt());
    m_pin->setText(m_identity.peers.value(id).certificate_sha256);
    for (const auto& candidate : m_discovery.candidates()) {
        if (candidate.service == m_service && candidate.address.protocol() == QAbstractSocket::IPv4Protocol) {
            m_host->setText(candidate.address.toString()); m_port->setValue(candidate.port); break;
        }
    }
}

bool NativeConnectionDialog::prepare_identity() {
    if (m_applicationClosing || m_receiveLeaseFinishing || m_worker || !m_identity.certificate.isNull()) return false;
    struct Result { bool ok{false}; NativeIdentity identity; QString error; };
    const auto result = std::make_shared<Result>();
    m_report = QStringLiteral("正在准备连接…");
    m_worker = QThread::create([path = m_path, result] {
        result->ok = ensure_native_identity(path, &result->identity, &result->error);
    });
    m_worker->setParent(this);
    connect(m_worker, &QThread::finished, this, [this, result] {
        m_worker->deleteLater(); m_worker = nullptr;
        if (result->ok) m_identity = result->identity;
        m_diagnostic = result->error;
        m_report = result->ok ? QStringLiteral("请选择手机。") : QStringLiteral("暂时无法准备连接，请重试或查看开发诊断。");
        refresh();
    });
    m_worker->start();
    refresh();
    return true;
}

namespace {
bool isStrictLanHost(const QString& host) {
    QHostAddress addr;
    if (!addr.setAddress(host)) return false;
    if (addr.isLoopback()) return true;
    bool ok = false;
    const quint32 v4 = addr.toIPv4Address(&ok);
    if (ok) {
        const quint8 a = static_cast<quint8>((v4 >> 24) & 0xFF);
        const quint8 b = static_cast<quint8>((v4 >> 16) & 0xFF);
        // RFC1918 private LAN + link-local + loopback
        return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
               (a == 169 && b == 254) || a == 127;
    }
    if (addr.protocol() == QAbstractSocket::IPv6Protocol) {
        const Q_IPV6ADDR v6 = addr.toIPv6Address();
        // Link-local fe80::/10 or ULA fc00::/7
        const bool linkLocal = (v6[0] == 0xFE) && ((v6[1] & 0xC0) == 0x80);
        const bool uniqueLocal = (v6[0] & 0xFE) == 0xFC;
        return linkLocal || uniqueLocal;
    }
    return false;
}

}  // namespace

bool NativeConnectionDialog::startDiscovery() {
    // All entry points (initial open, manual scan, retries and exit recovery)
    // share this guard. Do not create an mDNS socket in loopback-only mode.
    return !m_loopbackOnly && m_discovery.start();
}

bool NativeConnectionDialog::connectionTargetAllowed() const {
    const auto host = m_host->text().trimmed();
    // Exact literals only: no DNS, aliases, mapped addresses or scoped IPv6.
    if (m_loopbackOnly) {
        return host == QStringLiteral("127.0.0.1") || host == QStringLiteral("::1");
    }
    if (AppSettings::instance().strictLanOnly()) {
        return isStrictLanHost(host);
    }
    return !host.isEmpty();
}

bool NativeConnectionDialog::connect_node() {
    if (!connectionTargetAllowed()) {
        m_report = m_loopbackOnly
            ? QStringLiteral("仅本机模式拒绝此地址。")
            : QStringLiteral("已启用严格局域网防护：仅允许连接局域网私网地址。如需通过 VPN 或外部地址连接，请在设置「开发者选项」中关闭「严格限制仅局域网」。");
        refresh(); return false;
    }
    if (m_applicationClosing || m_receiveLeaseFinishing || !verification::network_allowed()) return false;
    const auto pin = m_pin->text().trimmed().toLower();
    const auto host = m_host->text().trimmed();
    if (m_disconnect_pending || m_worker || m_identity.certificate.isNull() || host.isEmpty() || host.contains('/') ||
        (!pin.isEmpty() && (pin.size() != 64 || QByteArray::fromHex(pin.toLatin1()).toHex() != pin.toLatin1()))) {
        m_report = QStringLiteral("请选择设备；手动连接时请检查地址与连接信息。");
        refresh(); return false;
    }
    m_retries = 0; m_reconnect = !m_target_peer.isEmpty(); m_retry_at = 0;
    begin_connection();
    refreshDisplay();
    return true;
}

void NativeConnectionDialog::begin_connection() {
    // Recheck at the actual connection boundary, including delayed retries.
    if (!connectionTargetAllowed()) {
        m_reconnect = false; m_retry_at = 0;
    m_activeCandidateKey.clear();
    m_failedCandidateKey.clear();
    m_failedCandidateMessage.clear();
        m_report = m_loopbackOnly
            ? QStringLiteral("仅本机模式拒绝此地址。")
            : QStringLiteral("已启用严格局域网防护：仅允许连接局域网私网地址。如需通过 VPN 或外部地址连接，请在设置「开发者选项」中关闭「严格限制仅局域网」。");
        refresh(); return;
    }
    invalidateDisplaySnapshot();
    if (m_applicationClosing || m_receiveLeaseFinishing || !verification::network_allowed()) return;
    if (m_batch_receiving) m_batch_incomplete = true;
    if (m_session && m_session->receive_worker_active()) {
        m_disconnect_pending = true; m_connect_after_drain = true;
        m_session->stop_receive();
        m_socket->abort();
        m_report = QStringLiteral("正在安全结束上次接收，完成后重新连接…");
        return;
    }
    m_session = nullptr; m_socket.reset();
    m_socket = std::make_unique<QSslSocket>();
    m_session = new NativeSession(*m_socket, m_path, m_pin->text().trimmed().toLower(), true, m_socket.get());
    connect(m_socket.get(), &QSslSocket::disconnected, this, &NativeConnectionDialog::sessionAuthorityChanged);
    // Attach before the TLS handshake so the hello advertises the serve side
    // (task.query) from the first message; grants later publish a capability
    // report.
    m_session->attach_share(m_shares.get(), &m_share_source);
    m_session->attach_task_store(m_tasks.get());
    m_session->set_remote_bootstrap_request_handler([this](const stsync::protocol::BootstrapMessage& request, QString* error){ return authorizeRemoteBootstrap(request,error); });
    m_session->set_event_handler([this](const QString& text) {
        emit sessionAuthorityChanged();
        m_share_event = text;
        if (text.contains(QStringLiteral("文件完成"))) {
            m_share_completed = true;
        }
        refresh();
    });
    emit sessionAuthorityChanged();
    m_report.clear(); m_last_ping = 0; m_confirmed = false; m_saved = false;
    m_list_loaded = false; m_file_list->clear();
    m_receive_queue.clear();
    m_batch_receiving = false;
    m_batch_waiting_file = false;
    m_receive_current_index = -1;
    m_batch_result.clear();
    m_share_event.clear();
    m_share_completed = false;
    m_share_error.clear();
    m_query_was_pending = false;
    m_task_list_loaded = false;
    m_remote_tasks->clear();
    m_remote_tasks->hide();
    m_remote_tasks_empty->setText(QStringLiteral("尚未查询手机任务。"));
    m_remote_tasks_empty->show();
    m_socket->connectToHostEncrypted(m_host->text().trimmed(), static_cast<quint16>(m_port->value()));
}

NativeSession* NativeConnectionDialog::pairedSyncSession() const {
    return !m_applicationClosing && !m_receiveLeaseGeneration && authenticated() &&
           m_session && m_session->can_paired_sync() ? m_session : nullptr;
}

NativeSession* NativeConnectionDialog::authenticatedSession() const {
    return !m_applicationClosing && !m_receiveLeaseGeneration && authenticated() ? m_session : nullptr;
}

bool NativeConnectionDialog::authenticated() const {
    return m_session && m_session->state() == NativeSession::State::Ready;
}
QString NativeConnectionDialog::status_text() const { return m_statusText; }
QString NativeConnectionDialog::connection_diagnostic() const {
    QString state = QStringLiteral("missing");
    if (m_session != nullptr) {
        switch (m_session->state()) {
        case NativeSession::State::Connecting: state = QStringLiteral("connecting"); break;
        case NativeSession::State::AwaitingConfirmation: state = QStringLiteral("awaiting_confirmation"); break;
        case NativeSession::State::Ready: state = QStringLiteral("ready"); break;
        case NativeSession::State::Failed: state = QStringLiteral("failed"); break;
        case NativeSession::State::Closed: state = QStringLiteral("closed"); break;
        }
    }
    return QStringLiteral("session=%1 sessionError=%2 socketState=%3 socketError=%4")
        .arg(state)
        .arg(m_session != nullptr ? m_session->error() : QStringLiteral("no session"))
        .arg(m_socket != nullptr ? static_cast<int>(m_socket->state()) : -1)
        .arg(m_socket != nullptr ? m_socket->errorString() : QStringLiteral("no socket"));
}

void NativeConnectionDialog::setSwitchMode(bool switching) {
    setWindowTitle(switching ? QStringLiteral("切换手机") : QStringLiteral("连接手机"));
    if (m_headerTitle != nullptr) {
        m_headerTitle->setText(switching ? QStringLiteral("切换手机") : QStringLiteral("连接手机"));
    }
}

void NativeConnectionDialog::disconnect_node() {
    invalidateCaptureAuthorization();
    invalidateDisplaySnapshot();
    m_reconnect = false; m_retry_at = 0;
    m_activeCandidateKey.clear();
    m_failedCandidateKey.clear();
    m_failedCandidateMessage.clear();
    if (m_batch_receiving) m_batch_incomplete = true;
    m_receive_queue.clear();
    m_batch_receiving = false;
    m_batch_waiting_file = false;
    m_receive_current_index = -1;
    m_connect_after_drain = false;
    if (m_session && m_session->receive_worker_active()) {
        m_disconnect_pending = true;
        m_session->stop_receive();
        m_socket->abort();
        m_report = QStringLiteral("连接已取消，正在安全结束接收…");
    } else {
        m_session = nullptr; m_socket.reset();
        m_report = QStringLiteral("已取消连接。此设备仍保留在列表中，可随时重新连接。");
        emit sessionAuthorityChanged();
    }
    refresh();
}

void NativeConnectionDialog::beginApplicationExit() {
    invalidateCaptureAuthorization();
    if (m_applicationClosing) return;
    m_applicationClosing = true;
    m_discoveryBeforeExit = m_discovery.running();
    m_connectionBeforeExit = m_session != nullptr || m_reconnect;
    if (m_receiveLeaseGeneration) finishReceiveLease(m_receiveLeaseGeneration, true);
    m_discovery.stop();
    disconnect_node();
}

bool NativeConnectionDialog::applicationExitReady() const {
    return m_receiveLeaseGeneration == 0 && m_worker == nullptr && !m_disconnect_pending &&
        (m_session == nullptr || !m_session->receive_worker_active());
}

void NativeConnectionDialog::resumeAfterCancelledExit() {
    if (!m_applicationClosing) return;
    m_applicationClosing = false;
    const bool discoveryRestored = !m_discoveryBeforeExit || startDiscovery();
    m_report = m_connectionBeforeExit
        ? QStringLiteral("连接已断开，可重新选择手机。")
        : QStringLiteral("已取消退出，可继续使用。");
    if (!discoveryRestored) m_report += QStringLiteral(" 自动恢复设备发现失败，可点击“查找附近设备”重试或手动连接。");
    m_discoveryBeforeExit = false;
    m_connectionBeforeExit = false;
    refresh();
}

void NativeConnectionDialog::done(int result) {
    if (m_receiveLeaseGeneration) {
        finishReceiveLease(m_receiveLeaseGeneration, result == QDialog::Rejected);
        return;
    }
    // A modeless connection window intentionally keeps its session when hidden.
    // Modal setup owns this dialog on the stack, so drain before exec returns.
    if (isModal() && m_session && m_session->receive_worker_active()) {
        m_done_after_drain = true; m_done_result = result;
        disconnect_node();
        return;
    }
    QDialog::done(result);
}

bool NativeConnectionDialog::share_active() const {
    if (!authenticated() || m_shares == nullptr) {
        return false;
    }
    NativeShareMapping mapping;
    return m_shares->mapping(m_session->peer_id(), &mapping) && mapping.active;
}

QString NativeConnectionDialog::share_status_text() const {
    return m_share_status != nullptr ? m_share_status->text() : QString();
}

bool NativeConnectionDialog::task_query_pending() const {
    return m_session != nullptr && m_session->query_pending();
}

QString NativeConnectionDialog::task_query_error() const {
    return m_session != nullptr ? m_session->query_error() : QString();
}

int NativeConnectionDialog::remote_task_count() const {
    return m_remote_tasks != nullptr ? m_remote_tasks->count() : 0;
}

bool NativeConnectionDialog::grant_share(const QString& path) {
    if (!authenticated() || m_shares == nullptr || path.isEmpty()) {
        m_share_error = QStringLiteral("请先连接这台手机，再选择要共享的文件夹。");
        refresh();
        return false;
    }
    NativeShareMapping mapping;
    QString error;
    if (!m_shares->grant(m_session->peer_id(), path, &mapping, &error)) {
        m_share_error = error;
        refresh();
        return false;
    }
    invalidateDisplaySnapshot();
    m_share_error.clear();
    m_share_event.clear();
    m_share_completed = false;
    if (!m_session->report_capabilities()) {
        m_share_error = QStringLiteral("共享已保存，但未能通知手机：%1").arg(m_session->error());
    } else {
        m_share_event = QStringLiteral("已授权共享：%1").arg(QFileInfo(path).fileName());
    }
    refresh();
    return true;
}

bool NativeConnectionDialog::stop_sharing() {
    if (!authenticated() || m_shares == nullptr) {
        return false;
    }
    QString error;
    if (!m_shares->revoke(m_session->peer_id(), &error)) {
        m_share_error = error;
        refresh();
        return false;
    }
    invalidateDisplaySnapshot();
    m_share_error.clear();
    m_share_event = QStringLiteral("已停止共享；此前的授权立即失效。");
    m_share_completed = false;
    m_session->report_capabilities();
    refresh();
    return true;
}

void NativeConnectionDialog::query_remote_tasks() {
    if (!authenticated() || m_session == nullptr) {
        m_share_error = QStringLiteral("请先连接这台手机，再查询其接收任务。");
        refresh();
        return;
    }
    const QString query_id = QStringLiteral("ui-") +
                             QString::number(QDateTime::currentMSecsSinceEpoch());
    QString error;
    if (!m_session->query_tasks(query_id, {}, QStringLiteral("receive"), &error)) {
        m_share_error = error;
        m_remote_tasks->hide();
        m_remote_tasks_empty->setText(logged_user_error(error));
        m_remote_tasks_empty->show();
        refresh();
        return;
    }
    m_share_error.clear();
    m_query_was_pending = true;
    m_remote_tasks_empty->setText(QStringLiteral("正在查询手机任务…"));
    m_remote_tasks_empty->show();
    m_remote_tasks->hide();
    refresh();
}

void NativeConnectionDialog::applyRemoteTasks() {
    if (m_remote_tasks == nullptr || m_session == nullptr) {
        return;
    }
    m_remote_tasks->clear();
    const QString error = m_session->query_error();
    if (!error.isEmpty()) {
        m_remote_tasks->hide();
        m_remote_tasks_empty->setText(logged_user_error(error));
        m_remote_tasks_empty->show();
        return;
    }
    const QVector<NativeTaskRecord> records = m_session->query_result();
    if (records.isEmpty()) {
        m_remote_tasks->hide();
        m_remote_tasks_empty->setText(QStringLiteral("手机没有接收任务。"));
        m_remote_tasks_empty->show();
        return;
    }
    m_remote_tasks_empty->hide();
    m_remote_tasks->show();
    for (const NativeTaskRecord& record : records) {
        QString state;
        if (record.state == QStringLiteral("verified")) {
            state = QStringLiteral("已校验");
        } else if (record.state == QStringLiteral("complete")) {
            state = QStringLiteral("已完成");
        } else if (record.state == QStringLiteral("pending")) {
            state = QStringLiteral("接收中");
        } else if (record.state == QStringLiteral("failed")) {
            state = QStringLiteral("失败");
        } else if (record.state == QStringLiteral("interrupted")) {
            state = QStringLiteral("已中断");
        } else {
            state = record.state;
        }
        const double bytes = static_cast<double>(record.size_bytes);
        QString size;
        if (bytes >= 1024.0 * 1024.0) {
            size = QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1);
        } else if (bytes >= 1024.0) {
            size = QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
        } else {
            size = QStringLiteral("%1 字节").arg(record.size_bytes);
        }
        auto* item = new QListWidgetItem(
            QStringLiteral("%1  %2  %3").arg(record.path, state, size), m_remote_tasks);
        item->setToolTip(QStringLiteral("task=%1\nmapping=%2\nroot=%3\n摘要=%4")
                             .arg(record.task_id, record.mapping_id, record.root_id,
                                  record.digest));
    }
    m_share_event = QStringLiteral("手机上共 %1 项接收任务。").arg(records.size());
}

void NativeConnectionDialog::setTaskController(TaskController* tasks) {
    if(m_captureTasks!=tasks)invalidateCaptureAuthorization();
    m_captureTasks=tasks;
}
void NativeConnectionDialog::invalidateCaptureAuthorization() {
    ++m_captureContextRevision;
    if(m_capturePrompt)m_capturePrompt->reject();
}
bool NativeConnectionDialog::authorizeRemoteBootstrap(const stsync::protocol::BootstrapMessage& prepare,QString* error) {
    const auto deny=[error](const QString& text){if(error)*error=text;return false;};
    if(m_applicationClosing||m_captureAuthorizing||m_receiveLeaseGeneration||operationBusy()||!authenticated()||!m_session||!m_runner||!m_captureTasks||!m_shares||m_captureTasks->busy())
        return deny(QStringLiteral("酒馆正在处理另一项操作，请稍后重试。"));
    const auto* instance=m_profile.active_instance();
    if(!instance||!m_runner->spec()||!m_runner->spec()->verified_candidate||!m_runner->status().process_managed||m_runner->spec()->instance_id!=instance->instance_id)
        return deny(QStringLiteral("请先在电脑端打开要同步的酒馆。"));
    NativeShareMapping grant;
    QString detail;
    if(!m_shares->load(&detail)||!m_shares->mapping(m_session->peer_id(),&grant)||!grant.active)
        return deny(QStringLiteral("请先在电脑端将这个酒馆共享给手机。"));
    const auto instanceRoot=QFileInfo(QString::fromStdU16String(m_runner->spec()->instance_directory.u16string())).canonicalFilePath();
    const auto sharedRoot=QFileInfo(grant.root_path).canonicalFilePath();
#ifdef _WIN32
    constexpr auto rootCase=Qt::CaseInsensitive;
#else
    constexpr auto rootCase=Qt::CaseSensitive;
#endif
    if(instanceRoot.isEmpty()||sharedRoot.compare(instanceRoot,rootCase)!=0)
        return deny(QStringLiteral("请在电脑端共享整个酒馆文件夹，再重新同步。"));
    // A remembered device and its explicit whole-instance share are the user's
    // standing scope. A second modal approval adds no authority to that scope.
    // The session/hold still revalidate the peer, grant epoch and instance after
    // any reentrant UAC wait, and before publication. No account slices are used.
    const QPointer<NativeConnectionDialog> self(this);
    const QPointer<NativeSession> session=m_session;
    const QPointer<TavernRunner> runner=m_runner;
    const QPointer<TaskController> tasks=m_captureTasks;
    const auto shares=m_shares;
    m_captureAuthorizing=true;
    const bool started=session->start_authorized_bootstrap_capture(*runner,*tasks,shares,QString{},prepare,error);
    if(self)self->m_captureAuthorizing=false;
    return started;
}

bool NativeConnectionDialog::startLocalCompleteCapture(TaskController& tasks, const QString& user,
    const stsync::protocol::BootstrapMessage& prepare,
    std::function<void(bool, const QString&)> completion, QString* error) {
    if (!completion || !authenticated() || !m_session || !m_runner || !m_shares || operationBusy()) {
        if (error) *error = QStringLiteral("本地完整捕获需要已确认的连接、当前实例及空闲作业。");
        return false;
    }
    m_session->set_local_bootstrap_result_handler(std::move(completion));
    const QPointer<NativeSession> session(m_session);
    if (session->start_local_bootstrap_capture(*m_runner, tasks, m_shares, user, prepare, error)) return true;
    // UAC may dispatch events that destroy this dialog or replace its session.
    if(session&&!session->file_busy())session->set_local_bootstrap_result_handler({});
    return false;
}

void NativeConnectionDialog::cancelLocalCompleteCapture(const QString& job) {
    if (m_session) m_session->cancel_local_bootstrap_capture(job);
}

QString NativeConnectionDialog::device_name() const {
    const QString peer = m_session && authenticated() ? m_session->peer_id() : m_target_peer;
    if (!peer.isEmpty()) {
        QSettings settings(m_path + QStringLiteral(".connections.ini"), QSettings::IniFormat);
        const QString alias = settings.value(peer + QStringLiteral("/alias")).toString().trimmed();
        if (!alias.isEmpty()) {
            return alias;
        }
    }
    if (m_service.isEmpty()) {
        return QStringLiteral("手机");
    }
    QString raw = m_service.section(QStringLiteral("._stsync"), 0, 0).trimmed();
    for (const QString& suffix : {QStringLiteral(" · st-sync"), QStringLiteral("· st-sync"),
                                  QStringLiteral(" - st-sync"), QStringLiteral(" st-sync")}) {
        if (raw.endsWith(suffix, Qt::CaseInsensitive)) {
            raw.chop(suffix.size());
            raw = raw.trimmed();
        }
    }
    return raw.isEmpty() ? QStringLiteral("手机") : raw;
}

void NativeConnectionDialog::rename_device() {
    const QString peer = m_session && authenticated() ? m_session->peer_id() : m_target_peer;
    rename_peer(peer);
}

void NativeConnectionDialog::rename_peer(const QString& peer) {
    if (peer.isEmpty()) {
        return;
    }
    QSettings settings(m_path + QStringLiteral(".connections.ini"), QSettings::IniFormat);
    const QString currentAlias = settings.value(peer + QStringLiteral("/alias")).toString().trimmed();
    const QString rawName = settings.value(peer + QStringLiteral("/name"), QStringLiteral("已配对设备")).toString();
    const QString currentDisplay = currentAlias.isEmpty() ? rawName : currentAlias;
    bool ok = false;
    const QString next = QInputDialog::getText(
        this, QStringLiteral("修改设备备注"), QStringLiteral("设备备注（留空恢复默认名称）："),
        QLineEdit::Normal, currentDisplay, &ok);
    if (!ok) {
        return;
    }
    const QString trimmed = next.trimmed();
    if (trimmed.isEmpty()) {
        settings.remove(peer + QStringLiteral("/alias"));
    } else {
        settings.setValue(peer + QStringLiteral("/alias"), trimmed);
    }
    refreshDisplay();
    emit connectionStateChanged(m_summary);
}

void NativeConnectionDialog::remove_paired_peer(const QString& peerId, const QString& displayName) {
    remove_peer(peerId, displayName);
}

void NativeConnectionDialog::open_file_transfer_for_peer(const QString& peerId) {
    show();
    raise();
    activateWindow();
    if (!peerId.isEmpty() && !(m_session && authenticated() && m_session->peer_id() == peerId)) {
        select_saved_peer(peerId);
    }
    if (m_transferToggle != nullptr && m_transferPanel != nullptr &&
        m_session && authenticated() && m_session->peer_id() == peerId) {
        m_transferToggle->setChecked(true);
        m_transferPanel->setVisible(true);
    }
}

void NativeConnectionDialog::setDeploymentContext(const Profile& profile, TavernRunner* runner) {
    invalidateCaptureAuthorization();
    if (m_receiveLeaseGeneration || m_deploymentActive) return;
    if (m_session && m_session->receive_worker_active() &&
        (m_profile.profile_id != profile.profile_id || m_profile.data_space_root != profile.data_space_root ||
         m_profile.active_instance_id() != profile.active_instance_id())) disconnect_node();
    m_profile = profile;
    m_runner = runner;
    ensureDefaultTavernShare();
    invalidateDisplaySnapshot();
    refresh();
}

void NativeConnectionDialog::ensureDefaultTavernShare() {
    if (!authenticated() || m_session == nullptr || m_shares == nullptr) return;
    const auto* active = m_profile.active_instance();
    if (active == nullptr || m_profile.data_space_root.empty() || active->relative_path.empty()) return;
    NativeShareMapping existing;
    if (m_shares->mapping(m_session->peer_id(), &existing) && existing.active) return;
    const QString activeDir = QDir::toNativeSeparators(
        QString::fromStdString(resolve_relative(m_profile.data_space_root, active->relative_path)));
    if (activeDir.isEmpty() || !QFileInfo(activeDir).isDir()) return;
    grant_share(activeDir);
}

void NativeConnectionDialog::applyDialogChromeStyle() {
    const auto& theme = Theme::instance();
    const auto& t = theme.tokens();
    const QString qss = QStringLiteral(
        "QDialog#nativeConnectionDialog { background: %1; }"
        "QDialog#nativeConnectionDialog QScrollArea { background: transparent; border: none; }"
        "QDialog#nativeConnectionDialog QScrollArea > QWidget > QWidget { background: transparent; }"
        "QDialog#nativeConnectionDialog QListWidget {"
        "  background: %2; border: 1px solid %3; border-radius: 12px; padding: 6px; outline: none;"
        "}"
        "QDialog#nativeConnectionDialog QListWidget::item {"
        "  padding: 9px 12px; border-radius: 8px; color: %4;"
        "}"
        "QDialog#nativeConnectionDialog QListWidget::item:hover {"
        "  background: %5;"
        "}"
        "QDialog#nativeConnectionDialog QListWidget::item:selected {"
        "  background: %6; color: %7;"
        "}"
        "QDialog#nativeConnectionDialog QListWidget#nativeCandidates {"
        "  background: transparent; border: none; padding: 0px; outline: none;"
        "}"
        "QDialog#nativeConnectionDialog QListWidget#nativeCandidates::item {"
        "  background: transparent; border: none; padding: 0px;"
        "}"
        "QDialog#nativeConnectionDialog QListWidget#nativeCandidates::item:hover,"
        "QDialog#nativeConnectionDialog QListWidget#nativeCandidates::item:selected {"
        "  background: transparent; border: none;"
        "}"
        "QLabel#nativeConfirmationCode {"
        "  background: %2; border: 1px solid %3; border-radius: 14px; padding: 14px 20px; color: %4;"
        "}"
        "QWidget#nativeDiagnostics {"
        "  background: %8; border: 1px solid %3; border-radius: 10px;"
        "}"
        "QLineEdit#nativePeerFingerprint {"
        "  background: %2; border: 1px solid %3; border-radius: 7px; padding: 5px 9px; color: %4;"
        "}")
        .arg(t.window.name(QColor::HexArgb),
             t.surfaceSunken.name(QColor::HexArgb),
             t.border.name(QColor::HexArgb),
             t.textPrimary.name(QColor::HexArgb),
             t.hover.name(QColor::HexArgb),
             t.accentSoft.name(QColor::HexArgb),
             t.accent.name(QColor::HexArgb),
             t.surface.name(QColor::HexArgb));
    setStyleSheet(qss);
}

void NativeConnectionDialog::refreshStagedTasks() {
    if (m_staged_tasks == nullptr || m_staged_status == nullptr ||
        m_deploy_received == nullptr) {
        return;
    }
    QVector<NativeTaskRecord> verified;
    if (m_displaySnapshot.tasks.available && !m_target_peer.isEmpty()) {
        const auto& records = m_displaySnapshot.tasks.received;
        for (const NativeTaskRecord& record : records) {
            if (record.state == QStringLiteral("verified")) verified.push_back(record);
        }
    }

    QStringList fingerprint_parts;
    for (const NativeTaskRecord& record : verified) {
        fingerprint_parts.push_back(record.task_id);
        fingerprint_parts.push_back(record.path);
        fingerprint_parts.push_back(QString::number(record.size_bytes));
    }
    const QString fingerprint = fingerprint_parts.join(QLatin1Char('|'));
    if (fingerprint != m_staged_fingerprint) {
        m_staged_fingerprint = fingerprint;
        m_staged_tasks->clear();
        for (const NativeTaskRecord& record : verified) {
            const double size = static_cast<double>(record.size_bytes);
            const QString size_text =
                size >= 1024.0 * 1024.0
                    ? QStringLiteral("%1 MB").arg(size / (1024.0 * 1024.0), 0, 'f', 1)
                    : size >= 1024.0
                          ? QStringLiteral("%1 KB").arg(size / 1024.0, 0, 'f', 1)
                          : QStringLiteral("%1 字节").arg(record.size_bytes);
            auto* item = new QListWidgetItem(
                QStringLiteral("%1（%2，已校验）").arg(record.path, size_text), m_staged_tasks);
            item->setData(Qt::UserRole, record.task_id);
        }
    }

    if (!m_displaySnapshot.tasks.available) {
        m_staged_status->setText(m_displaySnapshot.tasks.error.isEmpty()
            ? QStringLiteral("正在刷新暂存记录…")
            : QStringLiteral("暂存记录暂不可用：%1").arg(m_displaySnapshot.tasks.error));
        m_staged_tasks->hide();
    } else if (verified.isEmpty()) {
        m_staged_status->setText(QStringLiteral("暂无已校验暂存。接收成功只代表文件已校验并保留在暂存区。"));
        m_staged_tasks->hide();
    } else {
        m_staged_status->setText(
            QStringLiteral("有 %1 项已接收内容，选择一项即可同步到酒馆。")
                .arg(verified.size()));
        m_staged_tasks->show();
    }
    m_deploy_received->setEnabled(!m_receiveLeaseGeneration && !verified.isEmpty());
}

void NativeConnectionDialog::refreshShareSection(const NativeShareMapping& mapping, bool granted) {
    if (m_share_status == nullptr) {
        return;
    }
    const bool ready = authenticated();
    m_share_choose->setEnabled(ready && !granted);
    m_share_stop->setEnabled(granted);
    m_query_tasks->setEnabled(ready && m_session != nullptr &&
                              !m_session->query_pending() && !m_session->serving());
    if (!ready) {
        m_share_status->setText(QStringLiteral("连接手机后可授权共享文件夹。"));
        if (!m_share_error.isEmpty()) {
            m_share_result->setText(user_error_message(m_share_error));
        } else if (!m_share_event.isEmpty()) {
            m_share_result->setText(m_share_event);
        } else {
            m_share_result->clear();
        }
        m_share_detail->clear();
        m_share_progress->hide();
        m_share_progress_label->clear();
        if (m_remote_tasks != nullptr && m_remote_tasks->isVisible()) {
            m_remote_tasks->hide();
            m_remote_tasks_empty->setText(QStringLiteral("连接手机后可查询任务。"));
            m_remote_tasks_empty->show();
        }
        return;
    }
    if (granted) {
        m_share_status->setText(
            QStringLiteral("共享已开启：%1").arg(QFileInfo(mapping.root_path).fileName()));
        m_share_detail->setText(QStringLiteral("授权设备：%1，映射 %2，根 %3")
                                    .arg(device_name(), mapping.mapping_id.left(8),
                                         mapping.root_id.left(8)));
    } else {
        m_share_status->setText(QStringLiteral("尚未共享文件夹。"));
        m_share_detail->setText(
            QStringLiteral("选择文件夹后，手机会看到清单；文件只读，撤销共享立即失效。"));
    }
    const bool serving = m_session != nullptr && m_session->serving();
    m_share_progress->setVisible(serving);
    if (serving) {
        m_share_progress->setRange(0, 0);
        m_share_progress_label->setText(
            QStringLiteral("手机接收中：任务 %1，已确认 %2 块%3")
                .arg(m_session->serving_task_id().left(8))
                .arg(m_session->serve_chunks_acked())
                .arg(m_share_event.isEmpty() ? QString()
                                             : QStringLiteral("，") + m_share_event));
    } else {
        m_share_progress_label->clear();
    }
    // Result: prefer a direct error, then the newest local serve record, then the
    // last protocol event. The record store is what proves the phone's receipt.
    QString result;
    if (!m_share_error.isEmpty()) {
        result = user_error_message(m_share_error);
    } else if (!m_displaySnapshot.tasks.error.isEmpty()) {
        result = QStringLiteral("任务记录暂不可用：%1").arg(m_displaySnapshot.tasks.error);
    } else if (m_displaySnapshot.tasks.available && m_session != nullptr) {
        const auto& records = m_displaySnapshot.tasks.served;
        if (!records.isEmpty()) {
            const NativeTaskRecord& record = records.first();
            if (record.state == QStringLiteral("verified")) {
                result = QStringLiteral("最近结果：手机已接收「%1」（%2）")
                             .arg(record.path, format_byte_size(record.size_bytes));
            } else if (record.state == QStringLiteral("pending")) {
                result = QStringLiteral("最近任务：手机接收中「%1」已传输 %2 / %3")
                             .arg(record.path, format_byte_size(record.transferred_bytes),
                                  format_byte_size(record.size_bytes));
            } else if (record.state == QStringLiteral("failed") ||
                       record.state == QStringLiteral("interrupted")) {
                result = QStringLiteral("最近任务未完成「%1」，可在手机上重新接收。")
                             .arg(record.path);
            }
        }
    }
    if (result.isEmpty() && !m_share_event.isEmpty()) {
        result = m_share_event;
    }
    m_share_result->setText(result);

    const bool pending = m_session != nullptr && m_session->query_pending();
    if (m_query_was_pending && !pending) {
        applyRemoteTasks();
        m_task_list_loaded = true;
    }
    m_query_was_pending = pending;
}

void NativeConnectionDialog::remove_peer(QString id, QString displayName) {
    if (id.isEmpty()) return;
    const QString label = displayName.isEmpty() ? QStringLiteral("该设备") : displayName;
    QPointer<NativeConnectionDialog> guard(this);
    if (QMessageBox::question(
            this, QStringLiteral("移除设备？"),
            QStringLiteral("确定要移除「%1」吗？移除后，该设备将无法再访问或同步你的酒馆数据。").arg(label),
            QMessageBox::Yes | QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    if (!guard) return;
    if (m_target_peer == id) {
        disconnect_node();
    }
    QString error;
    if (!forget_native_peer(m_path, id, &error)) {
        m_diagnostic = error;
        m_report = QStringLiteral("移除失败，请重试或查看开发诊断。");
    } else {
        QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
        settings.remove(id);
        if (settings.value("last").toString() == id) settings.remove("last");
        load_native_identity(m_path, &m_identity, &error);
        if (m_target_peer == id) {
            m_target_peer.clear();
            m_pin->clear();
        }
        startDiscovery();
        m_report = QStringLiteral("已移除「%1」，再次连接时需要重新允许。").arg(label);
    }
    refresh();
}

void NativeConnectionDialog::showEvent(QShowEvent* event) {
    QDialog::showEvent(event);
    setFocus();
    invalidateDisplaySnapshot();
    m_displayTimer.start();
    refresh();
}

void NativeConnectionDialog::hideEvent(QHideEvent* event) {
    m_displayTimer.stop();
    invalidateDisplaySnapshot();
    QDialog::hideEvent(event);
}

void NativeConnectionDialog::invalidateDisplaySnapshot() {
    ++m_displayGeneration;
    m_displaySnapshot = {};
    m_displayPending = false;
}

void NativeConnectionDialog::syncDisplayContext() {
    const QString peer = authenticated() ? m_session->peer_id() : QString();
    if (m_displayTargetPeer != m_target_peer || m_displaySharePeer != peer) {
        invalidateDisplaySnapshot();
        m_displayTargetPeer = m_target_peer;
        m_displaySharePeer = peer;
    }
}

void NativeConnectionDialog::requestDisplaySnapshot() {
    if (!isVisible()) return;
    syncDisplayContext();
    if (m_displayInFlight) {
        m_displayPending = true;
        return;
    }
    m_displayPending = false;
    m_displayInFlight = true;
    StoreDisplaySnapshot request;
    request.generation = m_displayGeneration;
    request.target_peer = m_target_peer;
    request.share_peer = authenticated() ? m_session->peer_id() : QString();
    const QString path = m_path;
    auto promise = std::make_shared<QPromise<StoreDisplaySnapshot>>();
    m_displayWatcher.setFuture(promise->future());
    // The pool job captures no QWidget, socket, session, or live store. The
    // independent task store preserves the same disk lock and validation rules.
    QThreadPool::globalInstance()->start([path, request, promise]() mutable {
        promise->start();
        NativeTaskStore tasks(path + QStringLiteral(".tasks"));
        request.tasks = tasks.display_snapshot(request.target_peer, request.share_peer);
        promise->addResult(std::move(request));
        promise->finish();
    });
}

void NativeConnectionDialog::refresh() {
    QPointer<NativeConnectionDialog> guard(this);
    maintainConnection();
    if (!guard) return;
    requestDisplaySnapshot();
    refreshDisplay();
}

void NativeConnectionDialog::maintainConnection() {
    completeReceiveLeaseIfDrained();
    using State = NativeSession::State;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (m_disconnect_pending && (!m_session || !m_session->receive_worker_active())) {
        const bool reconnect = m_connect_after_drain;
        m_disconnect_pending = false; m_connect_after_drain = false;
        m_session = nullptr; m_socket.reset();
        if (m_done_after_drain) {
            m_done_after_drain = false;
            QDialog::done(m_done_result);
            return;
        }
        m_report = QStringLiteral("接收已安全结束，可重新连接。");
        if (reconnect) begin_connection();
    }
    const bool ended = m_session && (m_session->state() == State::Failed || m_session->state() == State::Closed);
    // Re-authentication failures must never silently rotate the saved identity.
    const auto error = m_session ? m_session->error() : QString{};
    const bool retryable = error.contains(QStringLiteral("超时")) || error.contains(QStringLiteral("连接中断")) ||
        (m_session && m_session->state() == State::Closed);
    if (!m_disconnect_pending && ended && m_reconnect && retryable && m_retries < 3) {
        if (m_retry_at == 0) { m_retry_at = now + (2000LL << m_retries); startDiscovery(); }
        if (now >= m_retry_at) { ++m_retries; m_retry_at = 0; begin_connection(); }
    }
    const bool endedNow = m_session && (m_session->state() == State::Failed || m_session->state() == State::Closed);
    const bool active = m_session && !endedNow;
    const bool waiting = active && m_session->state() == State::AwaitingConfirmation;
    advance_batch_receive();
    if (!m_report.isEmpty()) m_statusText = m_report;
    else if (m_session) {
        if (waiting) m_statusText = m_confirmed || m_session->trusted_peer() ? QStringLiteral("等待手机允许连接…") :
            QStringLiteral("请核对手机上的确认码。两端一致后允许连接；不同请拒绝。");
        else if (authenticated()) {
            m_activeCandidateKey.clear();
            m_failedCandidateKey.clear();
            m_failedCandidateMessage.clear();
            if (!m_saved) {
                QString ignored;
                load_native_identity(m_path, &m_identity, &ignored);
                m_target_peer = m_session->peer_id();
                m_pin->setText(native_fingerprint(m_socket->peerCertificate()));
                QSettings settings(m_path + ".connections.ini", QSettings::IniFormat);
                settings.setValue("last", m_target_peer);
                settings.setValue(m_target_peer + "/host", m_host->text());
                settings.setValue(m_target_peer + "/port", m_port->value());
                settings.setValue(m_target_peer + "/service", m_service);
                settings.setValue(m_target_peer + "/name", m_service.isEmpty() ? QStringLiteral("已保存的手机") : m_service.section("._stsync", 0, 0));
                m_destination = m_forced_destination.isEmpty()
                                    ? ordinaryReceiveDestination(m_session->peer_id())
                                    : m_forced_destination;
                m_saved = true; m_reconnect = true; m_retries = 0;
                ensureDefaultTavernShare();
                startDiscovery();
            }
            if (now - m_last_ping >= 15000) { m_session->ping(); m_last_ping = now; }
            m_statusText =
                QStringLiteral("已连接。可在“共享给手机”授权文件夹，或选择手机的共享内容。");
        } else if (endedNow) {
            m_diagnostic = error;
            if (m_retry_at == 0) {
                QString failedKey = m_activeCandidateKey;
                if (failedKey.isEmpty() && !m_target_peer.isEmpty()) {
                    failedKey = QStringLiteral("peer:%1").arg(m_target_peer);
                } else if (failedKey.isEmpty() && !m_service.isEmpty()) {
                    failedKey = QStringLiteral("svc:%1").arg(m_service);
                }
                if (!failedKey.isEmpty()) {
                    m_failedCandidateKey = failedKey;
                    m_failedCandidateMessage = retryable
                        ? QStringLiteral("设备未在线，请确认手机已打开「同步」页")
                        : QStringLiteral("未能确认连接，请检查设备后重试");
                }
                m_activeCandidateKey.clear();
            }
            m_statusText = m_retry_at != 0 ? QStringLiteral("正在重新连接，请保持手机应用打开…") :
                (retryable ? QStringLiteral("暂时无法连接。请检查两端 Wi-Fi，点击设备重试。") :
                QStringLiteral("未能确认连接。请在两端重新检查设备，必要时移除设备后重试。"));
        } else m_statusText = m_retries > 0 ? QStringLiteral("正在重新连接…") : QStringLiteral("正在连接手机…");
    } else m_statusText = QStringLiteral("请选择手机。");
    const auto summary = authenticated() ? QStringLiteral("已连接") : (m_retry_at != 0 || (m_retries > 0 && active)) ?
        QStringLiteral("正在重新连接") : active ? QStringLiteral("正在连接") : QStringLiteral("未连接");
    if (summary != m_summary) { m_summary = summary; emit connectionStateChanged(summary); }
}

void NativeConnectionDialog::transitionToStage(ViewStage nextStage) {
    if (nextStage == m_viewStage) return;
    const bool animate = (m_viewStage != ViewStage::kNone) && !Theme::instance().reduceMotion();
    m_viewStage = nextStage;

    QWidget* incoming = nullptr;
    if (m_deviceCard != nullptr) {
        const bool show = (nextStage == ViewStage::kDeviceList);
        m_deviceCard->setVisible(show);
        if (show) incoming = m_deviceCard;
    }
    if (m_confirmCard != nullptr) {
        const bool show = (nextStage == ViewStage::kConfirmCode);
        m_confirmCard->setVisible(show);
        if (show) incoming = m_confirmCard;
    }
    if (m_connectedCard != nullptr) {
        const bool show = (nextStage == ViewStage::kConnected);
        m_connectedCard->setVisible(show);
        if (show) incoming = m_connectedCard;
    }

    if (animate && incoming != nullptr) {
        auto* effect = new QGraphicsOpacityEffect(incoming);
        effect->setOpacity(0.0);
        incoming->setGraphicsEffect(effect);
        auto* anim = new QPropertyAnimation(effect, "opacity", incoming);
        anim->setDuration(220);
        anim->setStartValue(0.0);
        anim->setEndValue(1.0);
        anim->setEasingCurve(QEasingCurve::OutCubic);
        QPointer<QWidget> target(incoming);
        QPointer<QGraphicsOpacityEffect> effectGuard(effect);
        connect(anim, &QPropertyAnimation::finished, incoming, [target, effectGuard]() {
            if (target && effectGuard && target->graphicsEffect() == effectGuard) {
                target->setGraphicsEffect(nullptr);
            }
        });
        anim->start(QAbstractAnimation::DeleteWhenStopped);
    }
}

void NativeConnectionDialog::updateCandidateRowStates(bool connecting, bool retrying) {
    QString activeKey = m_activeCandidateKey;
    if (connecting && activeKey.isEmpty()) {
        if (!m_target_peer.isEmpty()) {
            activeKey = QStringLiteral("peer:%1").arg(m_target_peer);
        } else if (!m_service.isEmpty()) {
            activeKey = QStringLiteral("svc:%1").arg(m_service);
        }
    }
    bool matchedRow = false;
    for (int i = 0; i < m_candidates->count(); ++i) {
        QListWidgetItem* item = m_candidates->item(i);
        auto* row = dynamic_cast<CandidateRowWidget*>(m_candidates->itemWidget(item));
        if (row == nullptr) continue;
        if (connecting && !activeKey.isEmpty() && row->rowKey() == activeKey) {
            row->setConnectionState(
                CandidateRowWidget::RowState::kConnecting,
                QStringLiteral("正在连接…"),
                true);
            matchedRow = true;
        } else if (!connecting && !m_failedCandidateKey.isEmpty() && row->rowKey() == m_failedCandidateKey) {
            row->setConnectionState(CandidateRowWidget::RowState::kFailed, m_failedCandidateMessage, false);
            matchedRow = true;
        } else {
            row->setConnectionState(CandidateRowWidget::RowState::kIdle, QString(), connecting);
        }
    }

    if (m_inlineStatusRow != nullptr && m_inlineStatusLabel != nullptr) {
        const auto& t = Theme::instance().tokens();
        QString inlineText;
        QColor inlineColor = t.textSecondary;
        if (!matchedRow && connecting) {
            inlineText = retrying ? QStringLiteral("设备未响应，正在重试…") : QStringLiteral("正在连接手机…");
            inlineColor = t.accent;
        } else if (!matchedRow && !m_failedCandidateMessage.isEmpty()) {
            inlineText = m_failedCandidateMessage;
            inlineColor = t.danger;
        } else if (!connecting && !m_report.isEmpty() &&
                   (m_report.contains(QStringLiteral("拒绝")) || m_report.contains(QStringLiteral("检查")) ||
                    m_report.contains(QStringLiteral("无法")))) {
            inlineText = m_report;
            inlineColor = t.danger;
        }
        m_inlineStatusRow->setVisible(!inlineText.isEmpty());
        if (!inlineText.isEmpty()) {
            m_inlineStatusLabel->setText(inlineText);
            m_inlineStatusLabel->setStyleSheet(
                QStringLiteral("color: %1; background: transparent;").arg(inlineColor.name(QColor::HexArgb)));
        }
    }
}

void NativeConnectionDialog::refreshDisplay() {
    if (!isVisible()) return;
    syncDisplayContext();
    // Keep this nonblocking share read on the session's thread. Moving it to a
    // worker could contend with fail-closed publication permits in that thread.
    // One current mapping feeds both share presentation and diagnostics.
    NativeShareMapping mapping;
    const bool granted = authenticated() && m_shares &&
        m_shares->mapping(m_session->peer_id(), &mapping) && mapping.active;
    using State = NativeSession::State;
    const bool active = m_session && m_session->state() != State::Failed && m_session->state() != State::Closed;
    const bool waiting = active && m_session->state() == State::AwaitingConfirmation;
    const bool isAuth = authenticated();
    const bool inProgress = (active && !isAuth) || m_retry_at != 0;
    const bool retrying = m_retry_at != 0 || (m_retries > 0 && active && !isAuth);
    m_chooseDestination->setEnabled(!m_receiveLeaseGeneration && !operationBusy());
    const bool needsPrepare = !m_worker && m_identity.certificate.isNull();
    m_prepare->setEnabled(needsPrepare);
    m_prepare->setVisible(needsPrepare);
    m_discover->setEnabled(!inProgress && !isAuth && !m_worker);
    m_connect->setEnabled(!m_disconnect_pending && !m_worker && !m_identity.certificate.isNull() && !inProgress && !isAuth);
    m_host->setEnabled(!inProgress && !isAuth); m_port->setEnabled(!inProgress && !isAuth); m_pin->setReadOnly(inProgress || isAuth);
    m_candidates->setEnabled(!m_disconnect_pending && !isAuth);
    m_confirm->setEnabled(waiting && !m_confirmed && !m_session->trusted_peer());
    m_reject->setEnabled(waiting);
    m_disconnect->setEnabled(isAuth || inProgress);
    m_disconnect->setText(isAuth ? QStringLiteral("断开连接") : QStringLiteral("取消连接"));
    const bool canRemove = isAuth && !m_target_peer.isEmpty() && m_identity.peers.contains(m_target_peer);
    m_remove->setEnabled(canRemove);
    m_remove->setVisible(canRemove);
    if (m_headerTitle != nullptr) {
        m_headerTitle->setText(isAuth ? QStringLiteral("已连接设备") : windowTitle());
    }
    if (m_step_label != nullptr) {
        m_step_label->setVisible(!isAuth);
        if (!isAuth) {
            m_step_label->setText(
                waiting ? QStringLiteral("请核对手机与电脑上的确认码，确认一致后点击允许")
                        : QStringLiteral("在同一 Wi-Fi 下打开手机 ST-Sync「同步」页"));
        }
    }
    if (m_connectProgress != nullptr) {
        m_connectProgress->setVisible(false);
    }
    // iOS Bluetooth-style stages: stay on the device list with inline spinner while
    // connecting or retrying; smoothly transition only when pairing confirmation is
    // needed or when connected (hiding other devices until disconnected).
    const ViewStage targetStage = isAuth   ? ViewStage::kConnected
                                : waiting  ? ViewStage::kConfirmCode
                                           : ViewStage::kDeviceList;
    transitionToStage(targetStage);
    if (targetStage == ViewStage::kDeviceList) {
        updateCandidateRowStates(inProgress, retrying);
    }
    if (m_connectedSummary != nullptr && isAuth) {
        m_connectedSummary->setText(QStringLiteral("%1").arg(device_name()));
    }
    const bool hasStagedTasks = m_staged_tasks != nullptr && m_staged_tasks->count() > 0;
    if (m_transferToggle != nullptr) {
        m_transferToggle->setVisible(isAuth || hasStagedTasks);
    }
    if (m_transferPanel != nullptr && !isAuth && !hasStagedTasks && !m_transferToggle->isChecked()) {
        m_transferPanel->hide();
    }
    if (m_authorization != nullptr) {
        if (waiting) {
            m_authorization->setStatus(Icon::kAlert, QStringLiteral("等待手机允许"),
                                       StatusPill::Tone::kWarning);
            m_authorization->setVisible(true);
        } else {
            m_authorization->setVisible(false);
        }
    }
    if (m_device_info != nullptr) {
        QString device = m_target_peer.isEmpty()
                             ? (m_service.isEmpty()
                                    ? QStringLiteral("尚未选择设备")
                                    : m_service.section(QStringLiteral("._stsync"), 0, 0))
                             : device_name();
        if (authenticated()) {
            device += QStringLiteral("（共享内容由手机授权）");
        }
        m_device_info->setText(QStringLiteral("设备：%1").arg(device));
    }
    if (m_receive_progress != nullptr) {
        const bool receiving = authenticated() && m_session != nullptr && m_session->file_busy();
        m_receive_progress->setVisible(receiving);
        if (receiving) {
            std::uint64_t total = 0;
            const int row = m_file_list->currentRow();
            if (m_session->manifest_ready() && row >= 0 &&
                row < static_cast<int>(m_session->manifest().entries.size())) {
                total = m_session->manifest().entries[static_cast<std::size_t>(row)].size_bytes;
            }
            if (m_session->receive_worker_active()) total = m_session->receive_total_bytes();
            const std::uint64_t received = m_session->receive_preparing()
                ? m_session->receive_checked_bytes() : m_session->received_bytes();
            m_receive_progress->setRange(0, total == 0 ? 0 : 1000);
            m_receive_progress->setValue(
                total == 0 ? 0
                           : static_cast<int>(std::min<std::uint64_t>(1000, received * 1000 / total)));
        }
    }
    if (m_confirm != nullptr) {
        m_confirm->setVisible(waiting);
    }
    if (m_connect != nullptr) {
        m_connect->setVisible(!isAuth && !inProgress && (m_loopbackOnly || (m_manualBox != nullptr && m_manualBox->isVisible())));
    }
    if (m_reject != nullptr) {
        m_reject->setVisible(waiting);
    }
    if (m_disconnect != nullptr) {
        m_disconnect->setVisible(isAuth || inProgress);
    }
    m_files->setVisible(authenticated());
    m_read_files->setEnabled(authenticated() && m_session->can_read_files() && !m_session->file_busy());
    m_receive_file->setEnabled(authenticated() && !m_batch_receiving && !m_session->file_busy() &&
        m_session->manifest_ready() && !m_file_list->selectedItems().isEmpty() && !m_destination.isEmpty());
    m_select_all_files->setEnabled(authenticated() && m_session->manifest_ready() &&
                                   !m_session->file_busy() && m_file_list->count() > 0);
    if (authenticated()) {
        if (m_session->manifest_ready() && !m_list_loaded) {
            for (const auto& entry : m_session->manifest().entries)
                m_file_list->addItem(QStringLiteral("%1（%2）").arg(QString::fromStdString(entry.path), format_byte_size(entry.size_bytes)));
            m_list_loaded = true;
        }
        if (!m_session->can_read_files()) m_file_status->setText(QStringLiteral("这部手机暂未开放文件共享。请更新手机应用后重试。"));
        else if (!m_session->transfer_error().isEmpty()) m_file_status->setText(user_error_message(m_session->transfer_error()));
        else if (m_session->file_busy()) {
            if (m_session->receive_preparing()) {
                m_file_status->setText(QStringLiteral("正在复核上次接收… 已核对 %1 / %2")
                    .arg(format_byte_size(m_session->receive_checked_bytes()),
                         format_byte_size(m_session->receive_total_bytes())));
            } else if (m_session->receive_finishing()) {
                m_file_status->setText(QStringLiteral("正在校验并保存接收结果…"));
            } else if (m_session->receive_draining()) {
                m_file_status->setText(QStringLiteral("正在取消接收…"));
            } else if (m_batch_receiving) {
                m_file_status->setText(QStringLiteral("正在接收第 %1 / %2 项… 已接收 %3")
                    .arg(m_receive_queue_cursor).arg(m_receive_queue.size())
                    .arg(format_byte_size(m_session->received_bytes())));
            } else {
                m_file_status->setText(QStringLiteral("正在接收… 已接收 %1")
                    .arg(format_byte_size(m_session->received_bytes())));
            }
        }
        else if (!m_session->received_path().isEmpty())
            m_file_status->setText(QStringLiteral("已接收到：%1").arg(m_destination));
        else if (m_batch_result.isEmpty())
            m_file_status->setText(m_destination.isEmpty() ? QStringLiteral("请先在手机上选择同步内容，再选择电脑接收位置。") :
                QStringLiteral("接收位置：%1\n请选择要接收的文件。").arg(m_destination));
    }
    if (!m_batch_receiving && !m_batch_result.isEmpty()) m_file_status->setText(m_batch_result);
    refreshStagedTasks();
    m_local->setText(QStringLiteral("本机指纹：%1").arg(native_fingerprint(m_identity.certificate)));
    const QString peerFp = m_socket ? native_fingerprint(m_socket->peerCertificate()) : QString{};
    m_peer->setVisible(!peerFp.isEmpty());
    m_peer->setText(peerFp.isEmpty() ? QString{} : QStringLiteral("对端指纹：%1").arg(peerFp));
    m_code->setVisible(waiting);
    if (waiting) m_code->setText(m_session->confirmation_code().isEmpty() ?
        QStringLiteral("请在开发诊断中核对两端完整身份信息。") : m_session->confirmation_code());
    m_status->setText(m_statusText);
    // Technical details stay in the development diagnostics: full mapping/root
    // identities and the persisted store locations.
    QStringList diagLines;
    if (!m_diagnostic.trimmed().isEmpty()) {
        diagLines << m_diagnostic.trimmed();
    }
    if (m_shares != nullptr) {
        diagLines << QStringLiteral("共享记录：%1").arg(m_shares->record_path());
        if (authenticated() && granted) {
            diagLines << QStringLiteral("共享映射：%1").arg(mapping.mapping_id);
            diagLines << QStringLiteral("共享目录：%1（%2）").arg(mapping.root_id, mapping.root_path);
        }
    }
    if (m_tasks != nullptr) {
        const QString countText = m_displaySnapshot.tasks.available
                                      ? QStringLiteral("%1 条").arg(m_displaySnapshot.tasks.total_records)
                                      : QStringLiteral("待刷新");
        diagLines << QStringLiteral("任务记录（%1）：%2").arg(countText, m_tasks->record_path());
        if (!m_displaySnapshot.tasks.error.isEmpty()) {
            diagLines << m_displaySnapshot.tasks.error;
        }
    }
    m_diagnostics->setText(diagLines.join(QStringLiteral("\n")));
    refreshShareSection(mapping, granted);
}

}  // namespace stsync::desktop
