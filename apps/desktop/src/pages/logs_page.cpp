#include "pages/logs_page.hpp"
#include <QAbstractButton>
#include <QClipboard>
#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPainter>
#include <QSaveFile>
#include <QScrollArea>

#include <algorithm>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextStream>
#include <QVBoxLayout>

#include "app/settings.hpp"
#include "app/theme.hpp"
#include "sync/demo_data.hpp"
#include "widgets/toast_host.hpp"

namespace stsync::desktop {

namespace {

class LogsBreadcrumbBackLink final : public QAbstractButton {
public:
    explicit LogsBreadcrumbBackLink(const QString& label, QWidget* parent = nullptr)
        : QAbstractButton(parent) {
        setText(label);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::TabFocus);
        setAccessibleName(QStringLiteral("返回设置目录"));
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

QWidget* makeFilterRow(const QString& label, QWidget* control, QWidget* parent) {
    const Theme& theme = Theme::instance();
    const ThemeTokens& t = theme.tokens();
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(theme.scaled(t.spaceMd));
    auto* title = new Label(label, TextRole::kBody, row);
    layout->addWidget(title, 1, Qt::AlignVCenter);
    layout->addWidget(control, 0, Qt::AlignVCenter);
    return row;
}

}  // namespace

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

    // Apple Music / WinUI 3 large bold borderless breadcrumb: "设置  ›  运行记录"
    auto* breadcrumb = new QWidget(container);
    breadcrumb->setObjectName(QStringLiteral("logsBreadcrumb"));
    auto* bcLayout = new QHBoxLayout(breadcrumb);
    bcLayout->setContentsMargins(0, 0, 0, theme.scaled(t.spaceSm));
    bcLayout->setSpacing(theme.scaled(10.0));
    auto* backLink = new LogsBreadcrumbBackLink(QStringLiteral("设置"), breadcrumb);
    connect(backLink, &QAbstractButton::clicked, this, &LogsPage::backToSettingsRequested);
    bcLayout->addWidget(backLink, 0, Qt::AlignVCenter);
    auto* sep = new Label(QStringLiteral("›"), TextRole::kSecondary, breadcrumb);
    sep->setFont(theme.fontTitle());
    bcLayout->addWidget(sep, 0, Qt::AlignVCenter);
    auto* currentTitle = new Label(QStringLiteral("运行记录"), TextRole::kTitle, breadcrumb);
    bcLayout->addWidget(currentTitle, 0, Qt::AlignVCenter);
    bcLayout->addStretch(1);
    layout->addWidget(breadcrumb);

    // Card 1: Filters
    auto* filterCard = new Card(container);
    filterCard->setObjectName(QStringLiteral("logsFilterCard"));
    auto* filterBody = filterCard->body();

    m_levelControl = new SegmentedControl(filterCard);
    m_levelControl->addSegment(QStringLiteral("全部"));
    m_levelControl->addSegment(QStringLiteral("信息"));
    m_levelControl->addSegment(QStringLiteral("警告"));
    m_levelControl->addSegment(QStringLiteral("错误"));
    m_levelControl->setAccessibleName(QStringLiteral("日志级别"));
    connect(m_levelControl, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilter(false); });
    filterBody->addWidget(makeFilterRow(QStringLiteral("级别"), m_levelControl, filterCard));

    m_sourceControl = new SegmentedControl(filterCard);
    m_sourceControl->addSegment(QStringLiteral("全部"));
    m_sourceControl->addSegment(QStringLiteral("任务"));
    m_sourceControl->addSegment(QStringLiteral("连接"));
    m_sourceControl->addSegment(QStringLiteral("同步"));
    m_sourceControl->addSegment(QStringLiteral("界面"));
    m_sourceControl->setAccessibleName(QStringLiteral("日志来源"));
    connect(m_sourceControl, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilter(false); });
    filterBody->addWidget(makeFilterRow(QStringLiteral("来源"), m_sourceControl, filterCard));

    m_searchEdit = new QLineEdit(filterCard);
    m_searchEdit->setPlaceholderText(QStringLiteral("搜索路径、错误信息或文件名"));
    m_searchEdit->setAccessibleName(QStringLiteral("搜索日志"));
    m_searchEdit->setClearButtonEnabled(true);
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString&) { applyFilter(false); });
    filterBody->addWidget(m_searchEdit);
    layout->addWidget(filterCard);

    // Card 2: Log content + compact action buttons
    auto* contentCard = new Card(container);
    contentCard->setObjectName(QStringLiteral("logsContentCard"));
    auto* contentBody = contentCard->body();

    auto* headerRow = new QWidget(contentCard);
    auto* headerLayout = new QHBoxLayout(headerRow);
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(theme.scaled(t.spaceSm));

    auto* logTitle = new Label(QStringLiteral("日志内容"), TextRole::kBody, headerRow);
    QFont titleFont = theme.fontBody();
    titleFont.setWeight(QFont::DemiBold);
    logTitle->setFont(titleFont);
    headerLayout->addWidget(logTitle, 0, Qt::AlignVCenter);

    m_countLabel = new Label(QString(), TextRole::kCaption, headerRow);
    headerLayout->addWidget(m_countLabel, 0, Qt::AlignVCenter);
    headerLayout->addStretch(1);

    m_locateButton = new Button(QStringLiteral("定位错误"), headerRow);
    m_locateButton->setVariant(Button::Variant::kSecondary);
    m_locateButton->setIcon(Icon::kAlert);
    m_locateButton->setCompact(true);
    connect(m_locateButton, &QAbstractButton::clicked, this, &LogsPage::locateFirstError);
    headerLayout->addWidget(m_locateButton, 0, Qt::AlignVCenter);

    m_copyButton = new Button(QStringLiteral("复制全部"), headerRow);
    m_copyButton->setVariant(Button::Variant::kSecondary);
    m_copyButton->setIcon(Icon::kCopy);
    m_copyButton->setCompact(true);
    connect(m_copyButton, &QAbstractButton::clicked, this, [this] {
        m_view->selectAll();
        m_view->copy();
        ToastHost::show(this, QStringLiteral("已复制全部日志"), QString(), ToastTone::kSuccess);
    });
    headerLayout->addWidget(m_copyButton, 0, Qt::AlignVCenter);

    m_exportButton = new Button(QStringLiteral("导出"), headerRow);
    m_exportButton->setVariant(Button::Variant::kSecondary);
    m_exportButton->setIcon(Icon::kDownload);
    m_exportButton->setCompact(true);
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
    headerLayout->addWidget(m_exportButton, 0, Qt::AlignVCenter);

    contentBody->addWidget(headerRow);

    m_view = new SelectableText(contentCard);
    // Programmatic log notifications are records, not user-editable text.
    // Retaining an undo command per inserted block wastes an unbounded history.
    m_view->setUndoRedoEnabled(false);
    m_view->setMinimumHeight(theme.scaled(260.0));
    contentBody->addWidget(m_view, 1);

    layout->addWidget(contentCard, 1);

    refreshCount();
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_view->setMinimumHeight(Theme::instance().scaled(260.0));
    });
}

QString LogsPage::pageSubtitle() const {
    return QString();
}

QVector<QWidget*> LogsPage::secondaryActions() {
    return {};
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
