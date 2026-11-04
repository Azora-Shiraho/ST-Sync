#pragma once

#include <QString>
#include <QWidget>

#include "app/spring.hpp"
#include "sync/diff_model.hpp"
#include "widgets/primitives.hpp"

class QGridLayout;
class QKeyEvent;
class QPaintEvent;
class QResizeEvent;
class QScrollArea;

namespace stsync::desktop {

// File detail region of the sync workspace. It expands out of the content area
// that contains the selected row: the width grows and the body slides in from
// the source row, both driven by one interruptible spring at damping ratio 1.0
// and a response of 0.3-0.4 s, so selecting another row mid-flight just
// redirects the motion that is already on screen.
class SyncDetailPanel : public QWidget {
    Q_OBJECT

public:
    explicit SyncDetailPanel(QWidget* parent = nullptr);

    void setTargetWidth(int width);
    int targetWidth() const { return m_targetWidth; }

    // anchorCenterX is given in the parent's coordinates and comes from the
    // rect of the row that opened the panel.
    void showRecord(const DiffRecord& record, int sourceRow, double anchorCenterX, bool animate);
    void updateRecord(const DiffRecord& record, int sourceRow = -1);
    void closePanel(bool animate = true);
    bool isOpen() const { return m_progressValue > 0.01; }
    double progress() const { return m_progressValue; }
    int sourceRow() const { return m_sourceRow; }
    bool isRecordShown() const { return m_hasRecord; }
    const DiffRecord& record() const { return m_record; }
    // The decision text currently shown in this panel. It comes from the same
    // function the difference table uses, so both always agree.
    QString shownDecisionText() const { return m_decisionText; }

    void refreshFromTheme();

signals:
    void closed();
    void decisionRequested(const QString& path, stsync::core::DecisionChoice choice);

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void applyProgress(double value);
    void updateContent();
    void applyDecision(stsync::core::DecisionChoice choice);

    SpringAnimator m_progress;
    double m_progressValue = 0.0;
    int m_targetWidth = 380;
    double m_slideOffset = 0.0;
    int m_sourceRow = -1;
    bool m_hasRecord = false;
    DiffRecord m_record;
    QString m_decisionText;
    bool m_closing = false;

    // The body scrolls so a short window squeezes no card or label to zero
    // height; the content keeps its own height and the panel scrolls instead.
    QScrollArea* m_scroll = nullptr;
    QWidget* m_body = nullptr;
    Label* m_pathLabel = nullptr;
    Label* m_contentKindLabel = nullptr;
    Label* m_statusLabel = nullptr;
    Label* m_directionLabel = nullptr;
    Label* m_localLabel = nullptr;
    Label* m_remoteLabel = nullptr;
    Label* m_noteLabel = nullptr;
    Label* m_digestLabel = nullptr;
    StatusPill* m_statePill = nullptr;
    Button* m_backButton = nullptr;
    Button* m_closeButton = nullptr;
    Button* m_copyButton = nullptr;
    QGridLayout* m_decisionGrid = nullptr;
};

}  // namespace stsync::desktop
