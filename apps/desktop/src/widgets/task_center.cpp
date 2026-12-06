#include "widgets/task_center.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QDialog>
#include <QEnterEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QScrollArea>
#include <QShowEvent>
#include <QSysInfo>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/theme.hpp"
#include "runtime/user_error.hpp"
#include "widgets/toast_host.hpp"

namespace stsync::desktop {
namespace {

// Progressive resistance past a bound: the further it is pulled, the less it
// follows, which reads as "responsive, but there is nothing more here".
double rubberband(double overshoot, double dimension, double constant = 0.55) {
    return (overshoot * dimension * constant) / (dimension + constant * std::abs(overshoot));
}

struct StateVisual {
    Icon icon;
    StatusPill::Tone tone;
    QString text;
};

StateVisual visualFor(TaskState state) {
    switch (state) {
        case TaskState::kRunning:
            return {Icon::kSync, StatusPill::Tone::kInfo, QStringLiteral("进行中")};
        case TaskState::kSucceeded:
            return {Icon::kCheck, StatusPill::Tone::kSuccess, QStringLiteral("已完成")};
        case TaskState::kFailed:
            return {Icon::kAlert, StatusPill::Tone::kDanger, QStringLiteral("失败")};
        case TaskState::kCancelled:
            return {Icon::kClose, StatusPill::Tone::kNeutral, QStringLiteral("已取消")};
        case TaskState::kRetryNeeded:
            return {Icon::kRefresh, StatusPill::Tone::kWarning, QStringLiteral("待重试")};
        case TaskState::kQueued:
        default:
            return {Icon::kClock, StatusPill::Tone::kNeutral, QStringLiteral("排队中")};
    }
}

QColor toneColor(const ThemeTokens& t, StatusPill::Tone tone) {
    switch (tone) {
        case StatusPill::Tone::kSuccess:
            return t.success;
        case StatusPill::Tone::kWarning:
            return t.warning;
        case StatusPill::Tone::kDanger:
            return t.danger;
        case StatusPill::Tone::kInfo:
            return t.info;
        case StatusPill::Tone::kNeutral:
        default:
            return t.textSecondary;
    }
}

void paintSpinnerRing(QPainter& painter, const QRectF& bounds, double phase,
                      const QColor& accent, const QColor& track) {
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const double penWidth = std::max(2.0, bounds.width() * 0.14);
    const QRectF arcRect = bounds.adjusted(penWidth / 2.0, penWidth / 2.0,
                                           -penWidth / 2.0, -penWidth / 2.0);
    QPen trackPen(track, penWidth);
    trackPen.setCapStyle(Qt::RoundCap);
    painter.setPen(trackPen);
    painter.drawEllipse(arcRect);

    QPen arcPen(accent, penWidth);
    arcPen.setCapStyle(Qt::RoundCap);
    painter.setPen(arcPen);
    const int startAngle16 = static_cast<int>(-phase * 360.0 * 16.0);
    const int spanAngle16 = -110 * 16;
    painter.drawArc(arcRect, startAngle16, spanAngle16);
    painter.restore();
}

class HeaderIndicatorWidget final : public QWidget {
public:
    explicit HeaderIndicatorWidget(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedSize(20, 20);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

    void setVisual(bool running, bool hasFailure, double phase) {
        m_running = running;
        m_hasFailure = hasFailure;
        m_phase = phase;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        const ThemeTokens& t = Theme::instance().tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        if (m_running) {
            const QRectF ring(2.0, 2.0, width() - 4.0, height() - 4.0);
            paintSpinnerRing(painter, ring, m_phase, t.accent, t.border);
            return;
        }
        const Icon icon = m_hasFailure ? Icon::kAlert : Icon::kCheck;
        const QColor color = m_hasFailure ? t.danger : t.success;
        const QPixmap pix = iconPixmap(icon, t.iconMd, color, devicePixelRatioF());
        const double w = pix.width() / pix.devicePixelRatio();
        const double h = pix.height() / pix.devicePixelRatio();
        painter.drawPixmap(QRectF((width() - w) / 2.0, (height() - h) / 2.0, w, h), pix,
                           QRectF(0, 0, pix.width(), pix.height()));
    }

private:
    bool m_running = false;
    bool m_hasFailure = false;
    double m_phase = 0.0;
};

class StepBadgeWidget final : public QWidget {
public:
    StepBadgeWidget(int number, TaskState state, double phase, QWidget* parent = nullptr)
        : QWidget(parent), m_number(number), m_state(state), m_phase(phase) {
        const int sz = Theme::instance().scaled(26.0);
        setFixedSize(sz, sz);
        setToolTip(visualFor(state).text);
    }

    void setPhase(double phase) {
        if (m_state != TaskState::kRunning) {
            return;
        }
        m_phase = phase;
        update();
    }

    bool isRunning() const { return m_state == TaskState::kRunning; }

protected:
    void paintEvent(QPaintEvent*) override {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const QColor bg = m_state == TaskState::kSucceeded     ? t.successSoft
                          : m_state == TaskState::kRunning     ? t.accentSoft
                          : m_state == TaskState::kFailed      ? t.dangerSoft
                          : m_state == TaskState::kRetryNeeded ? t.warningSoft
                                                               : t.surfaceSunken;
        const QColor fg = m_state == TaskState::kSucceeded     ? t.success
                          : m_state == TaskState::kRunning     ? t.accent
                          : m_state == TaskState::kFailed      ? t.danger
                          : m_state == TaskState::kRetryNeeded ? t.warning
                                                               : t.textSecondary;

        const double pad = 1.5;
        const QRectF circle = QRectF(rect()).adjusted(pad, pad, -pad, -pad);
        painter.setPen(Qt::NoPen);
        painter.setBrush(bg);
        painter.drawEllipse(circle);

        if (m_state == TaskState::kRunning) {
            QColor track = t.accent;
            track.setAlphaF(0.18f);
            const double penW = 2.0;
            const QRectF arcRect = circle.adjusted(penW / 2.0, penW / 2.0, -penW / 2.0, -penW / 2.0);
            QPen trackPen(track, penW);
            painter.setPen(trackPen);
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(arcRect);

            QPen arcPen(t.accent, penW);
            arcPen.setCapStyle(Qt::RoundCap);
            painter.setPen(arcPen);
            const int startAngle16 = static_cast<int>(-m_phase * 360.0 * 16.0);
            painter.drawArc(arcRect, startAngle16, -110 * 16);
        }

        QFont font = theme.fontCaption();
        font.setWeight(QFont::DemiBold);
        painter.setFont(font);
        painter.setPen(fg);
        painter.drawText(rect(), Qt::AlignCenter, QString::number(m_number));
    }

private:
    int m_number = 1;
    TaskState m_state = TaskState::kQueued;
    double m_phase = 0.0;
};

// Modern live-updating task detail sheet: shows workflow timeline, active stage,
// and structured fault diagnostics (step, cause, error code) when a failure occurs.
class TaskDetailDialog final : public QDialog {
public:
    TaskDetailDialog(TaskCenter* center, QString taskId, QWidget* parent)
        : QDialog(parent), m_center(center), m_taskId(std::move(taskId)) {
        setWindowTitle(QStringLiteral("任务详情"));
        setAttribute(Qt::WA_DeleteOnClose);
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        resize(qMax(540, theme.scaled(520.0)), qMax(460, theme.scaled(440.0)));
        setStyleSheet(QStringLiteral("QDialog { background: %1; }")
                          .arg(t.window.name(QColor::HexArgb)));

        auto* outer = new QVBoxLayout(this);
        outer->setContentsMargins(theme.scaled(22.0), theme.scaled(20.0),
                                  theme.scaled(22.0), theme.scaled(18.0));
        outer->setSpacing(theme.scaled(t.spaceMd));

        // Flat top summary header (dialog itself is already the surface container)
        auto* titleRow = new QWidget(this);
        auto* titleLayout = new QHBoxLayout(titleRow);
        titleLayout->setContentsMargins(0, 0, 0, 0);
        titleLayout->setSpacing(theme.scaled(t.spaceSm));
        m_title = new Label(QString(), TextRole::kTitle, titleRow);
        titleLayout->addWidget(m_title, 1);
        m_statusPill = new StatusPill(titleRow);
        titleLayout->addWidget(m_statusPill, 0, Qt::AlignVCenter);
        outer->addWidget(titleRow);

        m_currentDetail = new Label(QString(), TextRole::kSecondary, this);
        m_currentDetail->setWordWrap(true);
        outer->addWidget(m_currentDetail);

        m_progress = new QProgressBar(this);
        m_progress->setTextVisible(false);
        m_progress->setFixedHeight(theme.scaled(4.0));
        outer->addWidget(m_progress);

        // Lightweight tinted error banner (shown only on failure, no heavy border)
        m_errorCard = new QWidget(this);
        m_errorCard->setObjectName(QStringLiteral("taskErrorBanner"));
        m_errorCard->setStyleSheet(
            QStringLiteral("#taskErrorBanner { background: %1; border-radius: 10px; }")
                .arg(t.dangerSoft.name(QColor::HexArgb)));
        auto* errLayout = new QVBoxLayout(m_errorCard);
        errLayout->setContentsMargins(theme.scaled(14.0), theme.scaled(10.0),
                                      theme.scaled(14.0), theme.scaled(10.0));
        errLayout->setSpacing(theme.scaled(t.spaceXs));
        auto* errHeader = new QWidget(m_errorCard);
        auto* errHeaderLayout = new QHBoxLayout(errHeader);
        errHeaderLayout->setContentsMargins(0, 0, 0, 0);
        errHeaderLayout->setSpacing(theme.scaled(t.spaceSm));
        m_errorStepLabel = new Label(QString(), TextRole::kDanger, errHeader);
        QFont errFont = theme.fontBody();
        errFont.setWeight(QFont::DemiBold);
        m_errorStepLabel->setFont(errFont);
        errHeaderLayout->addWidget(m_errorStepLabel, 1);
        m_errorCodePill = new StatusPill(errHeader);
        errHeaderLayout->addWidget(m_errorCodePill, 0, Qt::AlignVCenter);
        errLayout->addWidget(errHeader);

        m_errorReasonLabel = new Label(QString(), TextRole::kBody, m_errorCard);
        m_errorReasonLabel->setWordWrap(true);
        m_errorReasonLabel->setSelectable(true);
        errLayout->addWidget(m_errorReasonLabel);
        m_errorCard->hide();
        outer->addWidget(m_errorCard);

        outer->addWidget(new Divider(this));

        // Flat workflow steps timeline (no nested card)
        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; border: none; }"
                                             "QScrollArea > QWidget > QWidget { background: transparent; }"));
        auto* stagesPane = new QWidget(scroll);
        auto* stagesPaneLayout = new QVBoxLayout(stagesPane);
        stagesPaneLayout->setContentsMargins(0, theme.scaled(2.0), 0, 0);
        stagesPaneLayout->setSpacing(theme.scaled(t.spaceSm));
        stagesPaneLayout->addWidget(new SectionHeader(QStringLiteral("执行流程"), QString(), nullptr, stagesPane));
        m_stagesContainer = new QWidget(stagesPane);
        m_stagesLayout = new QVBoxLayout(m_stagesContainer);
        m_stagesLayout->setContentsMargins(0, 0, 0, 0);
        m_stagesLayout->setSpacing(theme.scaled(t.spaceSm));
        stagesPaneLayout->addWidget(m_stagesContainer);
        stagesPaneLayout->addStretch(1);
        scroll->setWidget(stagesPane);
        outer->addWidget(scroll, 1);

        // Footer
        auto* footer = new QWidget(this);
        auto* footerLayout = new QHBoxLayout(footer);
        footerLayout->setContentsMargins(0, 0, 0, 0);
        footerLayout->setSpacing(theme.scaled(t.spaceSm));
        auto* copyBtn = new Button(QStringLiteral("复制诊断信息"), footer);
        copyBtn->setVariant(Button::Variant::kSecondary);
        copyBtn->setIcon(Icon::kCopy);
        connect(copyBtn, &QAbstractButton::clicked, this, [this, copyBtn] {
            QGuiApplication::clipboard()->setText(buildDiagnosticText());
            ToastHost::show(copyBtn, QStringLiteral("已复制诊断信息"), QString(), ToastTone::kSuccess);
        });
        auto* closeBtn = new Button(QStringLiteral("关闭"), footer);
        closeBtn->setVariant(Button::Variant::kPrimary);
        connect(closeBtn, &QAbstractButton::clicked, this, &QDialog::accept);
        footerLayout->addWidget(copyBtn);
        footerLayout->addStretch(1);
        footerLayout->addWidget(closeBtn);
        outer->addWidget(footer);

        m_badgeTimer = new QTimer(this);
        m_badgeTimer->setInterval(16);
        connect(m_badgeTimer, &QTimer::timeout, this, [this] {
            if (Theme::instance().reduceMotion()) {
                m_badgeTimer->stop();
                return;
            }
            m_badgePhase = std::fmod(m_badgePhase + 0.022, 1.0);
            for (StepBadgeWidget* b : m_runningBadges) {
                if (b != nullptr) {
                    b->setPhase(m_badgePhase);
                }
            }
        });

        connect(&Theme::instance(), &Theme::changed, this, [this] { applyTheme(); });
        connect(m_center, &TaskCenter::taskUpdated, this, [this](const QString& updatedId) {
            if (updatedId == m_taskId) {
                refreshFromEntry();
            }
        });
        applyTheme();
        refreshFromEntry();
    }

private:
    void applyTheme() {
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();
        setStyleSheet(QStringLiteral("QDialog { background: %1; }")
                          .arg(t.window.name(QColor::HexArgb)));
        if (m_errorCard != nullptr) {
            m_errorCard->setStyleSheet(
                QStringLiteral("#taskErrorBanner { background: %1; border-radius: 10px; }")
                    .arg(t.dangerSoft.name(QColor::HexArgb)));
        }
        if (m_badgeTimer != nullptr) {
            if (!m_runningBadges.isEmpty() && !theme.reduceMotion()) {
                if (!m_badgeTimer->isActive()) {
                    m_badgeTimer->start();
                }
            } else {
                m_badgeTimer->stop();
            }
        }
        update();
    }
    void refreshFromEntry() {
        const TaskEntry* entry = m_center != nullptr ? m_center->findEntry(m_taskId) : nullptr;
        if (entry == nullptr) {
            return;
        }
        m_snapshot = *entry;
        m_title->setText(entry->title);
        const StateVisual visual = visualFor(entry->state);
        m_statusPill->setStatus(visual.icon, visual.text, visual.tone);
        const bool showPill = entry->state == TaskState::kFailed ||
                              entry->state == TaskState::kRetryNeeded ||
                              entry->state == TaskState::kCancelled ||
                              entry->state == TaskState::kQueued;
        m_statusPill->setVisible(showPill);
        m_currentDetail->setText(entry->detail);
        m_currentDetail->setVisible(!entry->detail.isEmpty());

        const bool running = entry->state == TaskState::kRunning || entry->state == TaskState::kQueued;
        m_progress->setVisible(running);
        if (running) {
            if (entry->progress < 0) {
                m_progress->setRange(0, 0);
            } else {
                m_progress->setRange(0, 100);
                m_progress->setValue(std::clamp(entry->progress, 0, 100));
            }
        }

        // Error card
        const bool isFailed = entry->state == TaskState::kFailed || entry->state == TaskState::kRetryNeeded;
        if (isFailed) {
            const QString rawErr = !entry->resultText.isEmpty() ? entry->resultText : entry->detail;
            const auto classified = classify_user_error(rawErr);
            const QString code = !entry->errorCode.isEmpty() ? entry->errorCode : classified.code;
            QString stepName = entry->errorStep;
            if (stepName.isEmpty()) {
                for (const TaskStageEntry& s : entry->stages) {
                    if (s.state == TaskState::kFailed) {
                        stepName = s.title;
                        break;
                    }
                }
            }
            m_errorStepLabel->setText(stepName.isEmpty()
                                          ? QStringLiteral("执行中断")
                                          : QStringLiteral("出错步骤：%1").arg(stepName));
            m_errorCodePill->setStatus(Icon::kAlert, code, StatusPill::Tone::kDanger);
            const QString reason = !rawErr.isEmpty() ? rawErr : classified.summary;
            m_errorReasonLabel->setText(reason);
            m_errorCard->show();
        } else {
            m_errorCard->hide();
        }

        // Rebuild steps timeline
        m_runningBadges.clear();
        while (QLayoutItem* item = m_stagesLayout->takeAt(0)) {
            if (QWidget* w = item->widget()) w->deleteLater();
            delete item;
        }
        const Theme& theme = Theme::instance();
        const ThemeTokens& t = theme.tokens();

        QVector<TaskStageEntry> displayStages = entry->stages;
        if (displayStages.isEmpty()) {
            TaskStageEntry single;
            single.title = entry->title;
            single.state = entry->state;
            single.detail = entry->detail;
            displayStages.append(single);
        }

        for (int i = 0; i < displayStages.size(); ++i) {
            const TaskStageEntry& st = displayStages.at(i);
            auto* row = new QWidget(m_stagesContainer);
            auto* rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(theme.scaled(6.0), theme.scaled(6.0),
                                          theme.scaled(6.0), theme.scaled(6.0));
            rowLayout->setSpacing(theme.scaled(t.spaceMd));

            auto* badge = new StepBadgeWidget(i + 1, st.state, m_badgePhase, row);
            if (badge->isRunning()) {
                m_runningBadges.append(badge);
            }
            rowLayout->addWidget(badge, 0, Qt::AlignTop);

            auto* textCol = new QVBoxLayout();
            textCol->setContentsMargins(0, 0, 0, 0);
            textCol->setSpacing(theme.scaled(2.0));
            auto* stepTitle = new Label(st.title, TextRole::kBody, row);
            if (st.state == TaskState::kRunning || st.state == TaskState::kFailed) {
                QFont f = theme.fontBody();
                f.setWeight(QFont::DemiBold);
                stepTitle->setFont(f);
            }
            textCol->addWidget(stepTitle);
            if (st.state != TaskState::kSucceeded && !st.detail.isEmpty() && st.detail != st.title) {
                auto* stepDetail = new Label(st.detail, TextRole::kCaption, row);
                stepDetail->setWordWrap(true);
                stepDetail->setSelectable(true);
                textCol->addWidget(stepDetail);
            }
            rowLayout->addLayout(textCol, 1);
            m_stagesLayout->addWidget(row);
        }

        if (m_badgeTimer != nullptr) {
            if (!m_runningBadges.isEmpty() && !theme.reduceMotion()) {
                if (!m_badgeTimer->isActive()) {
                    m_badgeTimer->start();
                }
            } else {
                m_badgeTimer->stop();
            }
        }
    }

    QString buildDiagnosticText() const {
        QStringList lines;
        lines.append(QStringLiteral("=== ST-Sync 任务诊断报告 ==="));
        lines.append(QStringLiteral("导出时间：%1").arg(QDateTime::currentDateTime().toString(Qt::ISODateWithMs)));
        lines.append(QStringLiteral("应用版本：%1").arg(QStringLiteral(STSYNC_DESKTOP_VERSION)));
        lines.append(QStringLiteral("运行环境：%1 / Qt %2 (%3)")
                         .arg(QSysInfo::prettyProductName(), QString::fromLatin1(qVersion()),
                              QSysInfo::currentCpuArchitecture()));
        lines.append(QString());
        lines.append(QStringLiteral("任务标题：%1").arg(m_snapshot.title));
        lines.append(QStringLiteral("任务标识：%1").arg(m_snapshot.id));
        lines.append(QStringLiteral("当前状态：%1（进度 %2%）")
                         .arg(visualFor(m_snapshot.state).text)
                         .arg(m_snapshot.progress < 0 ? QStringLiteral("不定")
                                                      : QString::number(m_snapshot.progress)));
        if (m_snapshot.startedAtMs > 0) {
            const QDateTime startDt = QDateTime::fromMSecsSinceEpoch(m_snapshot.startedAtMs);
            const qint64 endMs = m_snapshot.finishedAtMs > 0 ? m_snapshot.finishedAtMs
                                                             : QDateTime::currentMSecsSinceEpoch();
            const double elapsedSec = std::max(0.0, static_cast<double>(endMs - m_snapshot.startedAtMs) / 1000.0);
            lines.append(QStringLiteral("开始时间：%1（耗时 %2 s）")
                             .arg(startDt.toString(Qt::ISODateWithMs))
                             .arg(elapsedSec, 0, 'f', 2));
        }
        const QString rawErr = !m_snapshot.resultText.isEmpty() ? m_snapshot.resultText : m_snapshot.detail;
        if (m_snapshot.state == TaskState::kFailed || !m_snapshot.errorCode.isEmpty()) {
            const auto classified = classify_user_error(rawErr);
            const QString code = !m_snapshot.errorCode.isEmpty() ? m_snapshot.errorCode : classified.code;
            lines.append(QString());
            lines.append(QStringLiteral("故障代码：%1（分类：%2）").arg(code, classified.rule));
            if (!m_snapshot.errorStep.isEmpty()) {
                lines.append(QStringLiteral("出错步骤：%1").arg(m_snapshot.errorStep));
            }
            if (!rawErr.isEmpty()) {
                lines.append(QStringLiteral("原始错误：%1").arg(rawErr));
            }
        }
        if (!m_snapshot.stages.isEmpty()) {
            lines.append(QString());
            lines.append(QStringLiteral("步骤状态："));
            for (int i = 0; i < m_snapshot.stages.size(); ++i) {
                const auto& s = m_snapshot.stages.at(i);
                const QString ts = s.updatedAtMs > 0
                                       ? QDateTime::fromMSecsSinceEpoch(s.updatedAtMs).toString(QStringLiteral("HH:mm:ss.zzz"))
                                       : QStringLiteral("--:--:--.---");
                lines.append(QStringLiteral("  %1. [%2] [%3] %4 (%5) %6")
                                 .arg(i + 1)
                                 .arg(ts, visualFor(s.state).text, s.title, s.id, s.detail)
                                 .trimmed());
            }
        }
        if (!m_snapshot.eventLog.isEmpty()) {
            lines.append(QString());
            lines.append(QStringLiteral("事件时间线（最近 %1 条）：").arg(m_snapshot.eventLog.size()));
            for (const QString& ev : m_snapshot.eventLog) {
                lines.append(QStringLiteral("  ") + ev);
            }
        }
        return lines.join(QLatin1Char('\n'));
    }

    TaskCenter* m_center = nullptr;
    QString m_taskId;
    TaskEntry m_snapshot;
    Label* m_title = nullptr;
    StatusPill* m_statusPill = nullptr;
    Label* m_currentDetail = nullptr;
    QProgressBar* m_progress = nullptr;
    QWidget* m_errorCard = nullptr;
    Label* m_errorStepLabel = nullptr;
    StatusPill* m_errorCodePill = nullptr;
    Label* m_errorReasonLabel = nullptr;
    QWidget* m_stagesContainer = nullptr;
    QVBoxLayout* m_stagesLayout = nullptr;
    QVector<StepBadgeWidget*> m_runningBadges;
    QTimer* m_badgeTimer = nullptr;
    double m_badgePhase = 0.0;
};

}  // namespace

// ---------------------------------------------------------------------------
// TaskRow
// ---------------------------------------------------------------------------

TaskRow::TaskRow(const TaskEntry& entry, QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_Hover, true);
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(theme.scaled(t.spaceLg + 22.0), theme.scaled(t.spaceSm),
                               theme.scaled(t.spaceLg), theme.scaled(t.spaceSm));
    layout->setSpacing(theme.scaled(t.spaceMd));

    auto* textColumn = new QVBoxLayout();
    textColumn->setContentsMargins(0, 0, 0, 0);
    textColumn->setSpacing(theme.scaled(2.0));
    m_title = new Label(QString(), TextRole::kBody, this);
    m_detail = new Label(QString(), TextRole::kCaption, this);
    m_detail->setSelectable(true);
    textColumn->addWidget(m_title);
    textColumn->addWidget(m_detail);
    layout->addLayout(textColumn, 1);

    auto* progress = new QProgressBar(this);
    progress->setTextVisible(false);
    progress->setFixedWidth(theme.scaled(120.0));
    progress->setFixedHeight(theme.scaled(5.0));
    progress->setObjectName(QStringLiteral("taskProgress"));
    layout->addWidget(progress, 0, Qt::AlignVCenter);

    m_status = new StatusPill(this);
    layout->addWidget(m_status, 0, Qt::AlignVCenter);

    m_resultButton = new Button(QStringLiteral("查看详情"), this);
    m_resultButton->setVariant(Button::Variant::kGhost);
    m_resultButton->setCompact(true);
    layout->addWidget(m_resultButton, 0, Qt::AlignVCenter);

    m_cancelButton = new Button(QString(), this);
    m_cancelButton->setVariant(Button::Variant::kGhost);
    m_cancelButton->setIcon(Icon::kStop);
    m_cancelButton->setIconOnly(true);
    m_cancelButton->setCompact(true);
    m_cancelButton->setTooltipAndName(QStringLiteral("取消任务"));
    layout->addWidget(m_cancelButton, 0, Qt::AlignVCenter);

    setEntry(entry);

    connect(&Theme::instance(), &Theme::changed, this, [this] { update(); });
}

void TaskRow::setEntry(const TaskEntry& entry) {
    m_id = entry.id;
    m_state = entry.state;
    m_progress = entry.progress;
    m_resultText = entry.resultText;
    m_title->setText(entry.title);
    m_detail->setText(entry.detail);
    m_detail->setToolTip(entry.detail);
    const StateVisual visual = visualFor(entry.state);
    m_status->setStatus(visual.icon, visual.text, visual.tone);
    // Running is already communicated by the live spinner + animated progress bar;
    // Succeeded is communicated quietly by the green check icon. Only surface the
    // pill for states that need explicit text attention (failed, retry needed, cancelled, queued).
    const bool showPill = entry.state == TaskState::kFailed ||
                          entry.state == TaskState::kRetryNeeded ||
                          entry.state == TaskState::kCancelled ||
                          entry.state == TaskState::kQueued;
    m_status->setVisible(showPill);

    if (QProgressBar* progress = findChild<QProgressBar*>(QStringLiteral("taskProgress"))) {
        if (entry.progress < 0) {
            progress->setRange(0, 0);
        } else {
            progress->setRange(0, 100);
            progress->setValue(std::clamp(entry.progress, 0, 100));
        }
        progress->setVisible(entry.state == TaskState::kRunning);
    }
    m_resultButton->setVisible(true);
    m_cancelButton->setVisible(entry.state == TaskState::kQueued || entry.state == TaskState::kRunning);
    update();
}

void TaskRow::setSpinPhase(double phase) {
    m_spinPhase = phase;
    if (m_state == TaskState::kRunning) {
        update();
    }
}

void TaskRow::paintEvent(QPaintEvent*) {
    const ThemeTokens& t = Theme::instance().tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (m_hovered) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(t.hover);
        painter.drawRoundedRect(QRectF(rect()).adjusted(4.0, 1.0, -4.0, -1.0), t.radiusControl,
                                t.radiusControl);
    }
    const double x = Theme::instance().scaled(t.spaceLg) - 2.0;
    if (m_state == TaskState::kRunning) {
        const double d = static_cast<double>(t.iconMd);
        const QRectF ring(x, height() / 2.0 - d / 2.0, d, d);
        paintSpinnerRing(painter, ring, m_spinPhase, t.accent, t.border);
        return;
    }
    const StateVisual visual = visualFor(m_state);
    const QColor color = toneColor(t, visual.tone);
    const int size = t.iconMd;
    const QPixmap pixmap = iconPixmap(visual.icon, size, color, devicePixelRatioF());
    const double drawW = pixmap.width() / pixmap.devicePixelRatio();
    const double drawH = pixmap.height() / pixmap.devicePixelRatio();
    const double y = height() / 2.0 - drawH / 2.0;
    painter.drawPixmap(QRectF(x, y, drawW, drawH), pixmap, QRectF(0, 0, pixmap.width(), pixmap.height()));
}

void TaskRow::enterEvent(QEnterEvent* event) {
    m_hovered = true;
    update();
    QWidget::enterEvent(event);
}

void TaskRow::leaveEvent(QEvent* event) {
    m_hovered = false;
    update();
    QWidget::leaveEvent(event);
}

// ---------------------------------------------------------------------------
// TaskCenter
// ---------------------------------------------------------------------------

TaskCenter::TaskCenter(QWidget* parent) : QWidget(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_header = new QWidget(this);
    m_header->setFixedHeight(theme.scaled(t.taskCollapsedHeight));
    m_header->setCursor(Qt::SizeVerCursor);
    m_header->setToolTip(QStringLiteral("点击标题或“展开/收起”按钮切换任务区；拖动调整高度"));
    auto* headerLayout = new QHBoxLayout(m_header);
    headerLayout->setContentsMargins(theme.scaled(t.contentMargin), 0, theme.scaled(t.contentMargin), 0);
    headerLayout->setSpacing(theme.scaled(t.spaceSm));
    m_headerIndicator = new HeaderIndicatorWidget(m_header);
    headerLayout->addWidget(m_headerIndicator, 0, Qt::AlignVCenter);
    m_summary = new Label(QString(), TextRole::kBody, m_header);
    m_summary->setObjectName(QStringLiteral("taskCenterSummary"));
    headerLayout->addWidget(m_summary, 0, Qt::AlignVCenter);
    m_summaryDetail = new Label(QString(), TextRole::kSecondary, m_header);
    headerLayout->addWidget(m_summaryDetail, 1, Qt::AlignVCenter);

    m_spinTimer = new QTimer(this);
    m_spinTimer->setInterval(16);
    connect(m_spinTimer, &QTimer::timeout, this, [this] {
        m_spinPhase = std::fmod(m_spinPhase + 0.022, 1.0);
        if (auto* ind = static_cast<HeaderIndicatorWidget*>(m_headerIndicator)) {
            ind->setVisual(true, false, m_spinPhase);
        }
        for (TaskRow* row : m_rows) {
            if (row->state() == TaskState::kRunning) {
                row->setSpinPhase(m_spinPhase);
            }
        }
        update(0, 0, width(), 5);
    });
    // One explicit text button is the collapse/expand affordance; an unlabeled
    // chevron alone is not a sufficient control at any text scale.
    m_toggle = new Button(QStringLiteral("展开"), m_header);
    m_toggle->setObjectName(QStringLiteral("taskCenterToggle"));
    m_toggle->setVariant(Button::Variant::kGhost);
    m_toggle->setCompact(true);
    m_toggle->setIcon(Icon::kChevronUp);
    m_toggle->setFocusPolicy(Qt::NoFocus);
    m_toggle->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_toggle->setTooltipAndName(QStringLiteral("展开或收起任务区（Ctrl+T）"));
    connect(m_toggle, &QAbstractButton::clicked, this, &TaskCenter::toggleExpanded);
    headerLayout->addStretch(1);
    headerLayout->addWidget(m_toggle, 0, Qt::AlignVCenter);
    layout->addWidget(m_header);

    m_scroll = new QScrollArea(this);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_list = new QWidget(m_scroll);
    m_listLayout = new QVBoxLayout(m_list);
    m_listLayout->setContentsMargins(theme.scaled(t.spaceMd), 0, theme.scaled(t.spaceMd),
                                     theme.scaled(t.spaceMd));
    m_listLayout->setSpacing(theme.scaled(t.spaceXs));
    m_listLayout->addStretch(1);
    m_scroll->setWidget(m_list);
    layout->addWidget(m_scroll, 1);

    m_header->installEventFilter(this);
    m_header->setMouseTracking(true);
    if (parent != nullptr) {
        parent->installEventFilter(this);
    }

    m_height.setResponse(t.motionDetail);
    m_height.setDampingRatio(t.dampingDefault);
    connect(&m_height, &SpringAnimator::valueChanged, this, &TaskCenter::applyAnimatedHeight);
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        const Theme& current = Theme::instance();
        m_height.setImmediate(current.reduceMotion());
        m_heightValue = m_expanded ? expandedHeight() : collapsedHeight();
        applyAnimatedHeight(m_heightValue);
        updateBounds();
        refreshSummary();
    });

    m_heightValue = collapsedHeight();
    applyAnimatedHeight(m_heightValue);
    refreshSummary();
}

int TaskCenter::collapsedHeight() const {
    return Theme::instance().scaled(Theme::instance().tokens().taskCollapsedHeight);
}

int TaskCenter::expandedHeight() const {
    const Theme& theme = Theme::instance();
    const int preferred = theme.scaled(theme.tokens().taskExpandedHeight);
    QWidget* host = parentWidget();
    const int available = host != nullptr ? host->height() : preferred;
    // Never more than one third of the content column, and never more than the
    // few rows actually present: one finished task must not reserve a full sheet.
    const int ceiling = qMax(collapsedHeight() + 1, available / 3);
    int content = preferred;
    if (m_list != nullptr && m_list->layout() != nullptr) {
        const int listHeight = m_list->sizeHint().height();
        if (listHeight > 0) {
            content = qMin(content, collapsedHeight() + listHeight +
                                        theme.scaled(theme.tokens().spaceSm));
        }
    }
    return std::clamp(content, collapsedHeight() + 1, ceiling);
}

void TaskCenter::updateBounds() {
    if (m_height.isAnimating()) {
        return;
    }
    const int target = m_expanded ? expandedHeight() : collapsedHeight();
    m_height.jumpTo(target);
    m_heightValue = target;
    applyAnimatedHeight(target);
}

void TaskCenter::applyAnimatedHeight(double value) {
    m_heightValue = value;
    // The collapsed bar is the floor: it must keep the height its own captions
    // need, otherwise the header is clipped and the texts are cut in half.
    const int applied = qMax(collapsedHeight(), qMax(1, qRound(value)));
    QWidget* p = parentWidget();
    const bool overlayMode =
        p != nullptr && (p->layout() == nullptr || p->layout()->indexOf(this) < 0);
    if (overlayMode) {
        const QRect targetRect(0, qMax(0, p->height() - applied), p->width(), applied);
        if (geometry() != targetRect) {
            setGeometry(targetRect);
        }
        raise();
    } else if (height() != applied) {
        setFixedHeight(applied);
    }
    // The header follows the bar exactly, and the list only appears when there
    // is room for it.
    if (m_header != nullptr) {
        const int headerHeight = qMin(Theme::instance().scaled(
            Theme::instance().tokens().taskCollapsedHeight), applied);
        if (m_header->minimumHeight() != headerHeight || m_header->maximumHeight() != headerHeight)
            m_header->setFixedHeight(headerHeight);
    }
    if (m_scroll != nullptr) {
        const bool visible = m_expanded && applied > collapsedHeight() + 1;
        if (m_scroll->isHidden() == visible) m_scroll->setVisible(visible);
    }
}

void TaskCenter::setExpanded(bool expanded, bool animate) {
    m_expanded = expanded;
    if (m_toggle != nullptr) {
        m_toggle->setText(m_expanded ? QStringLiteral("收起") : QStringLiteral("展开"));
        m_toggle->setIcon(m_expanded ? Icon::kChevronDown : Icon::kChevronUp);
    }
    const int target = expanded ? expandedHeight() : collapsedHeight();
    const Theme& theme = Theme::instance();
    if (!animate || theme.reduceMotion()) {
        m_height.jumpTo(target);
    } else {
        m_height.setDampingRatio(theme.tokens().dampingDefault);
        m_height.animateTo(target);
    }
    m_scroll->setVisible(true);
    refreshSummary();
    emit expandedChanged(m_expanded);
}

void TaskCenter::toggleExpanded() {
    setExpanded(!m_expanded, true);
}

QString TaskCenter::summaryText() const {
    const int active = activeCount();
    if (m_entries.isEmpty()) {
        return QStringLiteral("暂无任务");
    }
    if (m_expanded) {
        return active > 0 ? QStringLiteral("正在进行（%1）").arg(active)
                          : QStringLiteral("任务记录（%1）").arg(m_entries.size());
    }
    if (active > 0) {
        for (int i = m_entries.size() - 1; i >= 0; --i) {
            const TaskEntry& e = m_entries.at(i);
            if (e.state == TaskState::kRunning || e.state == TaskState::kQueued) {
                return e.title;
            }
        }
        return QStringLiteral("%1 个任务进行中").arg(active);
    }
    return QStringLiteral("%1 个任务已完成").arg(m_entries.size());
}

int TaskCenter::activeCount() const {
    int active = 0;
    for (const TaskEntry& entry : m_entries) {
        if (entry.state == TaskState::kQueued || entry.state == TaskState::kRunning) {
            ++active;
        }
    }
    return active;
}

const TaskEntry* TaskCenter::findEntry(const QString& id) const {
    for (const TaskEntry& entry : m_entries) {
        if (entry.id == id) {
            return &entry;
        }
    }
    return nullptr;
}

void TaskCenter::refreshSummary() {
    m_summary->setText(summaryText());
    const bool shouldShow = !m_entries.isEmpty();
    const bool running = activeCount() > 0;
    QString secondaryText;
    if (!m_expanded && running) {
        for (int i = m_entries.size() - 1; i >= 0; --i) {
            const TaskEntry& e = m_entries.at(i);
            if (e.state == TaskState::kRunning || e.state == TaskState::kQueued) {
                secondaryText = e.detail;
                break;
            }
        }
    }
    if (m_summaryDetail != nullptr) {
        m_summaryDetail->setText(secondaryText);
        m_summaryDetail->setVisible(!secondaryText.isEmpty());
    }
    bool hasFailure = false;
    for (const TaskEntry& e : m_entries) {
        if (e.state == TaskState::kFailed || e.state == TaskState::kRetryNeeded) {
            hasFailure = true;
            break;
        }
    }
    // Hide the duplicate spinner in the header when expanded, since each running
    // TaskRow already shows its own spinner right below.
    if (m_headerIndicator != nullptr) {
        m_headerIndicator->setVisible(!m_expanded);
        if (auto* ind = static_cast<HeaderIndicatorWidget*>(m_headerIndicator)) {
            ind->setVisual(running, hasFailure, m_spinPhase);
        }
    }
    if (m_spinTimer != nullptr) {
        if (running && shouldShow && !Theme::instance().reduceMotion()) {
            if (!m_spinTimer->isActive()) m_spinTimer->start();
        } else {
            m_spinTimer->stop();
        }
    }
    setVisible(shouldShow);
    if (shouldShow) {
        const double target = m_expanded ? expandedHeight() : collapsedHeight();
        if (!m_dragging && !m_height.isAnimating() && std::abs(m_heightValue - target) > 1.0) {
            m_heightValue = target;
        }
        applyAnimatedHeight(m_heightValue);
    }
    update();
}

TaskRow* TaskCenter::rowFor(const QString& id) const {
    for (TaskRow* row : m_rows) {
        if (row->id() == id) {
            return row;
        }
    }
    return nullptr;
}

void TaskCenter::addTask(const TaskEntry& entry) {
    if (TaskRow* existing = rowFor(entry.id)) {
        existing->setEntry(entry);
        for (TaskEntry& stored : m_entries) {
            if (stored.id == entry.id) {
                stored = entry;
            }
        }
        refreshSummary();
        return;
    }
    TaskEntry storedEntry = entry;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (storedEntry.startedAtMs == 0) storedEntry.startedAtMs = nowMs;
    storedEntry.eventLog.append(
        QStringLiteral("[%1] 创建任务：%2 (%3)")
            .arg(QDateTime::fromMSecsSinceEpoch(nowMs).toString(QStringLiteral("HH:mm:ss.zzz")),
                 storedEntry.title, storedEntry.detail));
    auto* row = new TaskRow(storedEntry, m_list);
    m_listLayout->insertWidget(m_listLayout->count() - 1, row);
    m_rows.append(row);
    m_entries.append(storedEntry);
    connect(row->cancelButton(), &QAbstractButton::clicked, this,
            [this, id = entry.id] { emit cancelRequested(id); });
    connect(row->resultButton(), &QAbstractButton::clicked, this, [this, id = entry.id] {
        auto* dialog = new TaskDetailDialog(this, id, window());
        dialog->show();
    });
    refreshSummary();
    emit taskUpdated(entry.id);
}

void TaskCenter::updateTask(const QString& id, TaskState state, int progress, const QString& detail,
                            const QString& resultText) {
    TaskRow* row = rowFor(id);
    for (TaskEntry& stored : m_entries) {
        if (stored.id != id) {
            continue;
        }
        const bool stateChanged = stored.state != state;
        const bool detailChanged = !detail.isEmpty() && stored.detail != detail;
        stored.state = state;
        stored.progress = progress;
        if (!detail.isEmpty()) {
            stored.detail = detail;
        }
        if (!resultText.isEmpty()) {
            stored.resultText = resultText;
        }
        const bool terminal = state == TaskState::kSucceeded || state == TaskState::kFailed ||
                              state == TaskState::kCancelled || state == TaskState::kRetryNeeded;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (terminal && stored.finishedAtMs == 0) {
            stored.finishedAtMs = nowMs;
        }
        if (stateChanged || detailChanged) {
            const QString line = QStringLiteral("[%1] 状态=%2 进度=%3 %4")
                                     .arg(QDateTime::fromMSecsSinceEpoch(nowMs).toString(QStringLiteral("HH:mm:ss.zzz")),
                                          visualFor(state).text)
                                     .arg(progress)
                                     .arg(!resultText.isEmpty() ? resultText : stored.detail);
            if (stored.eventLog.isEmpty() || stored.eventLog.last() != line) {
                stored.eventLog.append(line);
                if (stored.eventLog.size() > 160) stored.eventLog.removeFirst();
            }
        }
        if (row != nullptr) {
            row->setEntry(stored);
        }
    }
    refreshSummary();
    emit taskUpdated(id);
}

void TaskCenter::setTaskStages(const QString& id, const QVector<TaskStageEntry>& stages) {
    for (TaskEntry& stored : m_entries) {
        if (stored.id == id) {
            stored.stages = stages;
            break;
        }
    }
    emit taskUpdated(id);
}

void TaskCenter::updateTaskStage(const QString& id, const QString& stageId, const QString& stageTitle,
                                 TaskState state, const QString& detail) {
    for (TaskEntry& stored : m_entries) {
        if (stored.id != id) continue;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        bool found = false;
        for (TaskStageEntry& s : stored.stages) {
            if (s.id == stageId) {
                if (!stageTitle.isEmpty()) s.title = stageTitle;
                if (s.state != state || (!detail.isEmpty() && s.detail != detail)) {
                    s.updatedAtMs = nowMs;
                }
                s.state = state;
                if (!detail.isEmpty()) s.detail = detail;
                found = true;
                break;
            }
        }
        if (!found) {
            TaskStageEntry added;
            added.id = stageId;
            added.title = stageTitle.isEmpty() ? stageId : stageTitle;
            added.state = state;
            added.detail = detail;
            added.updatedAtMs = nowMs;
            stored.stages.append(added);
        }
        if (state == TaskState::kFailed) {
            stored.errorStep = stageTitle.isEmpty() ? stageId : stageTitle;
        }
        break;
    }
    emit taskUpdated(id);
}

void TaskCenter::setTaskError(const QString& id, const QString& step, const QString& code,
                              const QString& detail) {
    for (TaskEntry& stored : m_entries) {
        if (stored.id != id) continue;
        if (!step.isEmpty()) stored.errorStep = step;
        if (!code.isEmpty()) stored.errorCode = code;
        if (!detail.isEmpty()) stored.resultText = detail;
        break;
    }
    emit taskUpdated(id);
}

void TaskCenter::clearFinished() {
    QVector<TaskEntry> kept;
    for (int i = m_rows.size() - 1; i >= 0; --i) {
        TaskRow* row = m_rows[i];
        const bool finished = row->state() != TaskState::kQueued && row->state() != TaskState::kRunning;
        if (finished) {
            m_listLayout->removeWidget(row);
            row->deleteLater();
            m_rows.removeAt(i);
        }
    }
    for (const TaskEntry& entry : m_entries) {
        if (entry.state == TaskState::kQueued || entry.state == TaskState::kRunning) {
            kept.append(entry);
        }
    }
    m_entries = kept;
    refreshSummary();
}

void TaskCenter::clearAll() {
    for (TaskRow* row : m_rows) {
        m_listLayout->removeWidget(row);
        row->deleteLater();
    }
    m_rows.clear();
    m_entries.clear();
    refreshSummary();
}

void TaskCenter::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);
    painter.fillRect(rect(), withAlpha(t.surface, t.materialAlpha));
    painter.fillRect(QRect(0, 0, width(), qMax(1, t.hairline)), t.border);

    if (activeCount() > 0 && width() > 0) {
        int activeProgress = -1;
        for (int i = m_entries.size() - 1; i >= 0; --i) {
            if (m_entries[i].state == TaskState::kRunning) {
                activeProgress = m_entries[i].progress;
                break;
            }
        }
        const int barHeight = 3;
        if (activeProgress > 0 && activeProgress <= 100) {
            const int barWidth = (width() * activeProgress) / 100;
            painter.fillRect(QRect(0, 0, barWidth, barHeight), t.accent);
        } else {
            const double barW = std::max(48.0, width() * 0.28);
            const double travel = width() + barW;
            const double left = m_spinPhase * travel - barW;
            painter.fillRect(QRectF(left, 0.0, barW, barHeight), t.accent);
        }
    }
}

bool TaskCenter::eventFilter(QObject* watched, QEvent* event) {
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        applyAnimatedHeight(m_heightValue);
        QTimer::singleShot(0, this, [this] { updateBounds(); });
    }
    if (watched != m_header) {
        return QWidget::eventFilter(watched, event);
    }
    switch (event->type()) {
        case QEvent::MouseButtonPress: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (mouse->button() != Qt::LeftButton) {
                break;
            }
            m_dragging = true;
            m_dragMoved = false;
            m_dragStartHeight = m_heightValue;
            m_dragStartY = mouse->globalPosition().y();
            m_dragVelocity.reset();
            m_lastDragNs = 0;
            m_height.stop();
            return true;
        }
        case QEvent::MouseMove: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (!m_dragging) {
                break;
            }
            const double dy = m_dragStartY - mouse->globalPosition().y();
            // A small threshold keeps a click from being read as a drag.
            if (std::abs(dy) > Theme::instance().scaled(10.0)) {
                m_dragMoved = true;
            }
            if (!m_dragMoved) {
                return true;
            }
            const double wanted = m_dragStartHeight + dy;
            const double min = collapsedHeight();
            const double max = expandedHeight();
            double applied = wanted;
            if (wanted < min) {
                applied = min - rubberband(min - wanted, qMax(1.0, min));
            } else if (wanted > max) {
                applied = max + rubberband(wanted - max, qMax(1.0, max));
            }
            // One-to-one tracking with the pointer, continuously.
            applyAnimatedHeight(applied);
            const qint64 now = QDateTime::currentMSecsSinceEpoch() * 1'000'000;
            m_dragVelocity.addSample(applied, now);
            m_lastDragNs = now;
            return true;
        }
        case QEvent::MouseButtonRelease: {
            if (!m_dragging) {
                break;
            }
            m_dragging = false;
            if (!m_dragMoved) {
                // Plain click on the header toggles, with no drag involved.
                toggleExpanded();
                return true;
            }
            const double velocity = -m_dragVelocity.velocity();  // height grows upward
            const double projected = m_heightValue + projectMomentum(velocity);
            const double min = collapsedHeight();
            const double max = expandedHeight();
            const bool grow = projected > (min + max) / 2.0;
            m_expanded = grow;
            if (m_toggle != nullptr) {
                m_toggle->setText(m_expanded ? QStringLiteral("收起") : QStringLiteral("展开"));
                m_toggle->setIcon(m_expanded ? Icon::kChevronDown : Icon::kChevronUp);
            }
            const double target = grow ? max : min;
            const Theme& theme = Theme::instance();
            m_height.setImmediate(theme.reduceMotion());
            if (!theme.reduceMotion()) {
                // The gesture carried momentum, so this release may overshoot
                // slightly; a plain toggle stays critically damped.
                m_height.setDampingRatio(theme.tokens().dampingMomentum);
                m_height.jumpTo(m_heightValue);
                m_height.animateTo(target, velocity);
            } else {
                m_height.jumpTo(target);
            }
            refreshSummary();
            emit expandedChanged(m_expanded);
            return true;
        }
        default:
            break;
    }
    return QWidget::eventFilter(watched, event);
}

void TaskCenter::mousePressEvent(QMouseEvent* event) {
    QWidget::mousePressEvent(event);
}

void TaskCenter::mouseMoveEvent(QMouseEvent* event) {
    QWidget::mouseMoveEvent(event);
}

void TaskCenter::mouseReleaseEvent(QMouseEvent* event) {
    QWidget::mouseReleaseEvent(event);
}

}  // namespace stsync::desktop
