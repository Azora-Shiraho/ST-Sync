#include "pages/logs_page.hpp"
#include <QScrollArea>

#include <QClipboard>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QSaveFile>

#include <algorithm>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextStream>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "sync/demo_data.hpp"
#include "widgets/flow_layout.hpp"
#include "widgets/toast_host.hpp"

namespace stsync::desktop {
LogsPage::LogsPage(QWidget* parent) : Page(parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* container = new QWidget(this);
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(theme.scaled(t.contentMargin), theme.scaled(t.spaceLg),
                               theme.scaled(t.contentMargin), theme.scaled(t.spaceXl));
    layout->setSpacing(theme.scaled(t.spaceMd));
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    // Keep a readable column: the log itself may be wide, but the controls and
    // the reading measure stay centred instead of stretching to the window edge.
    auto* centring = new QWidget(scroll);
    auto* centringLayout = new QHBoxLayout(centring);
    centringLayout->setContentsMargins(0, 0, 0, 0);
    centringLayout->addStretch(1);
    centringLayout->addWidget(container, 1000);
    centringLayout->addStretch(1);
    container->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    container->setMaximumWidth(theme.scaled(760.0 + 2.0 * t.contentMargin));
    scroll->setWidget(centring);
    outer->addWidget(scroll, 1);

    m_locateButton = new Button(QStringLiteral("定位错误"), this);
    m_locateButton->setVariant(Button::Variant::kPrimary);
    m_locateButton->setIcon(Icon::kAlert);
    connect(m_locateButton, &QAbstractButton::clicked, this, &LogsPage::locateFirstError);

    m_copyButton = new Button(QStringLiteral("复制全部"), this);
    m_copyButton->setVariant(Button::Variant::kSecondary);
    m_copyButton->setIcon(Icon::kCopy);
    connect(m_copyButton, &QAbstractButton::clicked, this, [this] {
        m_view->selectAll();
        m_view->copy();
        ToastHost::show(this, QStringLiteral("已复制全部日志"), QString(), ToastTone::kSuccess);
    });

    m_exportButton = new Button(QStringLiteral("导出"), this);
    m_exportButton->setVariant(Button::Variant::kSecondary);
    m_exportButton->setIcon(Icon::kDownload);
    connect(m_exportButton, &QAbstractButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(this, QStringLiteral("导出日志"),
                                                         QStringLiteral("stsync-log.txt"));
        if (path.isEmpty()) {
            return;
        }
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
            ToastHost::show(this, QStringLiteral("导出失败"), path, ToastTone::kDanger);
            return;
        }
        QTextStream stream(&file);
        stream << m_view->toPlainText();
        file.commit();
        ToastHost::show(this, QStringLiteral("日志已导出"), path, ToastTone::kSuccess);
    });

    auto* filterCard = new Card(container);
    filterCard->body()->addWidget(new SectionHeader(
        QStringLiteral("筛选"), QString(), m_countLabel = new Label(QString(), TextRole::kCaption, filterCard),
        filterCard));

    m_levelControl = new SegmentedControl(filterCard);
    m_levelControl->addSegment(QStringLiteral("全部"));
    m_levelControl->addSegment(QStringLiteral("信息"));
    m_levelControl->addSegment(QStringLiteral("警告"));
    m_levelControl->addSegment(QStringLiteral("错误"));
    connect(m_levelControl, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilter(false); });
    auto* filterRow = new QWidget(filterCard);
    auto* filterLayout = new FlowLayout(filterRow);
    filterLayout->setContentsMargins(0, 0, 0, 0);
    filterLayout->setSpacing(theme.scaled(t.spaceMd));
    m_levelControl->setAccessibleName(QStringLiteral("日志级别"));
    auto* levelGroup = new FormField(QStringLiteral("级别"), m_levelControl, filterRow);
    filterLayout->addWidget(levelGroup);
    filterCard->body()->addWidget(filterRow);

    m_sourceControl = new SegmentedControl(filterCard);
    m_sourceControl->addSegment(QStringLiteral("全部"));
    m_sourceControl->addSegment(QStringLiteral("任务"));
    m_sourceControl->addSegment(QStringLiteral("连接"));
    m_sourceControl->addSegment(QStringLiteral("同步"));
    m_sourceControl->addSegment(QStringLiteral("界面"));
    connect(m_sourceControl, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilter(false); });
    m_sourceControl->setAccessibleName(QStringLiteral("日志来源"));
    auto* sourceGroup = new FormField(QStringLiteral("来源"), m_sourceControl, filterRow);
    filterLayout->addWidget(sourceGroup);

    m_searchEdit = new QLineEdit(filterCard);
    m_searchEdit->setPlaceholderText(QStringLiteral("搜索路径、错误信息或文件名"));
    m_searchEdit->setAccessibleName(QStringLiteral("搜索日志"));
    m_searchEdit->setClearButtonEnabled(true);
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString&) { applyFilter(false); });
    filterCard->body()->addWidget(m_searchEdit);
    layout->addWidget(filterCard);

    auto* logCard = new Card(container);
    logCard->body()->addWidget(new SectionHeader(QStringLiteral("日志内容"),
                                                 QString(),
                                                 nullptr, logCard));
    m_view = new SelectableText(logCard);
    // Programmatic log notifications are records, not user-editable text.
    // Retaining an undo command per inserted block wastes an unbounded history.
    m_view->setUndoRedoEnabled(false);
    m_view->setMinimumHeight(theme.scaled(240.0));
    logCard->body()->addWidget(m_view, 1);
    // Copy and export live once, in the page header; the log card only holds the
    // scrollable content.
    layout->addWidget(logCard, 1);

    refreshCount();
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_view->setMinimumHeight(Theme::instance().scaled(240.0));
    });
}

QString LogsPage::pageSubtitle() const {
    return QString();
}

QVector<QWidget*> LogsPage::secondaryActions() {
    return {m_copyButton, m_exportButton};
}

void LogsPage::activate() {
    refreshCount();
}

void LogsPage::setDemoData(bool enabled) {
    // Preview is replaceable and removable without deleting real runtime logs.
    m_lines.erase(std::remove_if(m_lines.begin(), m_lines.end(),
                                [](const LogLine& line) { return line.demo; }), m_lines.end());
    applyFilter(true);
    if (!enabled) return;
    appendLogLines(QStringList{
                    QStringLiteral("[2026-10-14 21:04:02] [信息] [任务] 目录检测完成："
                                   "D:/Documents/酒馆资料/default-user"),
                    QStringLiteral("[2026-10-14 21:04:05] [信息] [连接] 等待配对：尚未选择设备"),
                    QStringLiteral("[2026-10-14 21:04:09] [警告] [同步] 待裁决冲突 3 项，"
                                   "未执行任何写入"),
                    QStringLiteral("[2026-10-14 21:04:12] [错误] [任务] 打开目录失败："
                                   "访问被拒绝（D:/酒馆/📦 备份/存档）"),
                },
                true, true);

    appendLogLines(demo::makeLogLines(400, 7), true, true);
}

void LogsPage::appendLines(const QStringList& lines, bool keepScrollPosition) {
    appendLogLines(lines, keepScrollPosition, false);
}

void LogsPage::appendLogLines(const QStringList& lines, bool keepScrollPosition, bool isDemo) {
    if (lines.isEmpty()) return;
    QString appended;
    int matching = 0;
    for (const QString& line : lines) {
        LogLine entry;
        entry.demo = isDemo;
        if (line.contains(QLatin1String("[错误]"))) {
            entry.level = 2;
        } else if (line.contains(QLatin1String("[警告]"))) {
            entry.level = 1;
        }
        if (line.contains(QLatin1String("[连接]"))) {
            entry.source = 1;
        } else if (line.contains(QLatin1String("[同步]"))) {
            entry.source = 2;
        } else if (line.contains(QLatin1String("[界面]"))) {
            entry.source = 3;
        }
        entry.text = isDemo ? QStringLiteral("[演示] ") + line : line;
        if (matchesFilter(entry)) {
            appended += entry.text + QLatin1Char('\n');
            ++matching;
        }
        m_lines.append(entry);
    }
    if (keepScrollPosition) {
        // Incremental update: the current position and selection are preserved
        // unless the view was already pinned to the newest line.
        const int previous = m_view->verticalScrollBar()->value();
        const bool atBottom = previous >= m_view->verticalScrollBar()->maximum() - 2;
        if (!appended.isEmpty()) {
            // Extend the existing document. Replacing all historical text here
            // invalidates its block layouts on every progress/log notification.
            const QTextCursor selection = m_view->textCursor();
            const int anchor = selection.anchor();
            const int position = selection.position();
            QTextCursor tail(m_view->document());
            tail.movePosition(QTextCursor::End);
            tail.insertText(appended);
            QTextCursor restored(m_view->document());
            restored.setPosition(anchor);
            restored.setPosition(position, QTextCursor::KeepAnchor);
            m_view->setTextCursor(restored);
            m_view->verticalScrollBar()->setValue(atBottom ? m_view->verticalScrollBar()->maximum() : previous);
        }
        m_shownCount += matching;
        refreshCount();
        return;
    }
    applyFilter(false);
}

bool LogsPage::matchesFilter(const LogLine& line) const {
    const int level = m_levelControl->currentIndex();
    const int source = m_sourceControl->currentIndex();
    const QString needle = m_searchEdit->text().trimmed();
    return (level == 0 || line.level == level - 1) &&
           (source == 0 || line.source == source - 1) &&
           (needle.isEmpty() || line.text.contains(needle, Qt::CaseInsensitive));
}

void LogsPage::applyFilter(bool keepPosition) {
    const int scroll = m_view->verticalScrollBar()->value();
    // An update appends lines to the same document, so the selection and the
    // caret are carried over instead of being reset by the rewrite.
    const QTextCursor previousCursor = m_view->textCursor();
    const int selectionStart = previousCursor.selectionStart();
    const int selectionEnd = previousCursor.selectionEnd();

    QString text;
    int shown = 0;
    for (const LogLine& line : m_lines) {
        if (!matchesFilter(line)) continue;
        text += line.text;
        text += QLatin1Char('\n');
        ++shown;
    }
    m_view->setContent(text);
    const int length = m_view->toPlainText().size();
    if (keepPosition && length > 0) {
        QTextCursor restored = m_view->textCursor();
        restored.setPosition(std::clamp(selectionStart, 0, length));
        restored.setPosition(std::clamp(selectionEnd, 0, length), QTextCursor::KeepAnchor);
        m_view->setTextCursor(restored);
        m_view->verticalScrollBar()->setValue(scroll);
    }
    m_shownCount = shown;
    refreshCount();
}

void LogsPage::refreshCount() {
    const bool hasRecords = !m_lines.isEmpty();
    m_countLabel->setVisible(hasRecords);
    m_view->setPlaceholderText(hasRecords ? QStringLiteral("没有符合当前筛选条件的记录")
                                          : QStringLiteral("暂无运行记录"));
    m_copyButton->setEnabled(m_shownCount > 0);
    m_exportButton->setEnabled(m_shownCount > 0);
    m_locateButton->setEnabled(hasRecords);
    m_countLabel->setText(m_shownCount == m_lines.size()
        ? QStringLiteral("共 %1 行").arg(m_lines.size())
        : QStringLiteral("显示 %1 / 共 %2 行").arg(m_shownCount).arg(m_lines.size()));
}

void LogsPage::locateFirstError() {
    m_levelControl->setCurrentIndex(3);
    applyFilter(false);
    m_view->moveCursor(QTextCursor::Start);
    if (!m_view->find(QStringLiteral("[错误]"))) {
        m_locateButton->setToolTip(QStringLiteral("当前筛选下没有错误行"));
    }
}

}  // namespace stsync::desktop
