#include "sync/sync_detail_panel.hpp"

#include <QClipboard>
#include <QFrame>
#include <QGridLayout>
#include <QScrollArea>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QStringList>
#include <QVBoxLayout>

#include <algorithm>

#include "app/theme.hpp"

using stsync::core::DecisionChoice;

namespace stsync::desktop {
namespace {

struct DecisionSpec {
    DecisionChoice choice;
    QString label;
};

const QVector<DecisionSpec>& decisionSpecs() {
    static const QVector<DecisionSpec> specs{
        {DecisionChoice::kKeepLocal, QStringLiteral("保留本机")},
        {DecisionChoice::kKeepRemote, QStringLiteral("保留另一端")},
        {DecisionChoice::kKeepBothRenamed, QStringLiteral("两者保留")},
        {DecisionChoice::kSkip, QStringLiteral("暂缓此项")},
    };
    return specs;
}

// A full SHA-256 has no break opportunity, so the panel would clip it: the
// prefix gets its own line and the hash is split into two readable lines. The
// full value stays in the label, so it can still be selected and copied.
QString wrapDigest(const QString& digest) {
    const QString prefix = QStringLiteral("sha256:");
    if (!digest.startsWith(prefix)) {
        return digest;
    }
    const QString hex = digest.mid(prefix.size());
    const int half = (hex.size() + 1) / 2;
    return prefix + QLatin1Char('\n') + hex.left(half) + QLatin1Char('\n') + hex.mid(half);
}

}  // namespace

SyncDetailPanel::SyncDetailPanel(QWidget* parent) : QWidget(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    setFocusPolicy(Qt::StrongFocus);
    setFixedWidth(0);
    hide();

    m_progress.setResponse(t.motionDetail);
    m_progress.setDampingRatio(t.dampingDefault);
    connect(&m_progress, &SpringAnimator::valueChanged, this, &SyncDetailPanel::applyProgress);
    connect(&m_progress, &SpringAnimator::finished, this, [this] {
        if (m_closing) {
            m_closing = false;
            hide();
            emit closed();
        }
    });

    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName(QStringLiteral("detailScroll"));
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_scroll->setVisible(false);
    m_body = new QWidget();
    auto* layout = new QVBoxLayout(m_body);
    layout->setContentsMargins(theme.scaled(t.spaceLg), theme.scaled(t.spaceLg),
                               theme.scaled(t.spaceLg), theme.scaled(t.spaceLg));
    layout->setSpacing(theme.scaled(t.spaceMd));

    auto* headerRow = new QHBoxLayout();
    headerRow->setContentsMargins(0, 0, 0, 0);
    headerRow->setSpacing(theme.scaled(t.spaceSm));
    // The detail replaces the list in a narrow window; this text entry is the
    // way back, instead of relying on the small close glyph alone.
    m_backButton = new Button(QStringLiteral("‹ 返回列表"), m_body);
    m_backButton->setObjectName(QStringLiteral("syncDetailBack"));
    m_backButton->setVariant(Button::Variant::kGhost);
    m_backButton->setCompact(true);
    m_backButton->setTooltipAndName(QStringLiteral("返回到差异列表（Esc）"));
    connect(m_backButton, &QAbstractButton::clicked, this, [this] { closePanel(true); });
    headerRow->addWidget(m_backButton, 0, Qt::AlignVCenter);
    headerRow->addWidget(new Label(QStringLiteral("资料详情"), TextRole::kSection, m_body));
    headerRow->addStretch(1);
    m_closeButton = new Button(QString(), m_body);
    m_closeButton->setVariant(Button::Variant::kGhost);
    m_closeButton->setIcon(Icon::kClose);
    m_closeButton->setIconOnly(true);
    m_closeButton->setCompact(true);
    m_closeButton->setTooltipAndName(QStringLiteral("收起详情（Esc）"));
    connect(m_closeButton, &QAbstractButton::clicked, this, [this] { closePanel(true); });
    headerRow->addWidget(m_closeButton);
    layout->addLayout(headerRow);

    auto* pathRow = new QHBoxLayout();
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(theme.scaled(t.spaceSm));
    m_pathLabel = new Label(QString(), TextRole::kPath, m_body);
    m_pathLabel->setWordWrap(true);
    m_pathLabel->setSelectable(true);
    pathRow->addWidget(m_pathLabel, 1);
    m_copyButton = new Button(QString(), m_body);
    m_copyButton->setVariant(Button::Variant::kGhost);
    m_copyButton->setIcon(Icon::kCopy);
    m_copyButton->setIconOnly(true);
    m_copyButton->setCompact(true);
    m_copyButton->setTooltipAndName(QStringLiteral("复制路径"));
    connect(m_copyButton, &QAbstractButton::clicked, this, [this] {
        QGuiApplication::clipboard()->setText(m_record.path);
    });
    pathRow->addWidget(m_copyButton, 0, Qt::AlignTop);
    layout->addLayout(pathRow);
    m_contentKindLabel = new Label(QString(), TextRole::kCaption, m_body);
    layout->addWidget(m_contentKindLabel);
    layout->addWidget(new Divider(m_body));

    m_statePill = new StatusPill(m_body);
    auto* stateRow = new QHBoxLayout();
    stateRow->setContentsMargins(0, 0, 0, 0);
    stateRow->setSpacing(theme.scaled(t.spaceSm));
    stateRow->addWidget(new Label(QStringLiteral("状态"), TextRole::kCaption, m_body));
    stateRow->addWidget(m_statePill);
    stateRow->addStretch(1);
    layout->addLayout(stateRow);

    m_statusLabel = new Label(QString(), TextRole::kBody, m_body);
    layout->addWidget(m_statusLabel);
    m_directionLabel = new Label(QString(), TextRole::kSecondary, m_body);
    layout->addWidget(m_directionLabel);

    auto* endsCard = new Card(m_body);
    endsCard->setPadded(true);
    m_localLabel = new Label(QString(), TextRole::kBody, endsCard);
    m_localLabel->setSelectable(true);
    m_remoteLabel = new Label(QString(), TextRole::kBody, endsCard);
    m_remoteLabel->setSelectable(true);
    endsCard->body()->addWidget(new Label(QStringLiteral("本机"), TextRole::kCaption, endsCard));
    endsCard->body()->addWidget(m_localLabel);
    endsCard->body()->addWidget(new Divider(endsCard));
    endsCard->body()->addWidget(new Label(QStringLiteral("另一端"), TextRole::kCaption, endsCard));
    endsCard->body()->addWidget(m_remoteLabel);
    layout->addWidget(endsCard);

    m_digestLabel = new Label(QString(), TextRole::kMono, m_body);
    m_digestLabel->setWordWrap(true);
    m_digestLabel->setSelectable(true);
    layout->addWidget(m_digestLabel);

    m_noteLabel = new Label(QString(), TextRole::kWarning, m_body);
    m_noteLabel->setWordWrap(true);
    m_noteLabel->setSelectable(true);
    layout->addWidget(m_noteLabel);

    layout->addWidget(new Divider(m_body));
    layout->addWidget(new Label(QStringLiteral("裁决"), TextRole::kCaption, m_body));
    m_decisionGrid = new QGridLayout();
    m_decisionGrid->setContentsMargins(0, 0, 0, 0);
    m_decisionGrid->setSpacing(theme.scaled(t.spaceSm));
    for (int i = 0; i < decisionSpecs().size(); ++i) {
        const DecisionSpec& spec = decisionSpecs().at(i);
        auto* button = new Button(spec.label, m_body);
        button->setVariant(Button::Variant::kSecondary);
        connect(button, &QAbstractButton::clicked, this,
                [this, choice = spec.choice] { applyDecision(choice); });
        m_decisionGrid->addWidget(button, i / 2, i % 2);
    }
    layout->addLayout(m_decisionGrid);
    layout->addStretch(1);
    // The content keeps its natural height inside the scroll area.
    m_scroll->setWidget(m_body);

    connect(&Theme::instance(), &Theme::changed, this, [this] { refreshFromTheme(); });
    refreshFromTheme();
}

void SyncDetailPanel::setTargetWidth(int width) {
    m_targetWidth = qMax(240, width);
    if (m_progressValue > 0.001) {
        applyProgress(m_progressValue);
    }
}

void SyncDetailPanel::refreshFromTheme() {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    m_progress.setResponse(t.motionDetail);
    m_progress.setImmediate(theme.reduceMotion());
    m_targetWidth = theme.scaled(t.detailWidth);
    if (auto* layout = m_body->layout()) {
        const int margin = theme.scaled(t.spaceLg);
        layout->setContentsMargins(margin, margin, margin, margin);
        layout->setSpacing(theme.scaled(t.spaceMd));
    }
    applyProgress(m_progressValue);
    update();
}

void SyncDetailPanel::applyProgress(double value) {
    m_progressValue = std::clamp(value, 0.0, 1.0);
    const int width = qRound(m_progressValue * m_targetWidth);
    if (minimumWidth() != width || maximumWidth() != width) setFixedWidth(width);
    if (m_progressValue <= 0.001) {
        if (!m_scroll->isHidden()) m_scroll->setVisible(false);
        return;
    }
    const double slide = (1.0 - m_progressValue) * m_slideOffset;
    // The scroll area carries the body, so the panel can be shorter than its
    // content without squeezing any card or label to zero height.
    if (m_scroll->isHidden()) m_scroll->setVisible(true);
    const QRect geometry(qRound(slide), 0, m_targetWidth, height());
    if (m_scroll->geometry() != geometry) m_scroll->setGeometry(geometry);
}

void SyncDetailPanel::showRecord(const DiffRecord& record, int sourceRow, double anchorCenterX,
                                 bool animate) {
    const Theme& theme = Theme::instance();
    const bool wasOpen = isOpen();
    m_record = record;
    populate_display_identity(m_record);
    m_sourceRow = sourceRow;
    m_hasRecord = true;
    m_closing = false;
    updateContent();

    const double finalLeft =
        parentWidget() != nullptr ? parentWidget()->width() - m_targetWidth : 0.0;
    m_slideOffset = std::clamp(anchorCenterX - finalLeft, -m_targetWidth * 0.8, m_targetWidth * 0.8);

    m_progress.setImmediate(theme.reduceMotion() || !animate);
    if (!animate) {
        m_progress.jumpTo(1.0);
    } else {
        // Retargeting while open only moves the value if it is still travelling.
        m_progress.animateTo(1.0);
    }
    if (!wasOpen) {
        show();
        raise();
        setFocus(Qt::OtherFocusReason);
    }
}

void SyncDetailPanel::updateRecord(const DiffRecord& record, int sourceRow) {
    if (!m_hasRecord || record.path != m_record.path) return;
    if (sourceRow >= 0) m_sourceRow = sourceRow;
    m_record = record;
    populate_display_identity(m_record);
    if (m_hasRecord) {
        updateContent();
    }
}

void SyncDetailPanel::closePanel(bool animate) {
    m_hasRecord = false;
    m_sourceRow = -1;
    const Theme& theme = Theme::instance();
    if (!animate || theme.reduceMotion()) {
        m_progress.jumpTo(0.0);
        applyProgress(0.0);
        hide();
        emit closed();
        return;
    }
    m_closing = true;
    m_progress.animateTo(0.0);
}

void SyncDetailPanel::updateContent() {
    m_pathLabel->setTextFormat(Qt::PlainText);
    m_contentKindLabel->setTextFormat(Qt::PlainText);
    m_noteLabel->setTextFormat(Qt::PlainText);
    m_pathLabel->setText(m_record.path);
    m_pathLabel->setToolTip(m_record.path);
    m_contentKindLabel->setText(record_display_label(m_record));
    m_contentKindLabel->setWordWrap(true);
    // Same text the difference table shows for this row, from the same function.
    m_decisionText = decisionText(m_record);
    const bool conflict = isConflictAction(m_record.action);
    const bool unresolved = m_record.decision == DecisionChoice::kUnresolved;
    StatusPill::Tone tone = StatusPill::Tone::kNeutral;
    if (conflict) {
        tone = unresolved ? StatusPill::Tone::kDanger : StatusPill::Tone::kWarning;
    } else if (m_record.action == stsync::core::SyncAction::kConfirmIdentical) {
        tone = StatusPill::Tone::kSuccess;
    } else if (m_record.executable) {
        tone = StatusPill::Tone::kInfo;
    }
    m_statePill->setStatus(iconForAction(m_record.action), describeAction(m_record.action), tone);
    m_statusLabel->setText(QStringLiteral("%1 · 本机%2 · 另一端%3")
                               .arg(describeAction(m_record.action),
                                    describeChange(m_record.localChange),
                                    describeChange(m_record.remoteChange)));
    m_directionLabel->setText(QStringLiteral("方向：%1 · 裁决：%2")
                                  .arg(describeDirection(m_record.direction),
                                       m_decisionText));
    m_localLabel->setText(QStringLiteral("%1 · %2")
                              .arg(formatBytes(m_record.localSize),
                                   formatTimestamp(m_record.localMtimeMs)));
    m_remoteLabel->setText(QStringLiteral("%1 · %2")
                               .arg(formatBytes(m_record.remoteSize),
                                    formatTimestamp(m_record.remoteMtimeMs)));
    QString digest;
    if (!m_record.localDigest.isEmpty() || !m_record.remoteDigest.isEmpty()) {
        digest = QStringLiteral("本机摘要：%1\n另一端摘要：%2")
                     .arg(wrapDigest(m_record.localDigest.isEmpty() ? QStringLiteral("—")
                                                                    : m_record.localDigest),
                          wrapDigest(m_record.remoteDigest.isEmpty() ? QStringLiteral("—")
                                                                     : m_record.remoteDigest));
    }
    m_digestLabel->setText(digest);
    m_digestLabel->setVisible(!digest.isEmpty());

    QStringList notes;
    notes.append(m_record.displayExplanation);
    if (!m_record.localContentSummary.isEmpty())
        notes.append(QStringLiteral("本机内容摘要：\n") + m_record.localContentSummary);
    if (!m_record.remoteContentSummary.isEmpty())
        notes.append(QStringLiteral("另一端内容摘要：\n") + m_record.remoteContentSummary);
    if (!m_record.note.isEmpty()) {
        notes.append(m_record.note);
    }
    if (m_record.needsRecheck) {
        notes.append(QStringLiteral("执行前需要重新检查：两端状态已变化或确认丢失。"));
    }
    if (!m_record.executable && !conflict &&
        m_record.action != stsync::core::SyncAction::kConfirmIdentical) {
        notes.append(QStringLiteral("该项当前不可执行。"));
    }
    if (m_record.action == core::SyncAction::kPropagateDeleteToLocal ||
        m_record.action == core::SyncAction::kPropagateDeleteToRemote ||
        m_record.action == core::SyncAction::kConflictDeleteModify) {
        notes.append(QStringLiteral("删除默认暂缓；保留已删除的一端会删除另一端现有副本。一端已删除时不能“两者保留”，可选择现存副本或暂缓。暂缓不会改变文件或推进共同历史。"));
    }
    m_noteLabel->setText(notes.join(QStringLiteral("\n")));
    m_noteLabel->setVisible(!notes.isEmpty());

    for (int i = 0; i < m_decisionGrid->count(); ++i) {
        auto* button = qobject_cast<Button*>(m_decisionGrid->itemAt(i)->widget());
        if (button == nullptr) {
            continue;
        }
        const DecisionChoice choice = decisionSpecs().at(i).choice;
        button->setVariant(choice == m_record.decision ? Button::Variant::kPrimary
                                                       : Button::Variant::kSecondary);
        const bool delete_local = m_record.action == core::SyncAction::kPropagateDeleteToLocal;
        const bool delete_remote = m_record.action == core::SyncAction::kPropagateDeleteToRemote;
        const bool copy_local = m_record.action == core::SyncAction::kCopyRemoteToLocal;
        const bool copy_remote = m_record.action == core::SyncAction::kCopyLocalToRemote;
        const bool missing_side = m_record.localChange == core::ChangeKind::kDeleted ||
                                  m_record.remoteChange == core::ChangeKind::kDeleted;
        QString label = decisionSpecs().at(i).label;
        if (copy_local && choice == DecisionChoice::kKeepRemote) label = QStringLiteral("同步到本机");
        if (copy_remote && choice == DecisionChoice::kKeepLocal) label = QStringLiteral("同步到另一端");
        if (choice == DecisionChoice::kKeepLocal && m_record.localChange == core::ChangeKind::kDeleted)
            label = QStringLiteral("删除另一端副本");
        if (choice == DecisionChoice::kKeepRemote && m_record.remoteChange == core::ChangeKind::kDeleted)
            label = QStringLiteral("删除本机副本");
        button->setText(label);
        button->setEnabled(!m_record.managedProgram &&
            !(missing_side && choice == DecisionChoice::kKeepBothRenamed) && (conflict ||
            ((delete_local || delete_remote || copy_local || copy_remote) && choice == DecisionChoice::kSkip) ||
            ((delete_local || copy_local) && choice == DecisionChoice::kKeepRemote) ||
            ((delete_remote || copy_remote) && choice == DecisionChoice::kKeepLocal)));
        button->setToolTip(missing_side && choice == DecisionChoice::kKeepBothRenamed
            ? QStringLiteral("一端已删除，没有两个现存副本可保留；请选择保留现存副本、传播删除或暂缓。")
            : label.startsWith(QStringLiteral("删除"))
                ? QStringLiteral("将把该端现有文件移入同步回收位置；执行前还需复核并确认。") : label);
    }
    update();
}

void SyncDetailPanel::applyDecision(DecisionChoice choice) {
    if (!m_hasRecord || m_record.path.isEmpty()) return;
    const QString path = m_record.path; // Keep the identity alive across synchronous refreshes.
    emit decisionRequested(path, choice);
}

void SyncDetailPanel::paintEvent(QPaintEvent*) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    QPainter painter(this);
    painter.fillRect(rect(), t.surface);
    painter.fillRect(QRect(0, 0, qMax(1, t.hairline), height()), t.border);
}

void SyncDetailPanel::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_progressValue > 0.001) {
        const double slide = (1.0 - m_progressValue) * m_slideOffset;
        m_scroll->setGeometry(qRound(slide), 0, m_targetWidth, height());
    }
}

void SyncDetailPanel::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape) {
        closePanel(true);
        return;
    }
    QWidget::keyPressEvent(event);
}

}  // namespace stsync::desktop
