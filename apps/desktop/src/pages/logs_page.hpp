#pragma once

#include <QString>
#include <QVector>

#include "pages/page.hpp"

class QLineEdit;

namespace stsync::desktop {

// Log page: level and source filters, searchable, copyable and exportable text.
class LogsPage : public Page {
    Q_OBJECT

public:
    explicit LogsPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QString(); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("logs"); }
    QWidget* primaryAction() override { return m_locateButton; }
    bool primaryActionInContent() const override { return true; }
    QVector<QWidget*> secondaryActions() override;
    void activate() override;

    void appendLines(const QStringList& lines, bool keepScrollPosition);
    int lineCount() const { return m_lines.size(); }
    void setDemoData(bool enabled) override;

signals:
    void backToSettingsRequested();

private:
    struct LogLine {
        int level = 0;   // 0 info, 1 warning, 2 error
        int source = 0;  // 0 task, 1 connection, 2 sync, 3 interface
        QString text;
        bool demo = false;
    };

    void appendLogLines(const QStringList& lines, bool keepScrollPosition, bool isDemo);
    void applyFilter(bool keepPosition);
    void locateFirstError();
    void refreshCount();
    bool matchesFilter(const LogLine& line) const;

    QVector<LogLine> m_lines;
    int m_shownCount = 0;
    SegmentedControl* m_levelControl = nullptr;
    SegmentedControl* m_sourceControl = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    SelectableText* m_view = nullptr;
    Label* m_countLabel = nullptr;
    Button* m_locateButton = nullptr;
    Button* m_copyButton = nullptr;
    Button* m_exportButton = nullptr;
};

}  // namespace stsync::desktop
