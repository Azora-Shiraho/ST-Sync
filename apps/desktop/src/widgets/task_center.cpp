#include "widgets/task_center.hpp"

#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEnterEvent>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "app/theme.hpp"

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

// Result dialog: paths and error text stay selectable and copyable.
void showResult(QWidget* parent, const TaskEntry& entry) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("任务结果 · %1").arg(entry.title));
    dialog.resize(640, 420);

    auto* layout = new QVBoxLayout(&dialog);
    const Theme& theme = Theme::instance();
    layout->setContentsMargins(theme.scaled(theme.tokens().spaceLg), theme.scaled(theme.tokens().spaceLg),
                               theme.scaled(theme.tokens().spaceLg), theme.scaled(theme.tokens().spaceLg));
    layout->setSpacing(theme.scaled(theme.tokens().spaceMd));
    layout->addWidget(new Label(entry.title, TextRole::kSection, &dialog));

    auto* text = new SelectableText(&dialog);
    text->setContent(entry.resultText.isEmpty() ? entry.detail : entry.resultText);
    layout->addWidget(text, 1);

    auto* buttons = new QDialogButtonBox(&dialog);
    QPushButton* copyButton = buttons->addButton(QStringLiteral("复制全部"),
                                                 QDialogButtonBox::ActionRole);
    QObject::connect(copyButton, &QPushButton::clicked, text, [text] {
        text->selectAll();
        text->copy();
    });
    QPushButton* closeButton = buttons->addButton(QStringLiteral("关闭"),
                                                 QDialogButtonBox::RejectRole);
    QObject::connect(closeButton, &QPushButton::clicked, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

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

    m_resultButton = new Button(QStringLiteral("查看结果"), this);
    m_resultButton->setVariant(Button::Variant::kSecondary);
    m_resultButton->setCompact(true);
    m_resultButton->setIcon(Icon::kExternal);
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

    if (QProgressBar* progress = findChild<QProgressBar*>(QStringLiteral("taskProgress"))) {
        if (entry.progress < 0) {
            progress->setRange(0, 0);
        } else {
            progress->setRange(0, 100);
            progress->setValue(std::clamp(entry.progress, 0, 100));
        }
        progress->setVisible(entry.state == TaskState::kRunning);
    }
    const bool finished = entry.state == TaskState::kSucceeded || entry.state == TaskState::kFailed ||
                          entry.state == TaskState::kCancelled || entry.state == TaskState::kRetryNeeded;
    m_resultButton->setVisible(finished);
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
    if (parent != nullptr) parent->installEventFilter(this);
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
    headerLayout->addWidget(m_summary, 1);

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
    m_toggle->setTooltipAndName(QStringLiteral("展开或收起任务区（Ctrl+T）"));
    connect(m_toggle, &QAbstractButton::clicked, this, &TaskCenter::toggleExpanded);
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
    if (active > 0) {
        for (int i = m_entries.size() - 1; i >= 0; --i) {
            const TaskEntry& e = m_entries.at(i);
            if (e.state == TaskState::kRunning || e.state == TaskState::kQueued) {
                if (!e.detail.isEmpty()) {
                    return QStringLiteral("%1 · %2").arg(e.title, e.detail);
                }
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

void TaskCenter::refreshSummary() {
    m_summary->setText(summaryText());
    const bool shouldShow = !m_entries.isEmpty();
    const bool running = activeCount() > 0;
    bool hasFailure = false;
    for (const TaskEntry& e : m_entries) {
        if (e.state == TaskState::kFailed || e.state == TaskState::kRetryNeeded) {
            hasFailure = true;
            break;
        }
    }
    if (auto* ind = static_cast<HeaderIndicatorWidget*>(m_headerIndicator)) {
        ind->setVisual(running, hasFailure, m_spinPhase);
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
    auto* row = new TaskRow(entry, m_list);
    m_listLayout->insertWidget(m_listLayout->count() - 1, row);
    m_rows.append(row);
    m_entries.append(entry);
    connect(row->cancelButton(), &QAbstractButton::clicked, this,
            [this, id = entry.id] { emit cancelRequested(id); });
    connect(row->resultButton(), &QAbstractButton::clicked, this, [this, row] {
        TaskEntry entryForRow;
        for (const TaskEntry& stored : m_entries) {
            if (stored.id == row->id()) {
                entryForRow = stored;
            }
        }
        entryForRow.resultText = row->resultText();
        showResult(this, entryForRow);
    });
    refreshSummary();
}

void TaskCenter::updateTask(const QString& id, TaskState state, int progress, const QString& detail,
                            const QString& resultText) {
    TaskRow* row = rowFor(id);
    for (TaskEntry& stored : m_entries) {
        if (stored.id != id) {
            continue;
        }
        stored.state = state;
        stored.progress = progress;
        if (!detail.isEmpty()) {
            stored.detail = detail;
        }
        if (!resultText.isEmpty()) {
            stored.resultText = resultText;
        }
        if (row != nullptr) {
            row->setEntry(stored);
        }
    }
    refreshSummary();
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
