#pragma once

#include <QString>
#include <QVector>
#include <QWidget>

#include "app/spring.hpp"
#include "widgets/primitives.hpp"

class QLabel;
class QScrollArea;
class QTimer;
class QVBoxLayout;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;

namespace stsync::desktop {

enum class TaskState { kQueued, kRunning, kSucceeded, kFailed, kCancelled, kRetryNeeded };

struct TaskStageEntry {
    QString id;
    QString title;
    TaskState state = TaskState::kQueued;
    QString detail;
    qint64 updatedAtMs = 0;
};

struct TaskEntry {
    QString id;
    QString title;
    QString detail;      // current stage or path, always selectable
    QString resultText;  // full result or error text offered for copying
    TaskState state = TaskState::kQueued;
    int progress = 0;    // 0-100, or -1 for an indeterminate stage
    QVector<TaskStageEntry> stages;
    QString errorStep;
    QString errorCode;
    qint64 startedAtMs = 0;
    qint64 finishedAtMs = 0;
    QStringList eventLog;
};

// One row of the task area: status text, icon, progress and a result entry.
class TaskRow : public QWidget {
    Q_OBJECT

public:
    TaskRow(const TaskEntry& entry, QWidget* parent = nullptr);
    void setEntry(const TaskEntry& entry);
    void setSpinPhase(double phase);
    QString id() const { return m_id; }
    TaskState state() const { return m_state; }
    Button* resultButton() const { return m_resultButton; }
    Button* cancelButton() const { return m_cancelButton; }
    QString resultText() const { return m_resultText; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    QString m_id;
    TaskState m_state = TaskState::kQueued;
    int m_progress = 0;
    QString m_resultText;
    Label* m_title = nullptr;
    Label* m_detail = nullptr;
    StatusPill* m_status = nullptr;
    Button* m_resultButton = nullptr;
    Button* m_cancelButton = nullptr;
    bool m_hovered = false;
    double m_spinPhase = 0.0;
};

// Expandable bottom task area. The header is a direct-manipulation drag handle:
// the height follows the pointer one to one with rubber-banding at the bounds,
// and the release projects the flick and hands the velocity to the spring, so a
// collapsed or expanded state can be reversed mid-flight.
class TaskCenter : public QWidget {
    Q_OBJECT

public:
    explicit TaskCenter(QWidget* parent = nullptr);

    void addTask(const TaskEntry& entry);
    void updateTask(const QString& id, TaskState state, int progress,
                    const QString& detail = QString(), const QString& resultText = QString());
    void setTaskStages(const QString& id, const QVector<TaskStageEntry>& stages);
    void updateTaskStage(const QString& id, const QString& stageId, const QString& stageTitle,
                         TaskState state, const QString& detail = QString());
    void setTaskError(const QString& id, const QString& step, const QString& code,
                      const QString& detail = QString());
    const TaskEntry* findEntry(const QString& id) const;
    void clearFinished();
    void clearAll();
    int taskCount() const { return m_entries.size(); }
    int activeCount() const;
    QString summaryText() const;

    bool isExpanded() const { return m_expanded; }
    void setExpanded(bool expanded, bool animate = true);
    void toggleExpanded();
    // Bounds are recomputed from the parent height so the panel never covers
    // the whole window.
    void updateBounds();

signals:
    void expandedChanged(bool expanded);
    void cancelRequested(const QString& id);
    void taskUpdated(const QString& id);

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    int collapsedHeight() const;
    int expandedHeight() const;
    void applyAnimatedHeight(double value);
    void refreshSummary();
    TaskRow* rowFor(const QString& id) const;

    QVector<TaskEntry> m_entries;
    QVector<TaskRow*> m_rows;

    QWidget* m_header = nullptr;
    QWidget* m_headerIndicator = nullptr;
    Label* m_summary = nullptr;
    Label* m_summaryDetail = nullptr;
    Button* m_toggle = nullptr;
    QScrollArea* m_scroll = nullptr;
    QWidget* m_list = nullptr;
    QVBoxLayout* m_listLayout = nullptr;
    QTimer* m_spinTimer = nullptr;
    double m_spinPhase = 0.0;

    SpringAnimator m_height;
    double m_heightValue = 0.0;
    bool m_expanded = false;

    bool m_dragging = false;
    bool m_dragMoved = false;
    double m_dragStartHeight = 0.0;
    double m_dragStartY = 0.0;
    VelocityTracker m_dragVelocity;
    qint64 m_lastDragNs = 0;
};

}  // namespace stsync::desktop