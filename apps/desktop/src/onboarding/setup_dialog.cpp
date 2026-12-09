#include "onboarding/setup_dialog.hpp"

#include <QAbstractButton>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPropertyAnimation>
#include <QSaveFile>
#include <QSet>
#include <QStackedWidget>
#include "runtime/app_state_paths.hpp"
#include <QStringList>
#include <QHash>
#include <QTemporaryDir>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <utility>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/directory_scan.hpp"
#include "engine/profile_store.hpp"
#include "engine/scope_names.hpp"
#include "engine/toolchain.hpp"
#include "pages/native_connection_dialog.hpp"
#include "app/native_connection_coordinator.hpp"
#include "runtime/native_task_store.hpp"
#include "widgets/modal_sheet.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/utf8.hpp"

namespace stsync::desktop {

// State of one detection run. The worker owns the payload until it publishes
// done; the dialog reads the payload only after that. Nothing here points back at
// the dialog, so a cancelled run can finish after the dialog is gone.
struct SetupDetectionRun {
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    std::atomic<int> scanned{0};

    std::mutex mutex;
    std::string current_path;
    ScanResult scan;
    std::vector<core::DirectoryObservation> observations;
    core::DetectionResult detection;
};

namespace {

// Text coming from the engine is UTF-8. A name the platform reported in the
// local code page (a directory the scan could not decode) is decoded with the
// local code page instead of showing replacement characters.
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

QString human_bytes(std::size_t bytes) {
    const double value = static_cast<double>(bytes);
    if (bytes < 1024) {
        return QStringLiteral("%1 字节").arg(bytes);
    }
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 KB").arg(value / 1024.0, 0, 'f', 1);
    }
    if (bytes < 1024ull * 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(value / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 GB").arg(value / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

bool path_is_within(const QString& child, const QString& parent) {
    QString normalized_parent = QDir::fromNativeSeparators(QDir::cleanPath(parent));
    if (!normalized_parent.endsWith(QLatin1Char('/'))) normalized_parent += QLatin1Char('/');
    const QString normalized_child = QDir::fromNativeSeparators(QDir::cleanPath(child));
#if defined(Q_OS_WIN)
    return normalized_child.startsWith(normalized_parent, Qt::CaseInsensitive);
#else
    return normalized_child.startsWith(normalized_parent, Qt::CaseSensitive);
#endif
}

QString describe_relative(const std::string& relative_path) {
    return relative_path.empty() ? QStringLiteral("所选目录本身") : text_from_utf8(relative_path);
}

QString describe_markers(const std::vector<core::LayoutMarker>& markers) {
    QStringList parts;
    for (const core::LayoutMarker marker : markers) {
        parts.append(text_from_utf8(label_for_marker(marker)));
    }
    if (parts.isEmpty()) {
        parts.append(QStringLiteral("无标记"));
    }
    return parts.join(QStringLiteral("、"));
}

QString default_profile_file() {
    const QString directory = app_state_directory(QStandardPaths::AppDataLocation);
    return QDir(directory).filePath(QStringLiteral("profile.json"));
}

// Canonical absolute directory used as the material space root. Without this the
// same space selected through two paths would produce two profiles.
QString canonical_directory(const QString& path) {
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    if (!canonical.isEmpty()) {
        return QDir::cleanPath(canonical);
    }
    return QDir::cleanPath(info.absoluteFilePath());
}

std::string profile_root_text(const QString& path) {
    return utf8_from_text(QDir::toNativeSeparators(path));
}

QString stable_id(const QString& prefix, const QString& seed) {
    const std::string digest = core::sha256_hex(utf8_from_text(seed));
    return prefix + QString::fromLatin1(digest.substr(0, 16).c_str());
}

QString utc_now() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

// Reads the checked out commit of a git worktree. The file is tiny and bounded;
// a missing or unusual worktree simply yields no commit instead of an error.
QString read_git_commit(const QString& instance_root) {
    QFile head(instance_root + QStringLiteral("/.git/HEAD"));
    if (!head.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }
    const QString text = QString::fromLatin1(head.read(512)).trimmed();
    if (text.isEmpty()) {
        return QString();
    }
    if (text.startsWith(QLatin1String("ref:"))) {
        const QString ref = text.mid(4).trimmed();
        if (ref.isEmpty() || ref.contains(QLatin1String(".."))) {
            return QString();
        }
        QFile ref_file(instance_root + QStringLiteral("/.git/") + ref);
        if (!ref_file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            return QString();
        }
        const QString value = QString::fromLatin1(ref_file.read(128)).trimmed();
        return value.size() >= 7 ? value.left(40) : QString();
    }
    return text.size() >= 7 ? text.left(40) : QString();
}

// Trailing path of the instance inside the material space, in the form the
// profile requires: a non empty, '/'-separated relative path.
std::string instance_relative_path(const core::TavernCandidate& candidate, const QString& leaf) {
    if (!candidate.relative_path.empty()) {
        return candidate.relative_path;
    }
    return utf8_from_text(leaf);
}

class StepSlideOverlay final : public QWidget {
public:
    StepSlideOverlay(const QPixmap& fromSnap, const QPixmap& toSnap, int direction,
                     QWidget* parent, std::function<void()> onDone = {})
        : QWidget(parent),
          m_from(fromSnap),
          m_to(toSnap),
          m_dir(direction >= 0 ? 1 : -1),
          m_onDone(std::move(onDone)) {
        setObjectName(QStringLiteral("stsyncStepSlideOverlay"));
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setGeometry(parent->rect());
        raise();
        show();

        m_timer = new QTimer(this);
        m_timer->setInterval(16);
        m_elapsed.start();
        connect(m_timer, &QTimer::timeout, this, [this] {
            const double raw = std::clamp(static_cast<double>(m_elapsed.elapsed()) / 220.0, 0.0, 1.0);
            const double inv = 1.0 - raw;
            m_progress = 1.0 - inv * inv * inv;
            if (raw >= 1.0) {
                m_timer->stop();
                hide();
                auto cb = std::move(m_onDone);
                deleteLater();
                if (cb) cb();
                return;
            }
            if (parentWidget() != nullptr && geometry() != parentWidget()->rect()) {
                setGeometry(parentWidget()->rect());
            }
            update();
        });
        m_timer->start();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        QPainter painter(this);
        painter.fillRect(rect(), theme.tokens().window);

        const double outShift = -m_dir * theme.scaled(28.0) * m_progress;
        const double inShift = m_dir * theme.scaled(36.0) * (1.0 - m_progress);

        if (!m_from.isNull()) {
            painter.save();
            painter.setOpacity(std::max(0.0, 1.0 - m_progress * 1.15));
            painter.drawPixmap(QPointF(outShift, 0.0), m_from);
            painter.restore();
        }
        if (!m_to.isNull()) {
            painter.save();
            painter.setOpacity(std::min(1.0, m_progress));
            painter.drawPixmap(QPointF(inShift, 0.0), m_to);
            painter.restore();
        }
    }

private:
    QPixmap m_from;
    QPixmap m_to;
    int m_dir = 1;
    QTimer* m_timer = nullptr;
    QElapsedTimer m_elapsed;
    double m_progress = 0.0;
    std::function<void()> m_onDone;
};

class StepProgressBar final : public QWidget {
public:
    explicit StepProgressBar(QWidget* parent = nullptr) : QWidget(parent) {
        const Theme& theme = Theme::instance();
        setFixedHeight(theme.scaled(12.0));
        setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    }
    void setProgress(int step, int totalSteps) {
        const int clampedTotal = qMax(1, totalSteps);
        const int clampedStep = qBound(0, step, clampedTotal - 1);
        if (m_step == clampedStep && m_total == clampedTotal) return;
        m_step = clampedStep;
        m_total = clampedTotal;
        updateGeometry();
        update();
    }
    QSize sizeHint() const override {
        const Theme& theme = Theme::instance();
        const int kSteps = qMax(1, m_total);
        const double segW = theme.scaled(22.0);
        const double gap = theme.scaled(6.0);
        const double totalW = kSteps * segW + std::max(0, kSteps - 1) * gap + theme.scaled(8.0);
        return QSize(static_cast<int>(std::ceil(totalW)), height());
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);

        const int kSteps = qMax(1, m_total);
        const double segW = theme.scaled(22.0);
        const double gap = theme.scaled(6.0);
        const double h = theme.scaled(4.0);
        const double r = h / 2.0;
        const double totalW = kSteps * segW + std::max(0, kSteps - 1) * gap;
        double x = (width() - totalW) / 2.0;
        const double y = (height() - h) / 2.0;

        for (int i = 0; i < kSteps; ++i) {
            const bool active = (i == m_step);
            const bool done = (i < m_step);
            QColor color = (active || done) ? t.accent : t.borderStrong;
            if (done) {
                color.setAlphaF(theme.isDark() ? 0.55f : 0.45f);
            } else if (!active) {
                color.setAlphaF(theme.isDark() ? 0.35f : 0.45f);
            }
            painter.setBrush(color);
            painter.drawRoundedRect(QRectF(x, y, segW, h), r, r);
            x += segW + gap;
        }
    }

private:
    int m_step = 0;
    int m_total = 3;
};

class OobeColorSwatchPicker final : public QWidget {
public:
    explicit OobeColorSwatchPicker(std::function<void(int)> onSelected, QWidget* parent = nullptr)
        : QWidget(parent), m_onSelected(std::move(onSelected)) {
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        const Theme& theme = Theme::instance();
        const int d = theme.scaled(28.0);
        const int gap = theme.scaled(10.0);
        setFixedSize(kColorPresetCount * d + (kColorPresetCount - 1) * gap + 8, d + 8);
    }
    void setCurrentIndex(int index) {
        m_current = qBound(0, index, kColorPresetCount - 1);
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const bool isDark = theme.isDark();
        const auto& catalog = colorPresetCatalog();
        for (int i = 0; i < kColorPresetCount; ++i) {
            const QRectF r = swatchRect(i);
            const auto& meta = catalog[static_cast<std::size_t>(i)];
            const QColor swatchColor = isDark ? meta.swatchAccentDark : meta.swatchAccentLight;
            if (i == m_current) {
                QPen ring(t.textPrimary, 2.0);
                p.setPen(ring);
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(r.adjusted(-2.5, -2.5, 2.5, 2.5));
            }
            p.setPen(Qt::NoPen);
            p.setBrush(swatchColor);
            p.drawEllipse(r);
        }
    }
    void mousePressEvent(QMouseEvent* event) override {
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
};

class SourceOptionCard final : public QAbstractButton {
public:
    SourceOptionCard(Icon icon, const QString& title, const QString& subtitle,
                     QWidget* parent = nullptr)
        : QAbstractButton(parent), m_icon(icon), m_subtitle(subtitle) {
        setText(title);
        setAccessibleName(title);
        setAccessibleDescription(subtitle);
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(Theme::instance().scaled(68.0));
        connect(&Theme::instance(), &Theme::changed, this, [this] {
            setFixedHeight(Theme::instance().scaled(68.0));
            update();
        });
    }

    std::function<void()> onDoubleActivated;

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
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && onDoubleActivated) {
            onDoubleActivated();
            return;
        }
        QAbstractButton::mouseDoubleClickEvent(event);
    }
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const bool selected = isChecked();
        const QRectF r = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        const double radius = theme.scaled(14.0);

        const bool isDark = theme.isDark();
        QColor bg = t.surface;
        if (selected) {
            QColor tint = t.accent;
            tint.setAlphaF(isDark ? 0.14f : 0.06f);
            bg = tint;
        } else if (m_hovered) {
            bg = t.neutralSoft;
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
        const double badgeSize = theme.scaled(38.0);
        const QRectF badgeRect(r.left() + padX, r.center().y() - badgeSize / 2.0, badgeSize, badgeSize);
        QColor badgeBg = t.accent;
        badgeBg.setAlphaF(selected ? (isDark ? 0.24f : 0.14f) : (isDark ? 0.14f : 0.08f));
        painter.setPen(Qt::NoPen);
        painter.setBrush(badgeBg);
        painter.drawRoundedRect(badgeRect, theme.scaled(10.0), theme.scaled(10.0));

        paintAnimatedIcon(painter, m_icon, badgeRect.center(), theme.scaled(20.0), t.accent,
                          m_hovered ? 1.0 : 0.0, isDown() ? 1.0 : 0.0, theme.reduceMotion(), 0.0);

        const double rightIconSize = theme.scaled(16.0);
        const QPointF rightCenter(r.right() - padX - rightIconSize / 2.0, r.center().y());
        paintAnimatedIcon(painter, selected ? Icon::kCheck : Icon::kChevronRight, rightCenter,
                          rightIconSize, selected ? t.accent : t.textSecondary, 0.0, 0.0, true, 0.0);

        const double textLeft = badgeRect.right() + theme.scaled(14.0);
        const double textRight = rightCenter.x() - rightIconSize / 2.0 - theme.scaled(10.0);
        const double textW = std::max(0.0, textRight - textLeft);

        const QFont titleFont = theme.fontSection();
        const QFont subFont = theme.fontCaption();
        const QFontMetricsF titleFm(titleFont);
        const QFontMetricsF subFm(subFont);
        const double lineGap = theme.scaled(2.0);
        const double totalH = titleFm.height() + (m_subtitle.isEmpty() ? 0.0 : (lineGap + subFm.height()));
        const double textTop = r.center().y() - totalH / 2.0;

        painter.setFont(titleFont);
        painter.setPen(t.textPrimary);
        painter.drawText(QRectF(textLeft, textTop, textW, titleFm.height()),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         titleFm.elidedText(text(), Qt::ElideRight, textW));
        if (!m_subtitle.isEmpty()) {
            painter.setFont(subFont);
            painter.setPen(t.textSecondary);
            painter.drawText(QRectF(textLeft, textTop + titleFm.height() + lineGap, textW, subFm.height()),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             subFm.elidedText(m_subtitle, Qt::ElideRight, textW));
        }
    }

private:
    Icon m_icon;
    QString m_subtitle;
    bool m_hovered = false;
};

}  // namespace

SetupDialog::SetupDialog(QWidget* parent) : QDialog(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setWindowTitle(QStringLiteral("首次设置"));
    resize(theme.scaled(620.0), theme.scaled(520.0));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(theme.scaled(t.spaceXl), theme.scaled(t.spaceXl),
                               theme.scaled(t.spaceXl), theme.scaled(t.spaceLg));
    layout->setSpacing(theme.scaled(t.spaceMd));

    m_titleLabel = new Label(QStringLiteral("欢迎使用 ST-Sync"), TextRole::kTitle, this);
    layout->addWidget(m_titleLabel);

    m_stack = new QStackedWidget(this);
    buildWelcomeStep();
    buildPreferencesStep();
    buildSourceStep();
    buildConfigStep();
    buildProgressStep();
    buildResultStep();
    layout->addWidget(m_stack, 1);

    layout->addWidget(new Divider(this));
    auto* navigation = new QHBoxLayout();
    navigation->setContentsMargins(0, 0, 0, 0);
    navigation->setSpacing(theme.scaled(t.spaceSm));
    m_skipButton = new Button(QStringLiteral("先逛逛（跳过）"), this);
    m_skipButton->setVariant(Button::Variant::kGhost);
    connect(m_skipButton, &QAbstractButton::clicked, this, [this] {
        if (m_stack->currentIndex() == kStepPreferences) {
            nextStep();
        } else {
            reject();
        }
    });
    navigation->addWidget(m_skipButton);
    navigation->addStretch(1);
    m_stepIndicator = new StepProgressBar(this);
    navigation->addWidget(m_stepIndicator, 0, Qt::AlignVCenter);
    navigation->addStretch(1);
    m_backButton = new Button(QStringLiteral("上一步"), this);
    m_backButton->setVariant(Button::Variant::kSecondary);
    connect(m_backButton, &QAbstractButton::clicked, this, &SetupDialog::previousStep);
    navigation->addWidget(m_backButton);
    m_nextButton = new Button(QStringLiteral("开始设置"), this);
    m_nextButton->setVariant(Button::Variant::kPrimary);
    connect(m_nextButton, &QAbstractButton::clicked, this, [this] {
        switch (m_stack->currentIndex()) {
            case kStepWelcome:
            case kStepPreferences:
                nextStep();
                break;
            case kStepSource:
                selectBranch(m_branch);
                nextStep();
                break;
            case kStepConfig:
                validateAndDetect();
                break;
            case kStepProgress:
                if (!detectionRunning()) {
                    nextStep();
                }
                break;
            default:
                finishSetup();
                break;
        }
    });
    navigation->addWidget(m_nextButton);
    layout->addLayout(navigation);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(60);
    connect(m_pollTimer, &QTimer::timeout, this, &SetupDialog::pollDetection);

    m_profileFile = default_profile_file();
    updateNavigation();
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        resetSummary();
        refreshCandidateView();
        updateNavigation();
    });
}

SetupDialog::~SetupDialog() {
    if (m_connections && m_receiveGeneration) m_connections->cancelSetupReceive(this, m_receiveGeneration);
    if (m_run) {
        m_run->cancel.store(true, std::memory_order_relaxed);
    }
    if (m_pollTimer != nullptr) {
        m_pollTimer->stop();
    }
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

void SetupDialog::setConnectionCoordinator(NativeConnectionCoordinator* coordinator) {
    if (m_receiveGeneration) return;
    m_connections = coordinator;
}

void SetupDialog::done(int result) {
    if (m_connections && m_receiveGeneration) m_connections->cancelSetupReceive(this, m_receiveGeneration);
    m_receiveGeneration = 0;
    QDialog::done(result);
}

void SetupDialog::setProfileFile(const QString& path) {
    if (!path.trimmed().isEmpty()) {
        m_profileFile = path.trimmed();
    }
}

void SetupDialog::setProfileCommitter(std::function<bool(const Profile&, QString*)> committer) {
    m_profileCommitter = std::move(committer);
}

namespace {

class WelcomeHeroStage final : public QWidget {
public:
    explicit WelcomeHeroStage(std::function<void(int)> onStageChanged, QWidget* parent = nullptr)
        : QWidget(parent), m_onStageChanged(std::move(onStageChanged)) {
        const Theme& theme = Theme::instance();
        setFixedSize(theme.scaled(260.0), theme.scaled(112.0));
        setCursor(Qt::PointingHandCursor);
        setToolTip(QStringLiteral("点击切换图标动画"));

        // Deterministic orbital micro-particles (circles, 4-point sparkles, pills).
        constexpr double kPi = 3.14159265358979323846;
        for (int i = 0; i < 20; ++i) {
            Particle p;
            p.baseAngle = (2.0 * kPi * i) / 20.0 + (i % 3) * 0.17;
            p.orbitRx = 46.0 + (i % 5) * 14.5;
            p.orbitRy = 28.0 + ((i * 7) % 4) * 7.0;
            p.speed = (i % 2 == 0 ? 1.0 : -1.0) * (0.22 + (i % 4) * 0.08);
            p.size = 2.0 + (i % 3) * 1.15;
            p.phase = i * 0.73;
            p.kind = i % 3;
            p.warm = (i % 4 == 0);
            m_particles.push_back(p);
        }

        m_timer = new QTimer(this);
        m_timer->setTimerType(Qt::PreciseTimer);
        m_timer->setInterval(16);
        connect(m_timer, &QTimer::timeout, this, [this] { onTick(); });

        connect(&Theme::instance(), &Theme::changed, this, [this] {
            if (Theme::instance().reduceMotion()) {
                m_timer->stop();
                m_morphing = false;
                m_currentIdx = 0;
                m_nextIdx = 0;
                m_burstProgress = 1.0;
                if (m_onStageChanged) m_onStageChanged(0);
            } else if (isVisible() && !m_timer->isActive()) {
                m_clock.restart();
                m_timer->start();
            }
            update();
        });
    }

protected:
    void showEvent(QShowEvent* event) override {
        QWidget::showEvent(event);
        if (!Theme::instance().reduceMotion()) {
            m_clock.restart();
            m_lastTickMs = 0;
            m_dwellSec = 0.0;
            m_burstProgress = 0.0;
            m_timer->start();
        }
        update();
    }

    void hideEvent(QHideEvent* event) override {
        QWidget::hideEvent(event);
        m_timer->stop();
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && !Theme::instance().reduceMotion()) {
            triggerNextMorph();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        const bool reduced = theme.reduceMotion();
        const bool dark = theme.isDark();

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF bounds(rect());
        const QPointF c = bounds.center();
        const double s = static_cast<double>(theme.scaled(100.0)) / 100.0;

        // 1. Ambient breathing dual-tone radial glow behind the hero emblem.
        const double breathe = reduced ? 0.5 : (0.5 + 0.5 * std::sin(m_elapsedSec * 1.45));
        const double haloRadius = (56.0 + 6.0 * breathe) * s;
        QRadialGradient accentGlow(c + QPointF(-10.0 * s * std::cos(m_elapsedSec * 0.7), 0.0), haloRadius);
        QColor g1 = t.accent;
        g1.setAlphaF(dark ? (0.24 + 0.08 * breathe) : (0.14 + 0.06 * breathe));
        QColor g1End = t.accent;
        g1End.setAlphaF(0.0);
        accentGlow.setColorAt(0.0, g1);
        accentGlow.setColorAt(1.0, g1End);
        p.setPen(Qt::NoPen);
        p.setBrush(accentGlow);
        p.drawEllipse(c, haloRadius, haloRadius * 0.76);

        QColor warmTint = dark ? QColor(0x9A, 0x7B, 0xFF) : QColor(0x63, 0x8F, 0xFF);
        QRadialGradient warmGlow(c + QPointF(14.0 * s * std::sin(m_elapsedSec * 0.6), -4.0 * s),
                                 44.0 * s);
        warmTint.setAlphaF(dark ? 0.16 : 0.09);
        QColor warmEnd = warmTint;
        warmEnd.setAlphaF(0.0);
        warmGlow.setColorAt(0.0, warmTint);
        warmGlow.setColorAt(1.0, warmEnd);
        p.setBrush(warmGlow);
        p.drawEllipse(c + QPointF(12.0 * s, -2.0 * s), 44.0 * s, 34.0 * s);

        // 2. Expanding spring ring ripple on morph burst.
        if (!reduced && m_burstProgress < 1.0) {
            const double ease = 1.0 - std::pow(1.0 - m_burstProgress, 3.0);
            const double ringR = (34.0 + 38.0 * ease) * s;
            QColor ringCol = t.accent;
            ringCol.setAlphaF((1.0 - ease) * (dark ? 0.45 : 0.34));
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(ringCol, std::max(1.0, (2.2 - 1.2 * ease) * s)));
            p.drawEllipse(c, ringR, ringR * 0.88);
        }

        // 3. Orbital luminous micro-particles (circles, 4-point sparkles, tiny pills).
        if (!reduced) {
            const double burstBoost =
                m_burstProgress < 1.0 ? (std::sin(m_burstProgress * 3.14159265) * 10.0) : 0.0;
            for (const Particle& pt : m_particles) {
                const double angle = pt.baseAngle + m_elapsedSec * pt.speed;
                const double wobble = 1.0 + 0.08 * std::sin(m_elapsedSec * 1.9 + pt.phase);
                const double rx = (pt.orbitRx + burstBoost) * wobble * s;
                const double ry = (pt.orbitRy + burstBoost * 0.55) * wobble * s;
                const QPointF pos(c.x() + std::cos(angle) * rx, c.y() + std::sin(angle) * ry);
                const double twinkle = 0.42 + 0.58 * (0.5 + 0.5 * std::sin(m_elapsedSec * 2.6 + pt.phase));
                QColor col = pt.warm ? (dark ? QColor(0xB8, 0xA8, 0xFF) : QColor(0x5E, 0x5C, 0xE6))
                                     : t.accent;
                col.setAlphaF(twinkle * (dark ? 0.65 : 0.50));
                p.setPen(Qt::NoPen);
                p.setBrush(col);
                const double r = pt.size * s * (0.85 + 0.25 * twinkle);
                if (pt.kind == 0) {
                    p.drawEllipse(pos, r, r);
                } else if (pt.kind == 1) {
                    drawSparkle(p, pos, r * 1.65);
                } else {
                    p.save();
                    p.translate(pos);
                    p.rotate(angle * 180.0 / 3.14159265);
                    p.drawRoundedRect(QRectF(-r * 1.6, -r * 0.55, r * 3.2, r * 1.1), r * 0.55, r * 0.55);
                    p.restore();
                }
            }
        }

        // 4. Central Apple-style rounded squircle tile with subtle spring breathe.
        const double tileBase = 68.0 * s;
        const double morphPulse = (!reduced && m_morphing)
                                      ? (1.0 + 0.055 * std::sin(m_morphT * 3.14159265))
                                      : 1.0;
        const double tileSize = tileBase * morphPulse;
        const QRectF tileRect(c.x() - tileSize * 0.5, c.y() - tileSize * 0.5, tileSize, tileSize);
        const double tileRadius = 18.0 * s;

        // Soft drop shadow
        QColor shadowCol(0, 0, 0, dark ? 70 : 28);
        p.setPen(Qt::NoPen);
        p.setBrush(shadowCol);
        p.drawRoundedRect(tileRect.translated(0, 4.0 * s), tileRadius, tileRadius);

        // Tile fill (warm cream for brand mark, crisp elevated glass for feature icons)
        const bool showingBrand = (!m_morphing && m_currentIdx == 0) ||
                                  (m_morphing && ((m_morphT < 0.5 && m_currentIdx == 0) ||
                                                  (m_morphT >= 0.5 && m_nextIdx == 0)));
        QColor tileBg = dark ? (showingBrand ? QColor(0x23, 0x28, 0x38) : QColor(0x1E, 0x25, 0x36))
                             : (showingBrand ? QColor(0xF4, 0xEF, 0xE6) : QColor(0xF3, 0xF7, 0xFF));
        p.setBrush(tileBg);
        QColor rimCol = t.accent;
        rimCol.setAlphaF(dark ? (0.30 + 0.12 * breathe) : (0.18 + 0.10 * breathe));
        p.setPen(QPen(rimCol, std::max(1.0, 1.1 * s)));
        p.drawRoundedRect(tileRect, tileRadius, tileRadius);

        // 5. Kinetic icon morph inside the squircle (pure floating-point vector paths).
        const double iconBox = 36.0 * s;
        if (reduced || !m_morphing) {
            drawEmblem(p, m_currentIdx, c, iconBox, 1.0, 1.0, 0.0, dark, t.accent);
        } else {
            // Outgoing icon: 0.0 -> 0.44
            if (m_morphT < 0.46) {
                const double u = std::clamp(m_morphT / 0.46, 0.0, 1.0);
                const double ease = u * u;
                const double scale = 1.0 - 0.42 * ease;
                const double rot = -22.0 * ease;
                const double alpha = 1.0 - ease;
                drawEmblem(p, m_currentIdx, c, iconBox, scale, alpha, rot, dark, t.accent);
            }
            // Incoming icon: 0.28 -> 1.0 with crisp spring overshoot
            if (m_morphT > 0.28) {
                const double u = std::clamp((m_morphT - 0.28) / 0.72, 0.0, 1.0);
                const double overshoot = 1.0 + 0.12 * std::sin(u * 3.14159265) * (1.0 - u * 0.45);
                const double easeOut = 1.0 - std::pow(1.0 - u, 3.0);
                const double scale = (0.48 + 0.52 * easeOut) * overshoot;
                const double rot = 26.0 * (1.0 - easeOut);
                const double alpha = std::clamp(u * 1.45, 0.0, 1.0);
                drawEmblem(p, m_nextIdx, c, iconBox, scale, alpha, rot, dark, t.accent);
            }
        }
    }

private:
    struct Particle {
        double baseAngle{0.0};
        double orbitRx{50.0};
        double orbitRy{30.0};
        double speed{0.25};
        double size{2.5};
        double phase{0.0};
        int kind{0};
        bool warm{false};
    };

    void triggerNextMorph() {
        m_currentIdx = m_morphing ? m_nextIdx : m_currentIdx;
        m_nextIdx = (m_currentIdx + 1) % 4;
        m_morphing = true;
        m_morphT = 0.0;
        m_dwellSec = 0.0;
        m_burstProgress = 0.0;
        if (m_onStageChanged) m_onStageChanged(m_nextIdx);
    }

    void onTick() {
        const qint64 now = m_clock.elapsed();
        const double dt = std::clamp((now - m_lastTickMs) / 1000.0, 0.0, 0.05);
        m_lastTickMs = now;
        m_elapsedSec += dt;
        if (m_burstProgress < 1.0) {
            m_burstProgress = std::min(1.0, m_burstProgress + dt / 0.78);
        }
        if (m_morphing) {
            m_morphT += dt / 0.56;
            if (m_morphT >= 1.0) {
                m_morphT = 0.0;
                m_morphing = false;
                m_currentIdx = m_nextIdx;
                m_dwellSec = 0.0;
            }
        } else {
            m_dwellSec += dt;
            if (m_dwellSec >= 2.35) {
                triggerNextMorph();
            }
        }
        update();
    }

    static void drawSparkle(QPainter& p, const QPointF& center, double radius) {
        QPainterPath path;
        const double inner = radius * 0.28;
        path.moveTo(center.x(), center.y() - radius);
        path.quadTo(center.x() + inner * 0.4, center.y() - inner * 0.4, center.x() + radius, center.y());
        path.quadTo(center.x() + inner * 0.4, center.y() + inner * 0.4, center.x(), center.y() + radius);
        path.quadTo(center.x() - inner * 0.4, center.y() + inner * 0.4, center.x() - radius, center.y());
        path.quadTo(center.x() - inner * 0.4, center.y() - inner * 0.4, center.x(), center.y() - radius);
        path.closeSubpath();
        p.drawPath(path);
    }

    static void drawEmblem(QPainter& p, int index, const QPointF& center, double boxSize,
                           double scale, double alpha, double rotDeg, bool dark, const QColor& accent) {
        p.save();
        p.setOpacity(std::clamp(alpha, 0.0, 1.0));
        p.translate(center);
        p.rotate(rotDeg);
        p.scale(scale, scale);

        const double u = boxSize / 24.0;
        if (index == 0) {
            // Pure-vector ST-Sync interlocking double-arc brand mark
            const QColor ink = dark ? QColor(0xF0, 0xF3, 0xFA) : QColor(0x18, 0x25, 0x44);
            QPen pen(ink, 3.1 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            // Upper-left C-hook
            QPainterPath topLink;
            topLink.moveTo(2.5 * u, -7.2 * u);
            topLink.lineTo(-4.0 * u, -7.2 * u);
            topLink.quadTo(-8.2 * u, -7.2 * u, -8.2 * u, -3.0 * u);
            topLink.lineTo(-8.2 * u, 0.6 * u);
            topLink.quadTo(-8.2 * u, 3.8 * u, -4.5 * u, 3.8 * u);
            topLink.lineTo(-1.2 * u, 3.8 * u);
            p.drawPath(topLink);
            // Lower-right interlocking hook
            QPainterPath botLink;
            botLink.moveTo(-2.5 * u, 7.2 * u);
            botLink.lineTo(4.0 * u, 7.2 * u);
            botLink.quadTo(8.2 * u, 7.2 * u, 8.2 * u, 3.0 * u);
            botLink.lineTo(8.2 * u, -0.6 * u);
            botLink.quadTo(8.2 * u, -3.8 * u, 4.5 * u, -3.8 * u);
            botLink.lineTo(1.2 * u, -3.8 * u);
            p.drawPath(botLink);
        } else if (index == 1) {
            // Launch / Play emblem with subtle wave arc
            QPen pen(accent, 2.2 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            QColor fill = accent;
            fill.setAlphaF(dark ? 0.25 : 0.14);
            p.setBrush(fill);
            QPainterPath tri;
            tri.moveTo(-5.5 * u, -7.2 * u);
            tri.lineTo(7.5 * u, 0.0);
            tri.lineTo(-5.5 * u, 7.2 * u);
            tri.closeSubpath();
            p.drawPath(tri);
        } else if (index == 2) {
            // Bidirectional Sync twin orbital arrows
            QPen pen(accent, 2.2 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            const QRectF arcRect(-7.8 * u, -7.8 * u, 15.6 * u, 15.6 * u);
            p.drawArc(arcRect, 25 * 16, 145 * 16);
            p.drawArc(arcRect, 205 * 16, 145 * 16);
            // Arrowheads
            QPainterPath a1;
            a1.moveTo(4.6 * u, -6.5 * u);
            a1.lineTo(7.6 * u, -3.6 * u);
            a1.lineTo(3.8 * u, -2.5 * u);
            p.drawPath(a1);
            QPainterPath a2;
            a2.moveTo(-4.6 * u, 6.5 * u);
            a2.lineTo(-7.6 * u, 3.6 * u);
            a2.lineTo(-3.8 * u, 2.5 * u);
            p.drawPath(a2);
        } else {
            // Backup Package isometric cube
            QPen pen(accent, 2.0 * u, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            p.setPen(pen);
            QColor fill = accent;
            fill.setAlphaF(dark ? 0.22 : 0.12);
            p.setBrush(fill);
            QPainterPath hex;
            hex.moveTo(0.0, -8.5 * u);
            hex.lineTo(7.8 * u, -4.2 * u);
            hex.lineTo(7.8 * u, 4.2 * u);
            hex.lineTo(0.0, 8.5 * u);
            hex.lineTo(-7.8 * u, 4.2 * u);
            hex.lineTo(-7.8 * u, -4.2 * u);
            hex.closeSubpath();
            p.drawPath(hex);
            p.setBrush(Qt::NoBrush);
            p.drawLine(QPointF(-7.8 * u, -4.2 * u), QPointF(0.0, 0.2 * u));
            p.drawLine(QPointF(7.8 * u, -4.2 * u), QPointF(0.0, 0.2 * u));
            p.drawLine(QPointF(0.0, 0.2 * u), QPointF(0.0, 8.5 * u));
        }
        p.restore();
    }

    std::function<void(int)> m_onStageChanged;
    QVector<Particle> m_particles;
    QTimer* m_timer = nullptr;
    QElapsedTimer m_clock;
    qint64 m_lastTickMs = 0;
    double m_elapsedSec = 0.0;
    double m_dwellSec = 0.0;
    double m_morphT = 0.0;
    double m_burstProgress = 1.0;
    bool m_morphing = false;
    int m_currentIdx = 0;
    int m_nextIdx = 0;
};

}  // namespace

void SetupDialog::buildWelcomeStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(theme.scaled(12.0), theme.scaled(4.0),
                               theme.scaled(12.0), theme.scaled(8.0));
    layout->setSpacing(theme.scaled(14.0));

    // Centered kinetic Apple-style vector hero stage + title + warm subtitle
    auto* headerBox = new QWidget(page);
    auto* headerLayout = new QVBoxLayout(headerBox);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(theme.scaled(6.0));

    auto badges = std::make_shared<QVector<QLabel*>>();
    auto updateBadgeHighlight = [badges](int stageIdx) {
        const Theme& th = Theme::instance();
        const ThemeTokens& tk = th.tokens();
        const int activeRow = stageIdx - 1;  // 0 = brand mark, 1..3 = feature rows 0..2
        for (int i = 0; i < badges->size(); ++i) {
            QLabel* badge = badges->at(i);
            if (badge == nullptr) continue;
            const bool active = (i == activeRow);
            QColor bg = tk.accentSoft;
            if (active) {
                bg = tk.accent;
                bg.setAlphaF(th.isDark() ? 0.30 : 0.18);
            }
            QColor border = tk.accent;
            border.setAlphaF(active ? 0.55 : 0.0);
            badge->setStyleSheet(
                QStringLiteral("QLabel { background: %1; border: 1.5px solid %2; border-radius: %3px; }")
                    .arg(bg.name(QColor::HexArgb))
                    .arg(border.name(QColor::HexArgb))
                    .arg(th.scaled(11.0)));
        }
    };

    auto* heroStage = new WelcomeHeroStage(updateBadgeHighlight, headerBox);
    headerLayout->addWidget(heroStage, 0, Qt::AlignHCenter);
    headerLayout->addSpacing(theme.scaled(4.0));

    auto* welcomeTitle = new Label(QStringLiteral("欢迎使用 ST-Sync"), TextRole::kTitle, headerBox);
    welcomeTitle->setAlignment(Qt::AlignCenter);
    headerLayout->addWidget(welcomeTitle);

    auto* intro = new Label(QStringLiteral("把你的 SillyTavern 装进口袋，双端随时接力"),
                            TextRole::kSecondary, headerBox);
    intro->setWordWrap(true);
    intro->setAlignment(Qt::AlignCenter);
    headerLayout->addWidget(intro);
    layout->addWidget(headerBox);

    struct Highlight {
        Icon icon;
        QString title;
        QString desc;
    };
    const QVector<Highlight> highlights{
        {Icon::kPlay, QStringLiteral("随时随地打开酒馆"),
         QStringLiteral("一键启动、更新并托管本机 SillyTavern，还能在管理页可视化修改 config.yaml")},
        {Icon::kSync, QStringLiteral("电脑手机无缝同步"),
         QStringLiteral("局域网加密直连，角色卡、聊天记录与附加目录双向同步，换设备不断片")},
        {Icon::kPackage, QStringLiteral("备份迁移安心无忧"),
         QStringLiteral("标准 .stsync.zip 备份包双端互通，更换或更新酒馆前自动留好保障")},
    };

    auto* listHost = new QWidget(page);
    auto* listLayout = new QVBoxLayout(listHost);
    listLayout->setContentsMargins(theme.scaled(16.0), theme.scaled(4.0),
                                   theme.scaled(16.0), 0);
    listLayout->setSpacing(theme.scaled(16.0));
    int rowIdx = 0;
    for (const Highlight& item : highlights) {
        auto* rowWidget = new QWidget(listHost);
        auto* row = new QHBoxLayout(rowWidget);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(theme.scaled(14.0));

        auto* iconBadge = new QLabel(rowWidget);
        const int badgePx = theme.scaled(40.0);
        iconBadge->setFixedSize(badgePx, badgePx);
        iconBadge->setAlignment(Qt::AlignCenter);
        iconBadge->setPixmap(iconPixmap(item.icon, theme.scaled(20.0), t.accent, devicePixelRatioF()));
        iconBadge->setStyleSheet(QStringLiteral("QLabel { background: %1; border: 1.5px solid transparent; border-radius: %2px; }")
                                     .arg(t.accentSoft.name(QColor::HexArgb))
                                     .arg(theme.scaled(11.0)));
        badges->append(iconBadge);
        row->addWidget(iconBadge, 0, Qt::AlignTop);

        auto* col = new QVBoxLayout();
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(theme.scaled(3.0));
        auto* titleLbl = new Label(item.title, TextRole::kBody, rowWidget);
        QFont tf = theme.fontBody();
        tf.setWeight(QFont::DemiBold);
        titleLbl->setFont(tf);
        col->addWidget(titleLbl);
        auto* descLbl = new Label(item.desc, TextRole::kCaption, rowWidget);
        descLbl->setWordWrap(true);
        col->addWidget(descLbl);
        row->addLayout(col, 1);
        listLayout->addWidget(rowWidget);

        if (!theme.reduceMotion()) {
            auto* opacity = new QGraphicsOpacityEffect(rowWidget);
            opacity->setOpacity(0.0);
            rowWidget->setGraphicsEffect(opacity);
            const int delayMs = 90 + rowIdx * 95;
            QTimer::singleShot(delayMs, rowWidget, [opacity] {
                auto* anim = new QPropertyAnimation(opacity, "opacity", opacity);
                anim->setDuration(320);
                anim->setStartValue(0.0);
                anim->setEndValue(1.0);
                anim->setEasingCurve(QEasingCurve::OutCubic);
                anim->start(QAbstractAnimation::DeleteWhenStopped);
            });
        }
        ++rowIdx;
    }
    layout->addWidget(listHost);
    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::buildPreferencesStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, theme.scaled(t.spaceSm), 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));

    auto* appearanceCard = new Card(page);
    auto* apBody = appearanceCard->body();
    apBody->addWidget(new SectionHeader(QStringLiteral("外观"), QString(), nullptr, appearanceCard));

    auto* themeRow = new QWidget(appearanceCard);
    auto* themeLayout = new QHBoxLayout(themeRow);
    themeLayout->setContentsMargins(0, 0, 0, 0);
    themeLayout->setSpacing(theme.scaled(t.spaceMd));
    themeLayout->addWidget(new Label(QStringLiteral("深浅模式"), TextRole::kBody, themeRow), 1);
    m_prefThemeControl = new SegmentedControl(themeRow);
    m_prefThemeControl->addSegment(QStringLiteral("跟随系统"));
    m_prefThemeControl->addSegment(QStringLiteral("浅色"));
    m_prefThemeControl->addSegment(QStringLiteral("深色"));
    m_prefThemeControl->setCurrentIndex(static_cast<int>(AppSettings::instance().themeMode()));
    connect(m_prefThemeControl, &SegmentedControl::currentChanged, this, [this](int idx) {
        if (m_updatingPrefs) return;
        AppSettings::instance().setThemeMode(static_cast<ThemeMode>(idx));
    });
    themeLayout->addWidget(m_prefThemeControl, 0, Qt::AlignVCenter);
    apBody->addWidget(themeRow);

    auto* swatchRow = new QWidget(appearanceCard);
    auto* swatchLayout = new QHBoxLayout(swatchRow);
    swatchLayout->setContentsMargins(0, 0, 0, 0);
    swatchLayout->setSpacing(theme.scaled(t.spaceMd));
    swatchLayout->addWidget(new Label(QStringLiteral("配色方案"), TextRole::kBody, swatchRow), 1);
    auto* swatchPicker = new OobeColorSwatchPicker(
        [this](int idx) {
            if (m_updatingPrefs) return;
            AppSettings::instance().setColorPreset(static_cast<ColorPreset>(idx));
        },
        swatchRow);
    swatchPicker->setCurrentIndex(static_cast<int>(AppSettings::instance().colorPreset()));
    swatchLayout->addWidget(swatchPicker, 0, Qt::AlignVCenter);
    apBody->addWidget(swatchRow);
    layout->addWidget(appearanceCard);

    auto* mirrorCard = new Card(page);
    auto* mBody = mirrorCard->body();
    mBody->addWidget(new SectionHeader(QStringLiteral("下载加速"), QString(), nullptr, mirrorCard));
    auto* mirrorRow = new QWidget(mirrorCard);
    auto* mirrorLayout = new QHBoxLayout(mirrorRow);
    mirrorLayout->setContentsMargins(0, 0, 0, 0);
    mirrorLayout->setSpacing(theme.scaled(t.spaceMd));
    mirrorLayout->addWidget(new Label(QStringLiteral("镜像预设"), TextRole::kBody, mirrorRow), 1);
    m_prefMirrorControl = new SegmentedControl(mirrorRow);
    m_prefMirrorControl->addSegment(QStringLiteral("GitHub 官方源"));
    m_prefMirrorControl->addSegment(QStringLiteral("中国大陆镜像加速"));
    const bool usingMirror = AppSettings::instance().downloadSource() == QLatin1String("mirror");
    m_prefMirrorControl->setCurrentIndex(usingMirror ? 1 : 0);
    connect(m_prefMirrorControl, &SegmentedControl::currentChanged, this, [this](int idx) {
        if (m_updatingPrefs) return;
        AppSettings& s = AppSettings::instance();
        if (idx == 1) {
            s.setDownloadSource(QStringLiteral("mirror"));
            s.setNpmRegistry(QStringLiteral("https://registry.npmmirror.com"));
            if (m_sourceBox != nullptr) m_sourceBox->setCurrentIndex(1);
        } else {
            s.setDownloadSource(QStringLiteral("official"));
            s.setNpmRegistry(QString());
            if (m_sourceBox != nullptr) m_sourceBox->setCurrentIndex(0);
        }
    });
    mirrorLayout->addWidget(m_prefMirrorControl, 0, Qt::AlignVCenter);
    mBody->addWidget(mirrorRow);
    layout->addWidget(mirrorCard);

    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::buildSourceStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, theme.scaled(t.spaceSm), 0, 0);
    layout->setSpacing(theme.scaled(t.spaceSm));

    struct BranchSpec {
        Branch branch;
        Icon icon;
        QString title;
        QString subtitle;
    };
    const QVector<BranchSpec> branches{
        {kExisting, Icon::kFolder, QStringLiteral("已有文件夹"), QString()},
        {kGithub, Icon::kDownload, QStringLiteral("在线下载"), QString()},
        {kPeer, Icon::kPhone, QStringLiteral("从手机接收"), QString()},
        {kArchive, Icon::kPackage, QStringLiteral("从备份包导入"), QString()},
    };
    for (const auto& entry : branches) {
        auto* card = new SourceOptionCard(entry.icon, entry.title, entry.subtitle, page);
        card->setChecked(entry.branch == m_branch);
        connect(card, &QAbstractButton::clicked, this, [this, branch = entry.branch] {
            selectBranch(branch);
        });
        card->onDoubleActivated = [this, branch = entry.branch] {
            selectBranch(branch);
            switchToStep(kStepConfig);
            updateNavigation();
        };
        m_branchCards.append(card);
        layout->addWidget(card);
    }
    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::buildConfigStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, theme.scaled(t.spaceSm), 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));

    auto* branchStack = new QStackedWidget(page);
    branchStack->setObjectName(QStringLiteral("branchStack"));

    // Existing folder.
    auto* existing = new QWidget(branchStack);
    auto* existingLayout = new QVBoxLayout(existing);
    existingLayout->setContentsMargins(0, 0, 0, 0);
    existingLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* existingCard = new Card(existing);
    auto* existingBody = existingCard->body();
    m_existingPath = new QLineEdit(existingCard);
    m_existingPath->setPlaceholderText(QStringLiteral("例如 D:/Documents/酒馆资料"));
    m_existingPath->setAccessibleName(QStringLiteral("酒馆目录"));
    auto* existingRow = new QWidget(existingCard);
    auto* existingRowLayout = new QHBoxLayout(existingRow);
    existingRowLayout->setContentsMargins(0, 0, 0, 0);
    existingRowLayout->setSpacing(theme.scaled(t.spaceSm));
    existingRowLayout->addWidget(m_existingPath, 1);
    auto* browse = new Button(QStringLiteral("浏览"), existingRow);
    browse->setVariant(Button::Variant::kSecondary);
    browse->setIcon(Icon::kFolder);
    connect(browse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("选择目录"),
                                                                 m_existingPath->text());
        if (!chosen.isEmpty()) {
            m_existingPath->setText(chosen);
            m_existingField->clearError();
        }
    });
    existingRowLayout->addWidget(browse);
    m_existingField = new FormField(QStringLiteral("酒馆目录"), existingRow, existingCard);
    m_existingField->setErrorTarget(m_existingPath);
    existingBody->addWidget(m_existingField);
    existingBody->addWidget(new Divider(existingCard));
    auto* wholeRow = new QWidget(existingCard);
    wholeRow->setToolTip(QStringLiteral("关闭时仅同步当前酒馆；开启后将一并同步同级附加目录（如角色卡、世界书、预设等），也可稍后在设置中单独勾选"));
    auto* wholeLayout = new QHBoxLayout(wholeRow);
    wholeLayout->setContentsMargins(0, 0, 0, 0);
    wholeLayout->setSpacing(theme.scaled(t.spaceMd));
    wholeLayout->addWidget(new Label(QStringLiteral("同时同步同级附加目录"), TextRole::kBody, wholeRow), 1);
    m_wholeSpace = new Switch(wholeRow);
    m_wholeSpace->setAccessibleName(QStringLiteral("同时同步同级附加目录"));
    connect(m_wholeSpace, &QAbstractButton::toggled, this, [this](bool) {
        if (m_branch == kExisting && !m_candidates.empty()) {
            buildProfile();
            refreshCandidateView();
        }
    });
    wholeLayout->addWidget(m_wholeSpace, 0, Qt::AlignVCenter);
    existingBody->addWidget(wholeRow);
    existingLayout->addWidget(existingCard);
    existingLayout->addStretch(1);
    branchStack->addWidget(existing);

    // Download: collect the destination and source, then hand off to the real
    // install task, which records the profile only after validation.
    auto* github = new QWidget(branchStack);
    auto* githubLayout = new QVBoxLayout(github);
    githubLayout->setContentsMargins(0, 0, 0, 0);
    githubLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* githubCard = new Card(github);
    auto* githubBody = githubCard->body();
    const QString defaultInstallDir = QDir::toNativeSeparators(default_tavern_install_root());
    m_githubPath = new QLineEdit(githubCard);
    m_githubPath->setPlaceholderText(QStringLiteral("留空默认安装到软件目录"));
    m_githubPath->setToolTip(defaultInstallDir);
    m_githubPath->setAccessibleName(QStringLiteral("安装位置"));
    auto* githubRow = new QWidget(githubCard);
    auto* githubRowLayout = new QHBoxLayout(githubRow);
    githubRowLayout->setContentsMargins(0, 0, 0, 0);
    githubRowLayout->setSpacing(theme.scaled(t.spaceSm));
    githubRowLayout->addWidget(m_githubPath, 1);
    auto* githubBrowse = new Button(QStringLiteral("浏览"), githubRow);
    githubBrowse->setVariant(Button::Variant::kSecondary);
    githubBrowse->setIcon(Icon::kFolder);
    connect(githubBrowse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("选择安装位置"),
                                                                 m_githubPath->text());
        if (!chosen.isEmpty()) {
            m_githubPath->setText(chosen);
            m_githubField->clearError();
        }
    });
    githubRowLayout->addWidget(githubBrowse);
    m_githubField = new FormField(QStringLiteral("安装位置（可选）"), githubRow, githubCard);
    m_githubField->setErrorTarget(m_githubPath);
    githubBody->addWidget(m_githubField);
    m_sourceBox = new QComboBox(githubCard);
    m_sourceBox->addItem(QStringLiteral("官方源"));
    m_sourceBox->addItem(QStringLiteral("Gitee 镜像"));
    m_sourceBox->addItem(QStringLiteral("自定义 Git 地址"));
    m_sourceBox->setCurrentIndex(AppSettings::instance().downloadSource() == QLatin1String("mirror") ? 1
        : AppSettings::instance().downloadSource() == QLatin1String("custom") ? 2 : 0);
    connect(m_sourceBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (m_githubMirrorField != nullptr) {
            m_githubMirrorField->setVisible(index == 2);
            if (index != 2) m_githubMirrorField->clearError();
        }
        updateNavigation();
    });
    githubBody->addWidget(new FormField(QStringLiteral("酒馆源码源"), m_sourceBox, githubCard));
    m_githubMirror = new QLineEdit(githubCard);
    m_githubMirror->setText(AppSettings::instance().gitMirror());
    m_githubMirror->setPlaceholderText(QStringLiteral("填写完整的 Git 仓库地址"));
    m_githubMirror->setAccessibleName(QStringLiteral("自定义 Git 仓库地址"));
    connect(m_githubMirror, &QLineEdit::textEdited, this, [this](const QString&) {
        m_githubMirrorField->clearError();
        updateNavigation();
    });
    m_githubMirrorField = new FormField(QStringLiteral("Git 仓库地址"), m_githubMirror, githubCard);
    m_githubMirrorField->setVisible(m_sourceBox->currentIndex() == 2);
    githubBody->addWidget(m_githubMirrorField);
    githubLayout->addWidget(githubCard);
    githubLayout->addStretch(1);
    branchStack->addWidget(github);

    // Receive from a paired phone into a private staging area first.
    auto* peer = new QWidget(branchStack);
    auto* peerLayout = new QVBoxLayout(peer);
    peerLayout->setContentsMargins(0, 0, 0, 0);
    peerLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* peerCard = new Card(peer);
    auto* peerBody = peerCard->body();
    m_peerPill = new StatusPill(peerCard);
    m_peerPill->hide();
    peerBody->addWidget(m_peerPill, 0, Qt::AlignLeft);
    auto* peerRow = new QWidget(peerCard);
    auto* peerRowLayout = new QHBoxLayout(peerRow);
    peerRowLayout->setContentsMargins(0, 0, 0, 0);
    peerRowLayout->setSpacing(theme.scaled(t.spaceSm));
    m_peerPath = new QLineEdit(peerRow);
    m_peerPath->setPlaceholderText(QStringLiteral("留空默认安装到软件目录"));
    m_peerPath->setToolTip(defaultInstallDir);
    m_peerPath->setAccessibleName(QStringLiteral("酒馆目录"));
    peerRowLayout->addWidget(m_peerPath, 1);
    auto* peerBrowse = new Button(QStringLiteral("浏览"), peerRow);
    peerBrowse->setVariant(Button::Variant::kSecondary);
    peerBrowse->setIcon(Icon::kFolder);
    connect(peerBrowse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择空的酒馆目录"), m_peerPath->text());
        if (!chosen.isEmpty()) {
            m_peerPath->setText(chosen);
            m_peerPathField->clearError();
        }
    });
    peerRowLayout->addWidget(peerBrowse);
    m_peerPathField = new FormField(QStringLiteral("安装位置（可选）"), peerRow, peerCard);
    m_peerPathField->setErrorTarget(m_peerPath);
    peerBody->addWidget(m_peerPathField);
    peerLayout->addWidget(peerCard);
    peerLayout->addStretch(1);
    branchStack->addWidget(peer);

    // Archive branch: import from .stsync.zip backup package.
    auto* archivePage = new QWidget(branchStack);
    auto* archiveLayout = new QVBoxLayout(archivePage);
    archiveLayout->setContentsMargins(0, 0, 0, 0);
    archiveLayout->setSpacing(theme.scaled(t.spaceMd));
    auto* archiveCard = new Card(archivePage);
    auto* archiveBody = archiveCard->body();

    auto* archiveFileRow = new QWidget(archiveCard);
    auto* archiveFileRowLayout = new QHBoxLayout(archiveFileRow);
    archiveFileRowLayout->setContentsMargins(0, 0, 0, 0);
    archiveFileRowLayout->setSpacing(theme.scaled(t.spaceSm));
    m_archiveFile = new QLineEdit(archiveFileRow);
    m_archiveFile->setPlaceholderText(QStringLiteral("选择 .stsync.zip 备份包"));
    m_archiveFile->setAccessibleName(QStringLiteral("备份包文件"));
    archiveFileRowLayout->addWidget(m_archiveFile, 1);
    auto* archiveBrowse = new Button(QStringLiteral("浏览"), archiveFileRow);
    archiveBrowse->setVariant(Button::Variant::kSecondary);
    archiveBrowse->setIcon(Icon::kPackage);
    connect(archiveBrowse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getOpenFileName(
            this, QStringLiteral("选择 ST-Sync 备份包"),
            m_archiveFile->text().trimmed().isEmpty()
                ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                : QFileInfo(m_archiveFile->text().trimmed()).absolutePath(),
            QStringLiteral("ST-Sync 备份包 (*.stsync.zip *.zip);;所有文件 (*)"));
        if (!chosen.isEmpty()) {
            m_archiveFile->setText(QDir::toNativeSeparators(chosen));
            m_archiveFileField->clearError();
            m_archiveInfo = inspect_stsync_archive(chosen);
            if (m_archiveInfo.valid) {
                const QString layoutLabel = m_archiveInfo.layout == QLatin1String("data-only")
                                                ? QStringLiteral("仅用户资料（data）")
                                                : QStringLiteral("完整备份（酒馆与附加目录）");
                QStringList parts{layoutLabel};
                if (!m_archiveInfo.tavernVersion.isEmpty()) {
                    parts.append(QStringLiteral("版本 %1").arg(m_archiveInfo.tavernVersion));
                }
                if (!m_archiveInfo.sourceDevice.isEmpty()) {
                    parts.append(QStringLiteral("来自 %1").arg(m_archiveInfo.sourceDevice));
                }
                m_archiveMeta->setRole(TextRole::kSecondary);
                m_archiveMeta->setText(parts.join(QStringLiteral(" / ")));
                m_archiveMeta->show();
            } else {
                m_archiveMeta->setRole(TextRole::kDanger);
                m_archiveMeta->setText(m_archiveInfo.error.isEmpty()
                                           ? QStringLiteral("无法识别该备份包")
                                           : m_archiveInfo.error);
                m_archiveMeta->show();
            }
        }
    });
    archiveFileRowLayout->addWidget(archiveBrowse);
    m_archiveFileField = new FormField(QStringLiteral("备份包"), archiveFileRow, archiveCard);
    m_archiveFileField->setErrorTarget(m_archiveFile);
    archiveBody->addWidget(m_archiveFileField);

    m_archiveMeta = new Label(QString(), TextRole::kSecondary, archiveCard);
    m_archiveMeta->setWordWrap(true);
    m_archiveMeta->hide();
    archiveBody->addWidget(m_archiveMeta);

    auto* archivePathRow = new QWidget(archiveCard);
    auto* archivePathRowLayout = new QHBoxLayout(archivePathRow);
    archivePathRowLayout->setContentsMargins(0, 0, 0, 0);
    archivePathRowLayout->setSpacing(theme.scaled(t.spaceSm));
    m_archivePath = new QLineEdit(archivePathRow);
    m_archivePath->setPlaceholderText(QStringLiteral("留空默认安装到软件目录"));
    m_archivePath->setToolTip(defaultInstallDir);
    m_archivePath->setAccessibleName(QStringLiteral("安装位置"));
    archivePathRowLayout->addWidget(m_archivePath, 1);
    auto* archivePathBrowse = new Button(QStringLiteral("浏览"), archivePathRow);
    archivePathBrowse->setVariant(Button::Variant::kSecondary);
    archivePathBrowse->setIcon(Icon::kFolder);
    connect(archivePathBrowse, &QAbstractButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(
            this, QStringLiteral("选择安装位置"), m_archivePath->text());
        if (!chosen.isEmpty()) {
            m_archivePath->setText(QDir::toNativeSeparators(chosen));
            m_archivePathField->clearError();
        }
    });
    archivePathRowLayout->addWidget(archivePathBrowse);
    m_archivePathField = new FormField(QStringLiteral("安装位置（可选）"), archivePathRow, archiveCard);
    m_archivePathField->setErrorTarget(m_archivePath);
    archiveBody->addWidget(m_archivePathField);

    archiveLayout->addWidget(archiveCard);
    archiveLayout->addStretch(1);
    branchStack->addWidget(archivePage);

    branchStack->setCurrentIndex(m_branch);
    layout->addWidget(branchStack, 1);
    m_stack->addWidget(page);
}

void SetupDialog::buildProgressStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, theme.scaled(t.spaceSm), 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    auto* card = new Card(page);
    auto* body = card->body();
    m_progressLabel = new Label(QStringLiteral("等待开始"), TextRole::kBody, card);
    m_progressLabel->setWordWrap(true);
    body->addWidget(m_progressLabel);
    m_progressBar = new QProgressBar(card);
    m_progressBar->setTextVisible(false);
    m_progressBar->setFixedHeight(theme.scaled(6.0));
    body->addWidget(m_progressBar);
    m_cancelButton = new Button(QStringLiteral("取消检测"), card);
    m_cancelButton->setVariant(Button::Variant::kSecondary);
    m_cancelButton->setIcon(Icon::kClose);
    connect(m_cancelButton, &QAbstractButton::clicked, this, &SetupDialog::cancelDetection);
    body->addWidget(m_cancelButton, 0, Qt::AlignLeft);
    layout->addWidget(card);
    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::buildResultStep() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, theme.scaled(t.spaceSm), 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));

    auto* summaryCard = new Card(page);
    auto* body = summaryCard->body();

    m_resultHeadline = new Label(QStringLiteral("准备就绪"), TextRole::kSection, summaryCard);
    body->addWidget(m_resultHeadline);

    m_candidateBox = new QComboBox(summaryCard);
    m_candidateBox->setAccessibleName(QStringLiteral("活动实例"));
    connect(m_candidateBox, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        m_selected_candidate = m_candidateBox->currentIndex();
        buildProfile();
        refreshCandidateView();
    });
    m_candidateField = new FormField(QStringLiteral("酒馆实例"), m_candidateBox, summaryCard);
    m_candidateField->hide();
    body->addWidget(m_candidateField);

    m_resultPathValue = new Label(QString(), TextRole::kPath, summaryCard);
    m_resultPathValue->setWordWrap(true);
    m_resultPathValue->setSelectable(true);
    body->addWidget(m_resultPathValue);

    m_resultMetaValue = new Label(QString(), TextRole::kSecondary, summaryCard);
    m_resultMetaValue->setWordWrap(true);
    body->addWidget(m_resultMetaValue);

    m_resultError = new Label(QString(), TextRole::kDanger, summaryCard);
    m_resultError->setWordWrap(true);
    m_resultError->setSelectable(true);
    m_resultError->hide();
    body->addWidget(m_resultError);

    layout->addWidget(summaryCard);

    m_resultDetailsToggle = new Button(QStringLiteral("查看扫描详情"), page);
    m_resultDetailsToggle->setVariant(Button::Variant::kGhost);
    m_resultDetailsToggle->setIcon(Icon::kChevronDown);
    m_resultDetailsToggle->setCompact(true);
    m_resultDetailsToggle->setCheckable(true);
    m_resultDetailsToggle->setFocusPolicy(Qt::NoFocus);
    layout->addWidget(m_resultDetailsToggle, 0, Qt::AlignLeft);

    m_resultText = new SelectableText(page);
    m_resultText->setFocusPolicy(Qt::ClickFocus);
    m_resultText->setMinimumHeight(theme.scaled(120.0));
    m_resultText->hide();
    connect(m_resultDetailsToggle, &QAbstractButton::toggled, this, [this](bool checked) {
        m_resultText->setVisible(checked);
        m_resultDetailsToggle->setIcon(checked ? Icon::kChevronUp : Icon::kChevronDown);
        m_resultDetailsToggle->setText(checked ? QStringLiteral("收起扫描详情")
                                               : QStringLiteral("查看扫描详情"));
    });
    layout->addWidget(m_resultText, 1);
    layout->addStretch(1);
    m_stack->addWidget(page);
}

void SetupDialog::updateNavigation() {
    const int step = m_stack->currentIndex();
    const bool detecting = detectionRunning();
    const bool firstStep = (step == kStepWelcome) || (m_replaceMode && step == kStepSource);
    m_backButton->setVisible(!firstStep);
    m_backButton->setEnabled(!firstStep && step != kStepProgress);

    if (m_skipButton != nullptr) {
        if (step == kStepWelcome) {
            m_skipButton->setText(QStringLiteral("先逛逛（跳过）"));
            m_skipButton->setVisible(true);
        } else if (step == kStepPreferences) {
            m_skipButton->setText(QStringLiteral("跳过"));
            m_skipButton->setVisible(true);
        } else if (step == kStepSource) {
            m_skipButton->setText(m_replaceMode ? QStringLiteral("取消")
                                                : QStringLiteral("稍后在主页配置"));
            m_skipButton->setVisible(true);
        } else if (step == kStepConfig || step == kStepResult) {
            m_skipButton->setText(QStringLiteral("取消"));
            m_skipButton->setVisible(true);
        } else {
            // kStepProgress has its own dedicated "取消检测" button while scanning.
            m_skipButton->setText(QStringLiteral("取消"));
            m_skipButton->setVisible(!detecting);
        }
    }

    if (auto* bar = static_cast<StepProgressBar*>(m_stepIndicator)) {
        bar->setVisible(!(m_replaceMode && step == kStepSource));
        if (step <= kStepSource) {
            bar->setProgress(step, 3);
        } else if (m_branch == kExisting) {
            bar->setProgress(step - kStepConfig, 3);
        } else {
            bar->setProgress(step == kStepConfig ? 0 : 1, 2);
        }
    }

    m_titleLabel->setVisible(step != kStepWelcome);
    switch (step) {
        case kStepWelcome:
            m_titleLabel->setText(QStringLiteral("欢迎使用 ST-Sync"));
            m_nextButton->setText(QStringLiteral("开始设置"));
            m_nextButton->setEnabled(true);
            break;
        case kStepPreferences:
            m_titleLabel->setText(QStringLiteral("快速偏好"));
            m_nextButton->setText(QStringLiteral("下一步"));
            m_nextButton->setEnabled(true);
            break;
        case kStepSource:
            m_titleLabel->setText(QStringLiteral("选择酒馆来源"));
            m_nextButton->setText(QStringLiteral("下一步"));
            m_nextButton->setEnabled(true);
            break;
        case kStepConfig:
            m_titleLabel->setText(m_branch == kExisting ? QStringLiteral("已有文件夹")
                                    : m_branch == kPeer ? QStringLiteral("从手机接收")
                                    : m_branch == kArchive ? QStringLiteral("从备份包导入")
                                                           : QStringLiteral("在线下载"));
            m_nextButton->setText(m_branch == kExisting ? QStringLiteral("开始检测")
                                      : m_branch == kPeer ? QStringLiteral("连接并接收")
                                                          : QStringLiteral("确认配置"));
            m_nextButton->setEnabled(true);
            break;
        case kStepProgress:
            m_titleLabel->setText(QStringLiteral("正在检测"));
            m_nextButton->setText(detecting ? QStringLiteral("检测中…") : QStringLiteral("继续"));
            m_nextButton->setEnabled(!detecting);
            break;
        default: {
            m_titleLabel->setText(QStringLiteral("完成设置"));
            const bool existing = m_branch == kExisting;
            const bool ready = existing ? (!m_candidates.empty() && m_profileError.isEmpty())
                                        : m_branch == kArchive
                                            ? (m_archiveInfo.valid && m_detectionError.isEmpty())
                                            : (m_branch == kGithub && m_detectionError.isEmpty() &&
                                               (m_sourceBox->currentIndex() != 2 ||
                                                !m_githubMirror->text().trimmed().isEmpty()));
            m_nextButton->setText(existing ? QStringLiteral("完成")
                                           : m_branch == kArchive ? QStringLiteral("开始导入")
                                                                  : QStringLiteral("继续安装"));
            m_nextButton->setEnabled(ready);
            break;
        }
    }
}

void SetupDialog::selectBranch(int branch) {
    m_branch = qBound(0, branch, 3);
    if (auto* branchStack = findChild<QStackedWidget*>(QStringLiteral("branchStack"))) {
        branchStack->setCurrentIndex(m_branch);
    }
    for (int i = 0; i < m_branchCards.size(); ++i) {
        m_branchCards[i]->setChecked(i == m_branch);
        m_branchCards[i]->update();
    }
    updateNavigation();
}

void SetupDialog::openSourceSelection() {
    m_replaceMode = true;
    m_stack->setCurrentIndex(kStepSource);
    updateNavigation();
}

void SetupDialog::showSourceGuideIfNeeded(int branch) {
    if (!m_embeddedInSheet) return;
    const QString baseKey = branch == kExisting ? QStringLiteral("source_existing")
                            : branch == kGithub ? QStringLiteral("source_github")
                            : branch == kPeer   ? QStringLiteral("source_peer")
                                                : QStringLiteral("source_archive");
    const QString key = m_replaceMode ? (QStringLiteral("replace_") + baseKey) : baseKey;
    if (AppSettings::instance().isGuideDismissed(key)) {
        return;
    }

    Icon heroIcon = Icon::kFolder;
    QString title;
    QString subtitle;
    QVector<GuideTip> tips;
    if (branch == kExisting) {
        heroIcon = Icon::kFolder;
        title = QStringLiteral("接管已有酒馆目录");
        subtitle = QStringLiteral("直接复用电脑上现有的 SillyTavern 目录，无需重复下载");
        tips = {
            {Icon::kFolder, QStringLiteral("选择酒馆所在目录"),
             QStringLiteral("支持标准 SillyTavern 目录与 ST-Launcher 整合包，自动识别结构。")},
            {Icon::kShield, QStringLiteral("原地安全接管"),
             QStringLiteral("不会移动或破坏原有角色卡、聊天记录与配置文件。")},
            {Icon::kCheck, QStringLiteral("接管后立即可用"),
             QStringLiteral("完成后回到主页即可一键启动，并支持与手机局域网同步。")},
        };
    } else if (branch == kGithub) {
        heroIcon = Icon::kDownload;
        title = QStringLiteral("在线下载全新酒馆");
        subtitle = QStringLiteral("自动拉取官方或镜像源码并安装运行依赖");
        tips = {
            {Icon::kDownload, QStringLiteral("支持官方源与镜像加速"),
             QStringLiteral("可自由选择 GitHub 官方源、Gitee 或自定义镜像地址。")},
            {Icon::kRefresh, QStringLiteral("支持后续一键更新"),
             QStringLiteral("安装完成后可在「管理」页随时检查并更新到新版本。")},
            {Icon::kCheck, QStringLiteral("自动补齐依赖"),
             QStringLiteral("自动核对 Node.js / Git 环境并完成依赖安装，就绪即可启动。")},
        };
    } else if (branch == kPeer) {
        heroIcon = Icon::kPhone;
        title = QStringLiteral("从手机接收酒馆");
        subtitle = QStringLiteral("同一局域网下直接接收手机端完整酒馆与资料");
        tips = {
            {Icon::kLanRadar, QStringLiteral("局域网加密直连"),
             QStringLiteral("电脑与手机连接同一 Wi-Fi，扫码或输入配对码即可建立加密通道。")},
            {Icon::kSync, QStringLiteral("完整同步程序与资料"),
             QStringLiteral("自动接收角色卡、聊天记录与附加目录，免手动拷贝。")},
            {Icon::kCheck, QStringLiteral("接收后自动配置"),
             QStringLiteral("校验完成后自动生成电脑端档案，回到主页即可启动。")},
        };
    } else {
        heroIcon = Icon::kPackage;
        title = QStringLiteral("从备份包导入酒馆");
        subtitle = QStringLiteral("使用双端互通的 .stsync.zip 备份包离线还原");
        tips = {
            {Icon::kPackage, QStringLiteral("选择 .stsync.zip 完整备份"),
             QStringLiteral("支持从电脑端或手机端导出的标准 ST-Sync 备份包。")},
            {Icon::kShield, QStringLiteral("离线安全校验"),
             QStringLiteral("自动校验清单与目录路径，无需联网即可完整还原。")},
            {Icon::kCheck, QStringLiteral("还原后即可启动"),
             QStringLiteral("导入完成后自动激活新酒馆，原有数据不会丢失。")},
        };
    }

    if (m_replaceMode) {
        tips.append({
            Icon::kShield,
            QStringLiteral("不会删除原有酒馆目录"),
            QStringLiteral("切换只会更改 ST-Sync 的托管指向，原来的酒馆文件夹与聊天资料会完整保留在硬盘原处，随时可切回或手动清理。"),
        });
    }

    InfoSheetConfig cfg;
    cfg.variant = InfoSheetConfig::Variant::kAcknowledge;
    cfg.guideKey = key;
    cfg.dontShowText = QStringLiteral("不再显示");
    cfg.confirmText = QStringLiteral("确认");
    cfg.size = SheetSize{520, 0, 380, 32};

    auto* tipsView = new GuideTipsView(heroIcon, title, subtitle, tips);
    InfoSheet::showOnce(this, cfg, tipsView);
}

void SetupDialog::onStepEntered(int stepIndex, quint64 seq) {
    if (seq != m_stepTransitionSeq || m_stack == nullptr || m_stack->currentIndex() != stepIndex) {
        return;
    }
    if (stepIndex == kStepConfig) {
        showSourceGuideIfNeeded(m_branch);
    }
}

int SetupDialog::execInWindow(QWidget* hostWindow) {
    if (hostWindow == nullptr || !hostWindow->isVisible()) {
        return exec();
    }

    TaskSheetConfig cfg;
    cfg.variant = TaskSheetConfig::Variant::kWizard;
    cfg.title = windowTitle();
    cfg.size = SheetSize{680, 600, 520, 32};
    cfg.compactChrome = true;

    m_embeddedInSheet = true;
    setWindowFlags(Qt::Widget);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAutoFillBackground(false);
    setStyleSheet(QStringLiteral("QDialog { background: transparent; }"));
    setMinimumSize(0, 0);
    setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);

    auto* sheet = new TaskSheet(cfg, this);
    sheet->setSheetId(QStringLiteral("task:setup_dialog"));
    sheet->setOnCancel([this] { reject(); });

    QEventLoop loop;
    int finalResult = QDialog::Rejected;
    bool detached = false;
    auto detachDialog = [this, hostWindow, &detached] {
        if (detached) return;
        detached = true;
        hide();
        m_embeddedInSheet = false;
        setAttribute(Qt::WA_TranslucentBackground, false);
        setStyleSheet(QString());
        setParent(hostWindow, Qt::Dialog);
    };

    auto dlgConn = connect(this, &QDialog::finished, sheet, [sheet, &finalResult](int res) {
        finalResult = res;
        sheet->closeSheet(res == QDialog::Accepted ? SheetResult::kAccepted : SheetResult::kRejected);
    });
    auto aboutConn = connect(sheet, &ModalSheet::aboutToClose, this, [detachDialog](SheetResult) {
        detachDialog();
    });
    auto doneConn = connect(sheet, &ModalSheet::finished, &loop, [&loop, detachDialog](SheetResult) {
        detachDialog();
        loop.quit();
    });
    QPointer<OverlayHost> host = OverlayHost::of(hostWindow);
    auto hostConn = connect(host, &QObject::destroyed, &loop, [&loop, detachDialog] {
        detachDialog();
        loop.quit();
    });

    show();
    sheet->showInWindow(hostWindow);

    // If opened directly onto kStepConfig (e.g. openBranchConfig), show its InfoSheet after enter settles.
    if (m_stack != nullptr && m_stack->currentIndex() == kStepConfig) {
        const quint64 seq = ++m_stepTransitionSeq;
        QTimer::singleShot(Theme::instance().reduceMotion() ? 0 : 210, this, [this, seq] {
            onStepEntered(kStepConfig, seq);
        });
    }

    loop.exec(QEventLoop::DialogExec);
    disconnect(dlgConn);
    disconnect(aboutConn);
    disconnect(doneConn);
    disconnect(hostConn);
    detachDialog();
    return finalResult;
}

void SetupDialog::openBranchConfig(int branch) {
    selectBranch(branch);
    if (m_stack != nullptr) {
        m_stack->setCurrentIndex(kStepConfig);
    }
    updateNavigation();
}

void SetupDialog::setFolderPath(const QString& path) {
    if (m_branch == kArchive && m_archivePath != nullptr) {
        m_archivePath->setText(path);
        if (m_archivePathField != nullptr) m_archivePathField->clearError();
    } else if (m_branch == kPeer && m_peerPath != nullptr) {
        m_peerPath->setText(path);
        if (m_peerPathField != nullptr) m_peerPathField->clearError();
    } else if (m_branch == kGithub && m_githubPath != nullptr) {
        m_githubPath->setText(path);
        if (m_githubField != nullptr) m_githubField->clearError();
    } else if (m_existingPath != nullptr) {
        m_existingPath->setText(path);
        if (m_existingField != nullptr) m_existingField->clearError();
    }
    updateNavigation();
}

QString SetupDialog::folderPath() const {
    if (m_branch == kArchive && m_archivePath != nullptr) {
        const QString typed = m_archivePath->text().trimmed();
        return typed.isEmpty() ? default_tavern_install_root() : typed;
    }
    if (m_branch == kGithub && m_githubPath != nullptr) {
        const QString typed = m_githubPath->text().trimmed();
        return typed.isEmpty() ? default_tavern_install_root() : typed;
    }
    if (m_branch == kPeer && m_peerPath != nullptr) {
        const QString typed = m_peerPath->text().trimmed();
        return typed.isEmpty() ? default_tavern_install_root() : typed;
    }
    if (m_existingPath != nullptr && !m_existingPath->text().trimmed().isEmpty()) {
        return m_existingPath->text().trimmed();
    }
    return m_githubPath != nullptr ? m_githubPath->text().trimmed() : QString();
}

QString SetupDialog::archiveFilePath() const {
    return m_archiveFile != nullptr ? m_archiveFile->text().trimmed() : QString();
}

void SetupDialog::switchToStep(int targetIndex) {
    if (m_stack == nullptr) return;
    const int clamped = qBound(0, targetIndex, m_stack->count() - 1);
    const int current = m_stack->currentIndex();
    if (clamped == current) return;

    const quint64 seq = ++m_stepTransitionSeq;

    if (!isVisible() || Theme::instance().reduceMotion() || m_stack->width() < 80) {
        m_stack->setCurrentIndex(clamped);
        QTimer::singleShot(0, this, [this, clamped, seq] { onStepEntered(clamped, seq); });
        return;
    }

    for (QWidget* old : m_stack->findChildren<QWidget*>(
             QStringLiteral("stsyncStepSlideOverlay"), Qt::FindDirectChildrenOnly)) {
        old->hide();
        old->deleteLater();
    }
    const QPixmap fromSnap = m_stack->grab();
    m_stack->setCurrentIndex(clamped);
    if (QWidget* nextWidget = m_stack->currentWidget()) {
        if (QLayout* lay = nextWidget->layout()) {
            lay->activate();
        }
    }
    const QPixmap toSnap = m_stack->grab();
    new StepSlideOverlay(fromSnap, toSnap, clamped > current ? 1 : -1, m_stack, [this, clamped, seq] {
        onStepEntered(clamped, seq);
    });
}

void SetupDialog::nextStep() {
    switchToStep(m_stack->currentIndex() + 1);
    updateNavigation();
}

void SetupDialog::previousStep() {
    const int current = m_stack->currentIndex();
    if (current == kStepResult) {
        m_session = Session::kIdle;
        if (m_resultDetailsToggle != nullptr) {
            m_resultDetailsToggle->setChecked(false);
        }
        switchToStep(kStepConfig);
    } else {
        switchToStep(qMax(0, current - 1));
    }
    updateNavigation();
}

bool SetupDialog::hasFieldError() const {
    const bool existingError = m_existingField != nullptr && m_existingField->hasError();
    const bool githubError = m_githubField != nullptr && m_githubField->hasError();
    const bool peerPathError = m_peerPathField != nullptr && m_peerPathField->hasError();
    const bool archiveFileError = m_archiveFileField != nullptr && m_archiveFileField->hasError();
    const bool archivePathError = m_archivePathField != nullptr && m_archivePathField->hasError();
    return existingError || githubError || peerPathError || archiveFileError || archivePathError;
}

bool SetupDialog::detectionRunning() const {
    return m_session != Session::kIdle;
}

bool SetupDialog::detectionScanning() const {
    // True from the start of the scan until its result has been published, so a
    // caller that waits for false always finds a complete result.
    return m_session == Session::kScanning && m_run != nullptr;
}

QString SetupDialog::activeCandidateRelativePath() const {
    if (m_selected_candidate < 0 || m_selected_candidate >= static_cast<int>(m_candidates.size())) {
        return QString();
    }
    return text_from_utf8(m_candidates[static_cast<std::size_t>(m_selected_candidate)]
                              .relative_path);
}

void SetupDialog::validateAndDetect() {
    m_existingField->clearError();
    m_githubField->clearError();
    m_peerPathField->clearError();
    if (m_archiveFileField != nullptr) m_archiveFileField->clearError();
    if (m_archivePathField != nullptr) m_archivePathField->clearError();
    m_profileError.clear();
    if (m_resultError != nullptr) {
        m_resultError->setText(QString());
    }

    if (m_branch == kExisting) {
        const QString path = m_existingPath->text().trimmed();
        if (path.isEmpty()) {
            m_existingField->setError(QStringLiteral("请选择酒馆目录，或切换到其他来源。"));
            m_existingPath->setFocus();
            updateNavigation();
            return;
        }
        const QFileInfo info(path);
        if (!info.exists() || !info.isDir()) {
            m_existingField->setError(
                QStringLiteral("目录不存在或不可访问：%1（请重新选择）").arg(path));
            m_existingPath->setFocus();
            updateNavigation();
            return;
        }
        startDetection(canonical_directory(path));
        return;
    }

    auto checkFreshTargetDirectory = [](const QString& dirPath, QString* errorOut) -> bool {
        const QDir dir(dirPath);
        if (!dir.exists()) return true;
        auto looksLikeTavern = [](const QDir& candidate) {
            return QFileInfo::exists(candidate.filePath(QStringLiteral("server.js"))) &&
                   QFileInfo::exists(candidate.filePath(QStringLiteral("package.json")));
        };
        if (looksLikeTavern(dir) || looksLikeTavern(QDir(dir.filePath(QStringLiteral("SillyTavern"))))) {
            if (errorOut != nullptr) {
                *errorOut = QStringLiteral("该目录已存在酒馆，若要直接接管请返回选择「已有文件夹」，或换一个空目录。");
            }
            return false;
        }
        const QStringList subdirs = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString& sub : subdirs) {
            const QDir child(dir.filePath(sub));
            if (looksLikeTavern(child) || looksLikeTavern(QDir(child.filePath(QStringLiteral("SillyTavern"))))) {
                if (errorOut != nullptr) {
                    *errorOut = QStringLiteral("该目录已存在酒馆，若要直接接管请返回选择「已有文件夹」，或换一个空目录。");
                }
                return false;
            }
        }
        const QStringList entries = dir.entryList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        if (!entries.isEmpty()) {
            if (errorOut != nullptr) {
                *errorOut = QStringLiteral("目标目录不为空，请新建或选择一个空目录。");
            }
            return false;
        }
        return true;
    };

    if (m_branch == kGithub) {
        QString path = m_githubPath->text().trimmed();
        if (path.isEmpty()) {
            path = default_tavern_install_root();
            QDir().mkpath(path);
        }
        const QDir target(path);
        const QFileInfo info(path);
        if (info.exists() && !info.isDir()) {
            m_githubField->setError(QStringLiteral("安装位置已存在同名文件：%1").arg(path));
            m_githubPath->setFocus();
            updateNavigation();
            return;
        }
        if (info.exists()) {
            QString targetErr;
            if (!checkFreshTargetDirectory(path, &targetErr)) {
                m_githubField->setError(targetErr);
                m_githubPath->setFocus();
                updateNavigation();
                return;
            }
        } else {
            QDir().mkpath(path);
        }
        const QString parent = QFileInfo::exists(path) ? path : target.absolutePath();
        const QFileInfo parentInfo(parent);
        const QString writable_root = parentInfo.exists() ? parent : parentInfo.absolutePath();
        if (!QFileInfo(writable_root).isWritable()) {
            m_githubField->setError(
                QStringLiteral("安装位置不可写：%1（请换一个目录或调整权限）").arg(writable_root));
            m_githubPath->setFocus();
            updateNavigation();
            return;
        }
        if (m_sourceBox->currentIndex() == 2 && m_githubMirror->text().trimmed().isEmpty()) {
            m_githubMirrorField->setError(QStringLiteral("请输入自定义 Git 仓库地址，或选择其他酒馆源码源。"));
            m_githubMirror->setFocus();
            updateNavigation();
            return;
        }
        AppSettings::instance().setDownloadSource(m_sourceBox->currentIndex() == 1
                                                      ? QStringLiteral("mirror")
                                                      : m_sourceBox->currentIndex() == 2
                                                          ? QStringLiteral("custom")
                                                          : QStringLiteral("official"));
        if (m_sourceBox->currentIndex() == 2)
            AppSettings::instance().setGitMirror(m_githubMirror->text().trimmed());
        m_session = Session::kIdle;
        m_cancelled = false;
        m_detectionError.clear();
        m_candidates.clear();
        m_detection = core::DetectionResult{};
        m_summary = QStringLiteral("安装位置：%1\n酒馆源码源：%2\n\n确认后将前往「管理」页下载酒馆程序并安装依赖。")
                        .arg(QDir::toNativeSeparators(canonical_directory(path)),
                             m_sourceBox->currentText());
        m_candidateField->setVisible(false);
        refreshCandidateView();
        switchToStep(kStepResult);
        updateNavigation();
        return;
    }

    if (m_branch == kArchive) {
        const QString archiveFile = m_archiveFile != nullptr ? m_archiveFile->text().trimmed() : QString();
        if (archiveFile.isEmpty()) {
            m_archiveFileField->setError(QStringLiteral("请先选择 .stsync.zip 备份包。"));
            m_archiveFile->setFocus();
            updateNavigation();
            return;
        }
        m_archiveInfo = inspect_stsync_archive(archiveFile);
        if (!m_archiveInfo.valid) {
            m_archiveFileField->setError(m_archiveInfo.error.isEmpty()
                                             ? QStringLiteral("无法识别该备份包，请确认选择了标准的 .stsync.zip 文件。")
                                             : m_archiveInfo.error);
            m_archiveFile->setFocus();
            updateNavigation();
            return;
        }
        if (m_archiveInfo.layout == QLatin1String("data-only")) {
            m_archiveFileField->setError(
                QStringLiteral("该备份包仅包含用户资料（data），首次设置请选择完整备份包。"));
            m_archiveFile->setFocus();
            updateNavigation();
            return;
        }
        QString targetPath = m_archivePath != nullptr ? m_archivePath->text().trimmed() : QString();
        if (targetPath.isEmpty()) {
            targetPath = default_tavern_install_root();
        }
        const QFileInfo targetInfo(targetPath);
        if (targetInfo.exists() && !targetInfo.isDir()) {
            m_archivePathField->setError(QStringLiteral("安装位置已存在同名文件：%1").arg(targetPath));
            m_archivePath->setFocus();
            updateNavigation();
            return;
        }
        if (targetInfo.exists()) {
            QString targetErr;
            if (!checkFreshTargetDirectory(targetPath, &targetErr)) {
                m_archivePathField->setError(targetErr);
                m_archivePath->setFocus();
                updateNavigation();
                return;
            }
        } else if (!QDir().mkpath(targetPath)) {
            m_archivePathField->setError(QStringLiteral("无法创建安装目录：%1").arg(targetPath));
            m_archivePath->setFocus();
            updateNavigation();
            return;
        }
        if (!QFileInfo(targetPath).isWritable()) {
            m_archivePathField->setError(
                QStringLiteral("安装位置不可写：%1（请换一个目录或调整权限）").arg(targetPath));
            m_archivePath->setFocus();
            updateNavigation();
            return;
        }
        m_session = Session::kIdle;
        m_cancelled = false;
        m_detectionError.clear();
        m_candidates.clear();
        m_detection = core::DetectionResult{};
        m_summary = QStringLiteral("备份包：%1\n安装位置：%2\n\n确认后将前往「管理」页解包并准备酒馆运行依赖。")
                        .arg(QFileInfo(archiveFile).fileName(),
                             QDir::toNativeSeparators(canonical_directory(targetPath)));
        m_candidateField->setVisible(false);
        refreshCandidateView();
        switchToStep(kStepResult);
        updateNavigation();
        return;
    }

    importFromPhone();
}

bool SetupDialog::importFromPhone() {
    if (m_receiveGeneration) return false;
    QString rawPeerPath = m_peerPath->text().trimmed();
    if (rawPeerPath.isEmpty()) {
        rawPeerPath = default_tavern_install_root();
    }
    const QString requested = QDir::cleanPath(
        QFileInfo(rawPeerPath).absoluteFilePath());
    if (requested.isEmpty() || QDir(requested).isRoot()) {
        m_peerPathField->setError(QStringLiteral("请选择酒馆目录。"));
        m_peerPath->setFocus();
        updateNavigation();
        return false;
    }
    const QFileInfo targetInfo(requested);
    if (targetInfo.isSymLink() || (targetInfo.exists() && !targetInfo.isDir())) {
        m_peerPathField->setError(QStringLiteral("目标位置不可用，请选择普通文件夹。"));
        updateNavigation();
        return false;
    }
    if (targetInfo.exists()) {
        QStringList preview;
        const QFileInfoList entries = QDir(requested).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        for (int index = 0; index < qMin(entries.size(), 8); ++index) {
            preview.append(entries.at(index).fileName());
        }
        if (!entries.isEmpty()) {
            m_peerPathField->setError(
                QStringLiteral("目标目录不为空，请换一个空目录：%1")
                    .arg(preview.join(QStringLiteral("、"))));
            updateNavigation();
            return false;
        }
    }

    const QString parent = QFileInfo(requested).absolutePath();
    const QFileInfo parentInfo(parent);
    if (!parentInfo.isDir() || parentInfo.isSymLink() || !parentInfo.isWritable()) {
        m_peerPathField->setError(QStringLiteral("目标所在文件夹不可写，请选择其他位置。"));
        updateNavigation();
        return false;
    }

    QString appDataRoot = qEnvironmentVariable("STSYNC_DATA_DIR");
    if (appDataRoot.isEmpty()) {
        appDataRoot = app_state_directory(QStandardPaths::AppLocalDataLocation);
    }
    const QString receiveRoot = QDir(appDataRoot).absoluteFilePath(
        QStringLiteral("setup/phone-receive"));
    if (!QDir().mkpath(receiveRoot)) {
        m_peerPathField->setError(QStringLiteral("无法准备接收位置，请检查应用存储空间。"));
        updateNavigation();
        return false;
    }

    if (!m_connections) {
        m_peerPathField->setError(QStringLiteral("应用连接服务尚未就绪，请从主窗口重新打开首次设置。"));
        updateNavigation();
        return false;
    }
    QString error;
    m_receiveGeneration = m_connections->requestSetupReceive(this, receiveRoot,
        [this, requested](quint64 generation, const QString& root,
                          const QVector<NativeTaskRecord>& records, bool cancelled) {
            if (generation != m_receiveGeneration) return;
            m_receiveGeneration = 0;
            if (cancelled) {
                m_peerPill->setStatus(Icon::kInfo, QStringLiteral("已取消接收"), StatusPill::Tone::kNeutral);
                m_peerPill->show();
                updateNavigation();
                return;
            }
            importVerifiedPhone(requested, root, records);
        }, &error);
    if (!m_receiveGeneration) {
        m_peerPathField->setError(error);
        updateNavigation();
        return false;
    }
    return true;
}

bool SetupDialog::importVerifiedPhone(const QString& requested, const QString& receiveRoot,
                                     QVector<NativeTaskRecord> records) {
    const QFileInfo targetInfo(requested);
    const QString parent = targetInfo.absolutePath();
    const QFileInfo parentInfo(parent);
    if (targetInfo.isSymLink() || (targetInfo.exists() && !targetInfo.isDir()) ||
        !parentInfo.isDir() || parentInfo.isSymLink() || !parentInfo.isWritable()) {
        m_peerPathField->setError(QStringLiteral("接收期间目标目录已变化，请重新核对目录。"));
        updateNavigation();
        return false;
    }
    if (records.isEmpty()) {
        m_peerPill->setStatus(Icon::kAlert, QStringLiteral("手机共享内容尚未完整接收并校验"),
                              StatusPill::Tone::kWarning);
        updateNavigation();
        return false;
    }

    const QString receiveRootCanonical = QDir::fromNativeSeparators(
        QFileInfo(receiveRoot).canonicalFilePath());
    if (receiveRootCanonical.isEmpty()) {
        m_peerPathField->setError(QStringLiteral("接收位置不可访问，请重试连接。"));
        updateNavigation();
        return false;
    }
    QVector<NativeTaskRecord> currentReceiveRecords;
    currentReceiveRecords.reserve(records.size());
    for (const NativeTaskRecord& record : records) {
        const QString stagedPath = QDir::fromNativeSeparators(
            QFileInfo(record.staged_content_path).canonicalFilePath());
        if (!stagedPath.isEmpty() && path_is_within(stagedPath, receiveRootCanonical)) {
            currentReceiveRecords.push_back(record);
        }
    }
    if (currentReceiveRecords.isEmpty()) {
        m_peerPathField->setError(QStringLiteral("当前接收位置没有可导入的完整资料，请重新接收。"));
        updateNavigation();
        return false;
    }
    records = std::move(currentReceiveRecords);
    QTemporaryDir staging(QDir(parent).filePath(QStringLiteral(".stsync-phone-XXXXXX")));
    if (!staging.isValid()) {
        m_peerPathField->setError(QStringLiteral("无法创建导入暂存，请检查磁盘空间和权限。"));
        updateNavigation();
        return false;
    }
    QHash<QString, QString> seenPaths;
    for (const NativeTaskRecord& record : records) {
        if (record.mapping_id != records.first().mapping_id ||
            record.root_id != records.first().root_id || record.state != QStringLiteral("verified")) {
            m_peerPathField->setError(QStringLiteral("接收内容包含不同共享目录，请重新选择一组内容。"));
            updateNavigation();
            return false;
        }
        const QByteArray pathBytes = record.path.toUtf8();
        const std::string relative(pathBytes.constData(), static_cast<std::size_t>(pathBytes.size()));
        const auto normalized = core::normalize_relative_path(relative, core::PathRules::windows());
        if (!normalized.ok() || normalized.path.value != relative || relative.find('\\') != std::string::npos) {
            m_peerPathField->setError(QStringLiteral("接收清单包含无效路径，未导入任何文件。"));
            updateNavigation();
            return false;
        }
        const QString relativeText = QString::fromUtf8(relative.c_str());
        const QString key = relativeText.toCaseFolded();
        if (seenPaths.contains(key)) {
            if (seenPaths.value(key) != record.digest) {
                m_peerPathField->setError(QStringLiteral("接收的文件存在重名冲突，请检查后重试。"));
                updateNavigation();
                return false;
            }
            continue;
        }
        seenPaths.insert(key, record.digest);

        const QString sourcePath = QDir::fromNativeSeparators(
            QFileInfo(record.staged_content_path).canonicalFilePath());
        if (sourcePath.isEmpty() || !path_is_within(sourcePath, receiveRootCanonical) ||
            QFileInfo(record.staged_content_path).isSymLink() ||
            !QFileInfo(sourcePath).isFile() || QFileInfo(sourcePath).isSymLink() ||
            record.size_bytes > 8ULL * 1024 * 1024 * 1024 ||
            !record.digest.startsWith(QStringLiteral("sha256:"))) {
            m_peerPathField->setError(QStringLiteral("已校验暂存已失效，请重新接收该目录。"));
            updateNavigation();
            return false;
        }

        QString digest = record.digest.mid(QStringLiteral("sha256:").size()).toLower();
        if (digest.size() != 64) {
            m_peerPathField->setError(QStringLiteral("接收记录摘要无效，未导入任何文件。"));
            updateNavigation();
            return false;
        }
        const QString outputPath = QDir(staging.path()).filePath(relativeText);
        const QFileInfo outputInfo(outputPath);
        const QString outputParent = QDir::cleanPath(outputInfo.absolutePath());
        const QString stagingRoot = QDir::cleanPath(staging.path());
        if (!QDir().mkpath(outputInfo.absolutePath()) || outputInfo.isSymLink() ||
            (outputParent != stagingRoot && !path_is_within(outputParent, stagingRoot))) {
            m_peerPathField->setError(QStringLiteral("无法安全准备导入文件，请检查接收路径。"));
            updateNavigation();
            return false;
        }
        QFile input(sourcePath);
        QSaveFile output(outputPath);
        output.setDirectWriteFallback(false);
        if (!input.open(QIODevice::ReadOnly) || !output.open(QIODevice::WriteOnly)) {
            m_peerPathField->setError(QStringLiteral("无法读取或写入接收文件，请检查磁盘空间和权限。"));
            updateNavigation();
            return false;
        }
        core::Sha256 hash;
        quint64 copied = 0;
        while (!input.atEnd()) {
            const QByteArray bytes = input.read(256 * 1024);
            if (bytes.isEmpty() && input.error() != QFileDevice::NoError) break;
            hash.update(bytes.constData(), static_cast<std::size_t>(bytes.size()));
            copied += static_cast<quint64>(bytes.size());
            if (output.write(bytes) != bytes.size()) break;
        }
        const QString actual = QString::fromStdString(core::to_lower_hex(hash.finish()));
        if (input.error() != QFileDevice::NoError || output.error() != QFileDevice::NoError ||
            copied != record.size_bytes || actual != digest || !output.commit()) {
            m_peerPathField->setError(QStringLiteral("接收文件校验失败，请重新接收。"));
            updateNavigation();
            return false;
        }
    }

    for (const QString& requiredFile :
         {QStringLiteral("server.js"), QStringLiteral("package.json"),
          QStringLiteral("package-lock.json"), QStringLiteral("default/config.yaml")}) {
        const QFileInfo requiredInfo(QDir(staging.path()).filePath(requiredFile));
        if (!requiredInfo.isFile() || requiredInfo.isSymLink()) {
            m_peerPathField->setError(QStringLiteral(
                "接收内容缺少酒馆运行所需文件。请在手机更新共享内容后重新接收。"));
            updateNavigation();
            return false;
        }
    }

    const QString user_data_root = QDir(staging.path()).filePath(QStringLiteral("data/default-user"));
    QFileInfo user_data_info(user_data_root);
    if (user_data_info.exists() && (user_data_info.isSymLink() || !user_data_info.isDir())) {
        m_peerPathField->setError(QStringLiteral("初始化资料目录无法安全使用，接收内容仍保留在暂存区。"));
        updateNavigation();
        return false;
    }
    if (!user_data_info.exists() && !QDir().mkpath(user_data_root)) {
        m_peerPathField->setError(QStringLiteral("无法准备首次运行资料，接收内容仍保留在暂存区。"));
        updateNavigation();
        return false;
    }
    const QString initial_settings_path = QDir(user_data_root).filePath(QStringLiteral("settings.json"));
    const QFileInfo initial_settings_info(initial_settings_path);
    if (initial_settings_info.exists()) {
        if (initial_settings_info.isSymLink() || !initial_settings_info.isFile()) {
            m_peerPathField->setError(QStringLiteral("初始化资料无法安全使用，接收内容仍保留在暂存区。"));
            updateNavigation();
            return false;
        }
    } else {
        QSaveFile initial_settings(initial_settings_path);
        initial_settings.setDirectWriteFallback(false);
        const QByteArray empty_settings = QByteArrayLiteral("{}");
        if (!initial_settings.open(QIODevice::WriteOnly) ||
            initial_settings.write(empty_settings) != empty_settings.size() ||
            !initial_settings.commit()) {
            m_peerPathField->setError(QStringLiteral("无法准备首次运行资料，接收内容仍保留在暂存区。"));
            updateNavigation();
            return false;
        }
    }

    ScanOptions scanOptions;
    const ScanResult scan = scan_directory_tree(path_from_utf8(utf8_from_text(staging.path())),
                                                scanOptions);
    const core::DetectionResult detection = core::detect_tavern_layout(
        to_directory_observations(scan));
    if (!scan.ok() || detection.candidates.empty()) {
        m_peerPill->setStatus(Icon::kAlert, QStringLiteral("接收内容尚未组成完整酒馆目录"),
                              StatusPill::Tone::kWarning);
        m_peerPill->show();
        m_peerPathField->setError(QStringLiteral("接收到的酒馆文件不完整，缺少入口文件。"
                                                 "返回连接窗口接收剩余文件后重试。"));
        updateNavigation();
        return false;
    }

    // Recheck the destination after the network transfer so a concurrent local
    // edit is preserved and reported as a conflict.
    if (QFileInfo::exists(requested)) {
        const QFileInfoList entries = QDir(requested).entryInfoList(
            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        if (QFileInfo(requested).isSymLink() || !entries.isEmpty() || !QDir().rmdir(requested)) {
            m_peerPathField->setError(QStringLiteral("目标目录不为空，请换一个空目录重试。"));
            updateNavigation();
            return false;
        }
    }
    const QString stageName = QFileInfo(staging.path()).fileName();
    const QString targetName = QFileInfo(requested).fileName();
    if (targetName.isEmpty() || !QDir(parent).rename(stageName, targetName)) {
        if (targetInfo.exists()) QDir().mkpath(requested);
        m_peerPathField->setError(QStringLiteral("导入未完成，请检查磁盘空间和权限。"));
        updateNavigation();
        return false;
    }

    m_receivedFromPeer = true;
    m_existingPath->setText(QDir::toNativeSeparators(requested));
    selectBranch(kExisting);
    m_peerPill->setStatus(Icon::kCheck,
                          QStringLiteral("已导入并校验 %1 项文件").arg(seenPaths.size()),
                          StatusPill::Tone::kSuccess);
    m_peerPill->show();
    startDetection(requested);
    return true;
}

void SetupDialog::beginDetection() {
    validateAndDetect();
}

bool SetupDialog::attemptDetection() {
    validateAndDetect();
    return detectionRunning();
}

void SetupDialog::startDetection(const QString& root) {
    if (m_worker.joinable()) {
        m_worker.join();
    }
    m_run = std::make_shared<SetupDetectionRun>();
    m_session = Session::kScanning;
    m_cancelled = false;
    m_detectionError.clear();
    m_candidates.clear();
    m_detection = core::DetectionResult{};
    m_selected_candidate = 0;
    m_scanned_directories = 0;
    m_file_count = 0;
    m_byte_count = 0;
    m_unreadable_count = 0;
    m_skipped_directories = 0;
    m_root_readable = true;
    m_summary.clear();
    m_profileError.clear();
    if (m_resultError != nullptr) {
        m_resultError->setText(QString());
    }
    m_candidateField->setVisible(false);
    m_resultText->setContent(QString());
    m_progressBar->setValue(0);
    if (Theme::instance().reduceMotion()) {
        // A moving busy indicator is a continuous animation; without motion the
        // counted directories carry the progress instead.
        m_progressBar->setRange(0, 100);
    } else {
        m_progressBar->setRange(0, 0);
    }
    setProgressText(QStringLiteral("正在读取目录结构…"));
    switchToStep(kStepProgress);

    const std::shared_ptr<SetupDetectionRun> run = m_run;
    const std::filesystem::path scanned_root = path_from_utf8(profile_root_text(root));
    SetupDialog* self = this;
    m_worker = std::thread([run, scanned_root, self] {
        ScanOptions options;
        // Local management directories are skipped by the platform scan as well
        // as by the core, so the walk stays bounded on a real installation.
        for (const core::ExclusionRule& rule : core::default_exclusion_rules()) {
            if (!rule.pattern.empty() && rule.pattern.back() != '*' &&
                rule.pattern.find('/') == std::string::npos) {
                options.skip_directories.push_back(rule.pattern);
            }
        }
        options.cancelled = [run] { return run->cancel.load(std::memory_order_relaxed); };
        options.progress = [run](const std::string& relative_path, std::size_t index) {
            run->scanned.store(static_cast<int>(index), std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> guard(run->mutex);
                run->current_path = relative_path;
            }
            return !run->cancel.load(std::memory_order_relaxed);
        };

        ScanResult scan = scan_directory_tree(scanned_root, options);
        if (run->cancel.load(std::memory_order_relaxed)) {
            run->done.store(true, std::memory_order_release);
            return;
        }
        std::vector<core::DirectoryObservation> observations = to_directory_observations(scan);
        core::DetectOptions detect;
        // Management directories (.git, node_modules, sync metadata) carry their
        // marker on their own observation and are skipped, so a tavern that
        // contains them is still evaluated by its entry, manifest and asset
        // markers.
        detect.skip_managed_directories = true;
        core::DetectionResult detection = detect_tavern_layout(observations, detect);
        {
            std::lock_guard<std::mutex> guard(run->mutex);
            run->scan = std::move(scan);
            run->observations = std::move(observations);
            run->detection = std::move(detection);
        }
        run->done.store(true, std::memory_order_release);
        // Publish the result on the next event loop turn instead of waiting for
        // the progress poll, so the interface leaves the scanning phase as soon
        // as the walk is over. A destroyed dialog simply drops the call.
        SetupDialog* dialog = self;
        QMetaObject::invokeMethod(
            dialog, [dialog] { dialog->pollDetection(); }, Qt::QueuedConnection);
    });

    m_pollTimer->start();
    updateNavigation();
}

void SetupDialog::pollDetection() {
    if (m_run == nullptr) {
        return;
    }
    const int scanned = m_run->scanned.load(std::memory_order_relaxed);
    std::string current;
    {
        std::lock_guard<std::mutex> guard(m_run->mutex);
        current = m_run->current_path;
    }
    QString text = QStringLiteral("已读取 %1 个目录").arg(scanned);
    if (!current.empty()) {
        text += QStringLiteral("，当前：%1").arg(text_from_utf8(current));
    }
    setProgressText(text);
    if (m_run->done.load(std::memory_order_acquire)) {
        applyDetectionResult();
    }
}

void SetupDialog::setProgressText(const QString& text) {
    if (m_progressLabel != nullptr) {
        m_progressLabel->setText(text);
    }
}

void SetupDialog::resetSummary() {
    if (!m_summary.isEmpty() && m_resultText != nullptr) {
        m_resultText->setContent(m_summary);
    }
}

void SetupDialog::applyDetectionResult() {
    if (m_run == nullptr || m_session != Session::kScanning) {
        // A cancelled or already published run is discarded here.
        return;
    }
    m_pollTimer->stop();

    ScanResult scan;
    core::DetectionResult detection;
    std::string current;
    {
        std::lock_guard<std::mutex> guard(m_run->mutex);
        current = m_run->current_path;
        scan = m_run->scan;
        detection = m_run->detection;
    }

    if (scan.cancelled) {
        m_session = Session::kIdle;
        m_cancelled = true;
        setProgressText(QStringLiteral("已取消检测"));
        return;
    }

    m_session = Session::kReview;
    m_scanned_directories = scan.directories.size();
    m_file_count = scan.file_count;
    m_byte_count = scan.byte_count;
    m_unreadable_count = scan.unreadable_count();
    m_root_readable = scan.root_readable;
    m_detection = detection;
    m_candidates = detection.candidates;
    m_skipped_directories = detection.skipped_directories;
    m_selected_candidate = 0;
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(100);

    QStringList lines;
    lines.append(QStringLiteral("根目录：%1").arg(m_existingPath->text().trimmed()));
    lines.append(QStringLiteral("已读取目录 %1 个，文件 %2 个，合计 %3")
                     .arg(m_scanned_directories)
                     .arg(m_file_count)
                     .arg(human_bytes(m_byte_count)));
    if (m_unreadable_count > 0) {
        lines.append(QStringLiteral("不可读目录 %1 个，已跳过并记录。").arg(m_unreadable_count));
    }
    if (!m_root_readable) {
        lines.append(QStringLiteral("结论：所选目录无法读取，请检查路径与权限。"));
        m_detectionError = QStringLiteral("所选目录无法读取，请检查路径与权限。");
        m_progressLabel->setText(QStringLiteral("目录不可读"));
    } else if (m_candidates.empty()) {
        lines.append(QStringLiteral("结论：未检测到酒馆，请确认所选目录包含 SillyTavern 的 server.js 与 package.json。"));
        m_detectionError = QStringLiteral("未在该目录中检测到酒馆，请选择包含酒馆的文件夹。");
        m_progressLabel->setText(QStringLiteral("未检测到酒馆"));
    } else {
        m_detectionError.clear();
        m_progressLabel->setText(
            QStringLiteral("检测完成：发现 %1 个酒馆实例").arg(m_candidates.size()));
    }

    if (const core::TavernCandidate* primary = detection.primary()) {
        lines.append(QString());
        lines.append(QStringLiteral("识别到 SillyTavern 本体候选：%1")
                         .arg(describe_relative(primary->relative_path)));
        lines.append(primary->kind == core::LayoutKind::kTavernInLauncher
            ? QStringLiteral("启动器关联：上层发现启动脚本线索，尚未核验为官方 ST-Launcher；不会据此自动选择 Launcher 安装。")
            : QStringLiteral("启动器关联：本次扫描未确认 ST-Launcher 归属；只选择内层本体时，不检查扫描范围之外的父目录。"));
    }
    const bool hasLauncherClue = std::any_of(m_candidates.begin(), m_candidates.end(),
        [](const core::TavernCandidate& candidate) {
            return candidate.kind == core::LayoutKind::kTavernInLauncher;
        });
    if (hasLauncherClue) {
        lines.append(QStringLiteral("启动脚本线索目录：%1")
                         .arg(describe_relative(detection.launcher_root)));
    }
    if (!detection.material_space_root.empty()) {
        lines.append(QStringLiteral("资料空间：%1")
                         .arg(describe_relative(detection.material_space_root)));
    }

    if (!m_candidates.empty()) {
        lines.append(QString());
        lines.append(QStringLiteral("候选（%1）：").arg(m_candidates.size()));
        const std::size_t shown = std::min<std::size_t>(m_candidates.size(), 20);
        for (std::size_t index = 0; index < shown; ++index) {
            const core::TavernCandidate& candidate = m_candidates[index];
            lines.append(QStringLiteral("%1. %2（置信度 %3，版本 %4，标记 %5）")
                             .arg(index + 1)
                             .arg(describe_relative(candidate.relative_path))
                             .arg(candidate.confidence)
                             .arg(candidate.version.empty() ? QStringLiteral("未读取到")
                                                            : text_from_utf8(candidate.version))
                             .arg(describe_markers(candidate.markers)));
            if (!candidate.entry_relative_path.empty()) {
                std::string entry = candidate.entry_relative_path;
                if (!candidate.relative_path.empty() &&
                    entry.rfind(candidate.relative_path + "/", 0) == 0) {
                    entry = entry.substr(candidate.relative_path.size() + 1);
                }
                lines.append(QStringLiteral("   入口：%1").arg(text_from_utf8(entry)));
            }
            lines.append(QStringLiteral("   用户资料目录数：%1，资料根：%2")
                             .arg(candidate.user_directory_count)
                             .arg(candidate.has_data_root ? QStringLiteral("存在")
                                                          : QStringLiteral("未发现")));
        }
    }

    if (!detection.notes.empty()) {
        lines.append(QString());
        lines.append(QStringLiteral("说明项："));
        for (const core::DetectionNoteRecord& note : detection.notes) {
            lines.append(QStringLiteral("· %1 — %2")
                             .arg(text_from_utf8(label_for_detection_note(note.note)),
                                  describe_relative(note.relative_path)));
        }
    }
    if (!scan.notes.empty()) {
        lines.append(QString());
        lines.append(QStringLiteral("读取记录（%1）：").arg(scan.notes.size()));
        const std::size_t shown = std::min<std::size_t>(scan.notes.size(), 12);
        for (std::size_t index = 0; index < shown; ++index) {
            const ScanNote& note = scan.notes[index];
            lines.append(QStringLiteral("· %1 — %2")
                             .arg(describe_relative(note.relative_path),
                                  text_from_utf8(note.detail)));
        }
        if (scan.notes.size() > shown) {
            lines.append(QStringLiteral("· 其余 %1 条见任务区日志")
                             .arg(scan.notes.size() - shown));
        }
    }
    if (m_skipped_directories > 0) {
        lines.append(QStringLiteral("按默认规则跳过的管理目录：%1 个").arg(m_skipped_directories));
    }
    m_summary = lines.join(QLatin1Char('\n'));
    // The profile is built first so the candidate view can show a validation
    // error from the same result.
    buildProfile();
    refreshCandidateView();
    switchToStep(kStepResult);
    updateNavigation();
}

void SetupDialog::refreshCandidateView() {
    if (m_resultText != nullptr) {
        QString text = m_summary;
        if (!m_profileError.isEmpty()) {
            text += QStringLiteral("\n\n档案校验未通过：\n%1").arg(m_profileError);
        }
        m_resultText->setContent(text);
    }

    const QString errorText = !m_profileError.isEmpty() ? m_profileError : m_detectionError;
    if (m_resultError != nullptr) {
        m_resultError->setText(errorText);
        m_resultError->setVisible(!errorText.isEmpty());
    }

    const bool has_candidates = !m_candidates.empty();
    const bool multi_candidates = m_candidates.size() > 1;
    m_candidateField->setVisible(multi_candidates);

    if (m_branch == kExisting) {
        if (has_candidates && errorText.isEmpty()) {
            const int idx = qBound(0, m_selected_candidate, static_cast<int>(m_candidates.size()) - 1);
            const core::TavernCandidate& chosen = m_candidates[static_cast<std::size_t>(idx)];
            const QString version = chosen.version.empty()
                                        ? QString()
                                        : QStringLiteral("  版本 %1").arg(text_from_utf8(chosen.version));
            m_resultHeadline->setText(QStringLiteral("已识别酒馆") + version);
            const QString rootPath = m_existingPath->text().trimmed();
            const QString rel = text_from_utf8(chosen.relative_path);
            const QString displayPath = rel.isEmpty()
                                            ? QDir::toNativeSeparators(rootPath)
                                            : QDir::toNativeSeparators(QDir(rootPath).filePath(rel));
            m_resultPathValue->setText(displayPath);
            m_resultPathValue->show();
            const QString scopeText = m_wholeSpace->isChecked() ? QStringLiteral("同步范围：酒馆及同级附加目录")
                                                                : QStringLiteral("同步范围：仅酒馆");
            m_resultMetaValue->setText(scopeText);
            m_resultMetaValue->show();
        } else {
            m_resultHeadline->setText(QStringLiteral("未找到可用酒馆"));
            m_resultPathValue->setText(QDir::toNativeSeparators(m_existingPath->text().trimmed()));
            m_resultPathValue->setVisible(!m_existingPath->text().trimmed().isEmpty());
            m_resultMetaValue->hide();
        }
        if (m_resultDetailsToggle != nullptr) {
            m_resultDetailsToggle->setVisible(!m_summary.isEmpty());
        }
    } else if (m_branch == kGithub) {
        m_resultHeadline->setText(errorText.isEmpty() ? QStringLiteral("下载配置已就绪")
                                                      : QStringLiteral("配置未就绪"));
        const QString displayPath = m_githubPath->text().trimmed().isEmpty()
                                        ? QDir::toNativeSeparators(default_tavern_install_root())
                                        : QDir::toNativeSeparators(m_githubPath->text().trimmed());
        m_resultPathValue->setText(displayPath);
        m_resultPathValue->setVisible(!displayPath.isEmpty());
        m_resultMetaValue->setText(QStringLiteral("酒馆源码源：%1").arg(m_sourceBox->currentText()));
        m_resultMetaValue->show();
        if (m_resultDetailsToggle != nullptr) {
            m_resultDetailsToggle->setVisible(false);
            m_resultDetailsToggle->setChecked(false);
        }
    } else if (m_branch == kArchive) {
        m_resultHeadline->setText(errorText.isEmpty() ? QStringLiteral("备份包导入已就绪")
                                                      : QStringLiteral("配置未就绪"));
        const QString rawTarget = m_archivePath != nullptr ? m_archivePath->text().trimmed() : QString();
        const QString displayPath = rawTarget.isEmpty()
                                        ? QDir::toNativeSeparators(default_tavern_install_root())
                                        : QDir::toNativeSeparators(rawTarget);
        m_resultPathValue->setText(displayPath);
        m_resultPathValue->setVisible(!displayPath.isEmpty());
        m_resultMetaValue->setText(
            QStringLiteral("备份包：%1")
                .arg(QFileInfo(m_archiveFile != nullptr ? m_archiveFile->text().trimmed() : QString()).fileName()));
        m_resultMetaValue->show();
        if (m_resultDetailsToggle != nullptr) {
            m_resultDetailsToggle->setVisible(false);
            m_resultDetailsToggle->setChecked(false);
        }
    }

    if (!has_candidates) {
        m_candidateBox->clear();
        return;
    }
    const int previous = m_selected_candidate;
    m_candidateBox->blockSignals(true);
    m_candidateBox->clear();
    for (const core::TavernCandidate& candidate : m_candidates) {
        QString label = describe_relative(candidate.relative_path);
        if (!candidate.version.empty()) {
            label += QStringLiteral(" (%1)").arg(text_from_utf8(candidate.version));
        }
        m_candidateBox->addItem(label);
    }
    m_selected_candidate = qBound(0, previous, static_cast<int>(m_candidates.size()) - 1);
    m_candidateBox->setCurrentIndex(m_selected_candidate);
    m_candidateBox->blockSignals(false);
}

void SetupDialog::buildProfile() {
    m_profile = Profile{};
    m_profileError.clear();
    if (m_branch != kExisting || m_candidates.empty()) {
        updateNavigation();
        return;
    }

    const int index = qBound(0, m_selected_candidate, static_cast<int>(m_candidates.size()) - 1);
    const core::TavernCandidate& chosen = m_candidates[static_cast<std::size_t>(index)];
    const QString typed_root = m_existingPath->text().trimmed();
    const QString selected_root =
        typed_root.isEmpty() ? QString() : canonical_directory(typed_root);

    // Instances are stored relative to the material space, and an instance path
    // may not be empty, so a tavern that is the selected directory itself is
    // recorded as the leaf of its parent directory.
    QString data_space_root = selected_root;
    if (chosen.relative_path.empty()) {
        data_space_root = QDir::cleanPath(QFileInfo(selected_root).absolutePath());
    }
    const QString leaf = QFileInfo(selected_root).fileName();
    if (data_space_root.isEmpty() || leaf.isEmpty()) {
        m_profileError = QStringLiteral("无法确定资料空间根目录，请重新选择目录。");
        updateNavigation();
        return;
    }

    const QString root_text = QDir::toNativeSeparators(data_space_root);
    Profile existing;
    const ProfileStore store(path_from_utf8(profile_root_text(m_profileFile)));
    if (const std::optional<LoadedProfile> loaded = store.load(nullptr)) {
        if (loaded->profile.data_space_root == profile_root_text(root_text)) {
            existing = loaded->profile;
        }
    }

    m_profile.schema_version = 1;
    m_profile.profile_id = existing.profile_id.empty()
                               ? utf8_from_text(stable_id(QStringLiteral("profile-"), root_text))
                               : existing.profile_id;
    m_profile.display_name =
        !existing.display_name.empty()
            ? existing.display_name
            : utf8_from_text(leaf.isEmpty() ? QStringLiteral("资料空间") : leaf);
    m_profile.data_space_root = profile_root_text(root_text);
    m_profile.launcher_root = m_detection.launcher_root;
    m_profile.created_utc = existing.created_utc.empty() ? utf8_from_text(utc_now())
                                                         : existing.created_utc;
    m_profile.updated_utc = utf8_from_text(utc_now());
    m_profile.mappings = existing.mappings;

    for (std::size_t order = 0; order < m_candidates.size(); ++order) {
        const core::TavernCandidate& candidate = m_candidates[order];
        TavernInstance instance;
        instance.relative_path = instance_relative_path(candidate, leaf);
        instance.instance_id = utf8_from_text(
            stable_id(QStringLiteral("instance-"), root_text + QLatin1Char('|') +
                                                       text_from_utf8(instance.relative_path)));
        instance.display_name = candidate.display_name.empty()
                                    ? instance.relative_path
                                    : candidate.display_name;
        // The candidate entry is relative to the scanned root; the profile stores
        // it relative to the instance directory.
        std::string entry = candidate.entry_relative_path;
        if (!candidate.relative_path.empty() &&
            entry.rfind(candidate.relative_path + "/", 0) == 0) {
            entry = entry.substr(candidate.relative_path.size() + 1);
        }
        instance.entry_relative_path = entry;
        instance.data_relative_path =
            candidate.has_data_root || m_receivedFromPeer
                ? instance.relative_path + "/data"
                : std::string();
        instance.version_hint = candidate.version;
        if (candidate.kind == core::LayoutKind::kTavernInLauncher) {
            instance.launcher_relative_path = m_detection.launcher_root;
        }
        instance.branch = "release";
        // The commit is read only when the instance carries a git worktree; a
        // takeover of a plain copy keeps an empty version identity instead of a
        // guessed one.
        instance.commit = utf8_from_text(read_git_commit(QDir::toNativeSeparators(
            text_from_utf8(resolve_relative(profile_root_text(root_text),
                                            instance.relative_path)))));
        instance.sync_method = SyncMethod::kFileSync;
        instance.active = static_cast<int>(order) == index;
        m_profile.instances.push_back(std::move(instance));
    }

    m_profile.scope = core::SyncScope{};
    m_profile.scope.kind = m_wholeSpace != nullptr && m_wholeSpace->isChecked()
                               ? core::ScopeKind::kWholeMaterialSpace
                               : core::ScopeKind::kTavernOnly;
    m_profile.scope.tavern_relative_path =
        m_profile.instances[static_cast<std::size_t>(index)].relative_path;
    m_profile.scope.extras.clear();
    m_profile.scope.exclusions.clear();

    // The profile is only accepted when the frozen validation accepts it.
    const ProfileReport report = validate_profile(m_profile);
    if (!report.ok()) {
        QStringList problems;
        for (const ProfileIssue& issue : report.blocking) {
            problems.append(text_from_utf8(issue.detail));
        }
        for (const core::MappingIssue& issue : report.mapping_blocking) {
            problems.append(text_from_utf8(issue.detail));
        }
        m_profileError = QStringLiteral("档案校验未通过：%1").arg(problems.join(QStringLiteral("；")));
    }
    updateNavigation();
}

void SetupDialog::cancelDetection() {
    if (!detectionRunning()) {
        return;
    }
    if (m_run) {
        m_run->cancel.store(true, std::memory_order_relaxed);
    }
    // The session ends now: the worker stops at the next directory boundary and
    // its result is discarded, so nothing is written and no state is claimed.
    m_session = Session::kIdle;
    m_cancelled = true;
    m_pollTimer->stop();
    setProgressText(QStringLiteral("已取消检测，可重新选择目录。"));
    if (m_resultText != nullptr) {
        m_resultText->setContent(QStringLiteral("已取消检测。"));
    }
    m_candidates.clear();
    m_detection = core::DetectionResult{};
    m_profileError.clear();
    if (m_resultError != nullptr) {
        m_resultError->setText(QString());
    }
    if (m_stack->currentIndex() == kStepProgress) {
        switchToStep(kStepConfig);
    }
    updateNavigation();
}

void SetupDialog::finishSetup() {
    AppSettings& settings = AppSettings::instance();
    m_profileError.clear();

    if (m_branch == kExisting) {
        if (m_candidates.empty()) {
            m_existingField->setError(QStringLiteral("未识别到酒馆实例，无法写入档案。"));
            m_stack->setCurrentIndex(kStepConfig);
            updateNavigation();
            return;
        }
        if (m_profile.data_space_root.empty() || m_profile.instances.empty()) {
            buildProfile();
        }
        const ProfileReport report = validate_profile(m_profile);
        if (!report.ok()) {
            QStringList problems;
            for (const ProfileIssue& issue : report.blocking) {
                problems.append(text_from_utf8(issue.detail));
            }
            for (const core::MappingIssue& issue : report.mapping_blocking) {
                problems.append(text_from_utf8(issue.detail));
            }
            m_profileError = problems.join(QStringLiteral("；"));
            m_existingField->setError(QStringLiteral("档案校验未通过，未写入：%1").arg(m_profileError));
            refreshCandidateView();
            updateNavigation();
            return;
        }

        m_profile.updated_utc = utf8_from_text(utc_now());
        bool committed = false;
        if (m_profileCommitter) {
            // The application owns recovery, persistence and publication as one
            // activation flow. Never fall back to a direct write after rejection.
            committed = m_profileCommitter(m_profile, &m_profileError);
        } else {
            const ProfileStore store(path_from_utf8(profile_root_text(m_profileFile)));
            const StoreResult result = store.save(m_profile);
            committed = result.ok;
            if (!committed) m_profileError = text_from_utf8(result.message);
        }
        if (!committed) {
            if (m_profileError.isEmpty()) {
                m_profileError = QStringLiteral("档案未能安全应用，请等待当前操作结束后重试。");
            }
            m_existingField->setError(QStringLiteral("档案写入失败：%1").arg(m_profileError));
            refreshCandidateView();
            updateNavigation();
            return;
        }

        settings.setProfilePath(QDir::toNativeSeparators(
            text_from_utf8(m_profile.data_space_root)));
        settings.setProfileName(text_from_utf8(m_profile.display_name));
        settings.setProfileOrigin(m_receivedFromPeer ? QStringLiteral("peer")
                                                     : QStringLiteral("existing"));
        settings.setOnboardingCompleted(!m_receivedFromPeer);
        m_profileSaved = true;
        emit profileStored(m_profile);
        emit completed(QDir::toNativeSeparators(text_from_utf8(m_profile.data_space_root)));
        accept();
        return;
    }

    if (m_branch == kGithub) {
        const QString rawPath = m_githubPath->text().trimmed();
        const QString resolved = rawPath.isEmpty() ? default_tavern_install_root() : rawPath;
        const QString path = QDir::toNativeSeparators(canonical_directory(resolved));
        settings.setProfilePath(path);
        settings.setProfileOrigin(QStringLiteral("github"));
        settings.setDownloadSource(m_sourceBox->currentIndex() == 1 ? QStringLiteral("mirror")
                                   : m_sourceBox->currentIndex() == 2 ? QStringLiteral("custom")
                                                                    : QStringLiteral("official"));
        if (m_sourceBox->currentIndex() == 2)
            settings.setGitMirror(m_githubMirror->text().trimmed());
        settings.setOnboardingCompleted(false);
        emit completed(path);
        accept();
        return;
    }

    if (m_branch == kArchive) {
        const QString rawPath = m_archivePath != nullptr ? m_archivePath->text().trimmed() : QString();
        const QString resolved = rawPath.isEmpty() ? default_tavern_install_root() : rawPath;
        const QString path = QDir::toNativeSeparators(canonical_directory(resolved));
        settings.setProfilePath(path);
        settings.setProfileOrigin(QStringLiteral("archive"));
        settings.setOnboardingCompleted(false);
        emit completed(path);
        accept();
        return;
    }

    m_peerPathField->setError(QStringLiteral("请先完成手机目录接收和检测。"));
    m_stack->setCurrentIndex(kStepConfig);
    updateNavigation();
}

}  // namespace stsync::desktop
