#pragma once

#include <QString>
#include <QVector>

#include "pages/page.hpp"
#include "sync/diff_model.hpp"
#include "sync/sync_detail_panel.hpp"

class QGridLayout;
class QLabel;
class QLineEdit;
class QTableView;

namespace stsync::desktop {

// Sync workspace: device and scope strip, status filters, difference table,
// file detail region and the batch decision bar.
class SyncPage : public Page {
    Q_OBJECT

public:
    explicit SyncPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QStringLiteral("同步"); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("sync"); }
    QWidget* primaryAction() override { return m_scanButton; }
    QVector<QWidget*> secondaryActions() override;
    void activate() override;
    void setDemoData(bool enabled) override;

    DiffTableModel* model() const { return m_model; }
    DiffFilterProxy* proxy() const { return m_proxy; }
    QTableView* tableView() const { return m_table; }
    SyncDetailPanel* detailPanel() const { return m_detail; }
    bool demoLoaded() const { return m_model->recordCount() > 0; }

    // Helpers used by the interactive check run.
    void selectRows(const QVector<int>& proxyRows);
    void openDetailForProxyRow(int proxyRow);
    int visibleRowCount() const;
    // Wraps the filter controls in whole blocks when the table is narrowed by
    // the detail panel, so no two controls overlap and the summary stays whole.
    void reflowFilterRow();

signals:
    void taskRequested(const QString& id, const QString& title, const QString& detail);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    QWidget* buildContextStrip();
    QWidget* buildFilterRow();
    QWidget* buildTableArea();
    QWidget* buildBulkBar();
    void applyFilters();
    void refreshSummary();
    void refreshSelection();
    void openDetailForCurrent();
    void applyDecisionToSelection(stsync::core::DecisionChoice choice);
    void startScan();
    void runExecution();
    int scaledRowHeight() const;

    DiffTableModel* m_model = nullptr;
    DiffFilterProxy* m_proxy = nullptr;
    QTableView* m_table = nullptr;
    SyncDetailPanel* m_detail = nullptr;
    EmptyState* m_empty = nullptr;
    QWidget* m_tableArea = nullptr;

    SegmentedControl* m_statusFilter = nullptr;
    SegmentedControl* m_directionFilter = nullptr;
    QWidget* m_filterRow = nullptr;
    QGridLayout* m_filterGrid = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    Label* m_countLabel = nullptr;
    Label* m_scopeLabel = nullptr;
    Label* m_deviceLabel = nullptr;
    StatusPill* m_connectionPill = nullptr;
    StatusPill* m_demoPill = nullptr;
    Label* m_bulkLabel = nullptr;
    QWidget* m_bulkBar = nullptr;
    Button* m_scanButton = nullptr;
    Button* m_executeButton = nullptr;
};

}  // namespace stsync::desktop