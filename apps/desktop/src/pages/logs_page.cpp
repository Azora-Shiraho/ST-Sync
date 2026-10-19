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

namespace stsync::desktop {
namespace {

QString levelName(int level) {
    switch (level) {
        case 1:
            return QStringLiteral("警告");
        case 2:
            return QStringLiteral("错误");
        default:
            return QStringLiteral("信息");
    }
}

QString sourceName(int source) {
    switch (source) {
        case 1:
            return QStringLiteral("连接");
        case 2:
            return QStringLiteral("同步");
        case 3:
            return QStringLiteral("界面");
        default:
            return QStringLiteral("任务");
    }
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
    scroll->setWidget(container);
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
            return;
        }
        QTextStream stream(&file);
        stream << m_view->toPlainText();
        file.commit();
    });

    auto* filterCard = new Card(container);
    filterCard->body()->addWidget(new SectionHeader(
        QStringLiteral("筛选"), QStringLiteral("更新日志时保留滚动位置与选择"), m_countLabel = new Label(QString(), TextRole::kCaption, filterCard),
        filterCard));
    filterCard->body()->addWidget(new Divider(filterCard));

    m_levelControl = new SegmentedControl(filterCard);
    m_levelControl->addSegment(QStringLiteral("全部"));
    m_levelControl->addSegment(QStringLiteral("信息"));
    m_levelControl->addSegment(QStringLiteral("警告"));
    m_levelControl->addSegment(QStringLiteral("错误"));
    connect(m_levelControl, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilter(false); });
    auto* levelRow = new QWidget(filterCard);
    auto* levelLayout = new QHBoxLayout(levelRow);
    levelLayout->setContentsMargins(0, 0, 0, 0);
    levelLayout->setSpacing(theme.scaled(t.spaceMd));
    levelLayout->addWidget(new Label(QStringLiteral("级别"), TextRole::kCaption, levelRow));
    m_levelControl->setParent(levelRow);
    levelLayout->addWidget(m_levelControl);
    levelLayout->addStretch(1);
    filterCard->body()->addWidget(levelRow);

    m_sourceControl = new SegmentedControl(filterCard);
    m_sourceControl->addSegment(QStringLiteral("全部"));
    m_sourceControl->addSegment(QStringLiteral("任务"));
    m_sourceControl->addSegment(QStringLiteral("连接"));
    m_sourceControl->addSegment(QStringLiteral("同步"));
    m_sourceControl->addSegment(QStringLiteral("界面"));
    connect(m_sourceControl, &SegmentedControl::currentChanged, this,
            [this](int) { applyFilter(false); });
    auto* sourceRow = new QWidget(filterCard);
    auto* sourceLayout = new QHBoxLayout(sourceRow);
    sourceLayout->setContentsMargins(0, 0, 0, 0);
    sourceLayout->setSpacing(theme.scaled(t.spaceMd));
    sourceLayout->addWidget(new Label(QStringLiteral("来源"), TextRole::kCaption, sourceRow));
    m_sourceControl->setParent(sourceRow);
    sourceLayout->addWidget(m_sourceControl);
    sourceLayout->addStretch(1);
    filterCard->body()->addWidget(sourceRow);

    m_searchEdit = new QLineEdit(filterCard);
    m_searchEdit->setPlaceholderText(QStringLiteral("搜索路径、错误信息或文件名"));
    m_searchEdit->setClearButtonEnabled(true);
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString&) { applyFilter(false); });
    filterCard->body()->addWidget(m_searchEdit);
    layout->addWidget(filterCard);

    auto* logCard = new Card(container);
    logCard->body()->addWidget(new SectionHeader(QStringLiteral("日志内容"),
                                                 QStringLiteral("路径与错误信息可以选择和复制"),
                                                 nullptr, logCard));
    m_view = new SelectableText(logCard);
    m_view->setMinimumHeight(theme.scaled(240.0));
    logCard->body()->addWidget(m_view, 1);
    auto* actions = new QWidget(logCard);
    auto* actionLayout = new QHBoxLayout(actions);
    actionLayout->setContentsMargins(0, 0, 0, 0);
    actionLayout->setSpacing(theme.scaled(t.spaceSm));
    m_copyButton->setParent(actions);
    m_exportButton->setParent(actions);
    actionLayout->addWidget(m_copyButton);
    actionLayout->addWidget(m_exportButton);
    actionLayout->addStretch(1);
    logCard->body()->addWidget(actions);
    layout->addWidget(logCard, 1);

    appendLines(QStringList{
                    QStringLiteral("[2026-10-14 21:04:02] [信息] [任务] 目录检测完成："
                                   "D:/Documents/酒馆资料/default-user"),
                    QStringLiteral("[2026-10-14 21:04:05] [信息] [连接] 等待配对：尚未选择设备"),
                    QStringLiteral("[2026-10-14 21:04:09] [警告] [同步] 待裁决冲突 3 项，"
                                   "未执行任何写入"),
                    QStringLiteral("[2026-10-14 21:04:12] [错误] [任务] 打开目录失败："
                                   "访问被拒绝（D:/酒馆/📦 备份/存档）"),
                },
                false);
    refreshCount();
    connect(&Theme::instance(), &Theme::changed, this, [this] {
        m_view->setMinimumHeight(Theme::instance().scaled(240.0));
    });
}

QString LogsPage::pageSubtitle() const {
    return QStringLiteral("任务、来源、级别与可复制内容");
}

QVector<QWidget*> LogsPage::secondaryActions() {
    return {m_copyButton, m_exportButton};
}

void LogsPage::activate() {
    refreshCount();
}

void LogsPage::setDemoData(bool enabled) {
    if (!enabled) {
        return;
    }
    const QStringList lines = demo::makeLogLines(400, 7);
    appendLines(lines, true);
}

void LogsPage::appendLines(const QStringList& lines, bool keepScrollPosition) {
    for (const QString& line : lines) {
        LogLine entry;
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
        entry.text = line;
        m_lines.append(entry);
    }
    if (keepScrollPosition) {
        // Incremental update: the current position and selection are preserved
        // unless the view was already pinned to the newest line.
        const int previous = m_view->verticalScrollBar()->value();
        const bool atBottom = previous >= m_view->verticalScrollBar()->maximum() - 2;
        applyFilter(true);
        if (!atBottom) {
            m_view->verticalScrollBar()->setValue(previous);
        }
        return;
    }
    applyFilter(false);
}

void LogsPage::applyFilter(bool keepPosition) {
    const int level = m_levelControl->currentIndex();
    const int source = m_sourceControl->currentIndex();
    const QString needle = m_searchEdit->text().trimmed();
    const int scroll = m_view->verticalScrollBar()->value();
    // An update appends lines to the same document, so the selection and the
    // caret are carried over instead of being reset by the rewrite.
    const QTextCursor previousCursor = m_view->textCursor();
    const int selectionStart = previousCursor.selectionStart();
    const int selectionEnd = previousCursor.selectionEnd();

    QString text;
    int shown = 0;
    for (const LogLine& line : m_lines) {
        if (level > 0 && line.level != level - 1) {
            continue;
        }
        if (source > 0 && line.source != source - 1) {
            continue;
        }
        if (!needle.isEmpty() && !line.text.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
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
    m_countLabel->setText(QStringLiteral("显示 %1 / 共 %2 行").arg(shown).arg(m_lines.size()));
}

void LogsPage::refreshCount() {
    m_countLabel->setText(QStringLiteral("显示 %1 / 共 %2 行")
                              .arg(m_view->toPlainText().isEmpty()
                                       ? 0
                                       : m_view->toPlainText().count(QLatin1Char('\n')))
                              .arg(m_lines.size()));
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
