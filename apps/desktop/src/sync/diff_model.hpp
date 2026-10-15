#pragma once

#include <QAbstractTableModel>
#include <QSortFilterProxyModel>
#include <QString>
#include <QVector>

#include <cstdint>

#include "app/icons.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/plan.hpp"

namespace stsync::desktop {

// One row of the difference table. The action, direction and decision values are
// the shared core enums, so the display layer and the public model can never
// disagree about what an entry means.
struct DiffRecord {
    QString path;
    stsync::core::SyncAction action{stsync::core::SyncAction::kNone};
    stsync::core::SyncDirection direction{stsync::core::SyncDirection::kNone};
    stsync::core::DecisionChoice decision{stsync::core::DecisionChoice::kUnresolved};
    stsync::core::ChangeKind localChange{stsync::core::ChangeKind::kUnknown};
    stsync::core::ChangeKind remoteChange{stsync::core::ChangeKind::kUnknown};
    bool requiresDecision = false;
    bool executable = false;
    bool needsRecheck = false;
    qint64 localSize = -1;
    qint64 remoteSize = -1;
    qint64 localMtimeMs = 0;
    qint64 remoteMtimeMs = 0;
    QString localDigest;
    QString remoteDigest;
    QString reasonCode;
    QString note;
};

// Chinese display labels for the shared core enums, plus the icon used to
// express the state without relying on color alone.
QString describeAction(stsync::core::SyncAction action);
QString describeDirection(stsync::core::SyncDirection direction);
QString describeDecision(stsync::core::DecisionChoice choice);
// Single source of truth for the decision text shown for a row: the difference
// table column, its accessible text and the detail panel all read it through
// here, so a row that needs no decision cannot be described as pending in one
// place and as "—" in another.
QString decisionText(const DiffRecord& record);
QString describeChange(stsync::core::ChangeKind change);
Icon iconForAction(stsync::core::SyncAction action);
bool isConflictAction(stsync::core::SyncAction action);
QString formatBytes(qint64 bytes);
QString formatTimestamp(qint64 mtimeMs);

class DiffTableModel : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column { kPath = 0, kStatus, kDirection, kLocal, kRemote, kDecision, kColumnCount };

    // Row filters used by the proxy.
    enum ActionFilter {
        kFilterAll = 0,
        kFilterPending,
        kFilterPush,
        kFilterPull,
        kFilterDelete,
        kFilterIdentical,
    };

    explicit DiffTableModel(QObject* parent = nullptr);

    void setRecords(QVector<DiffRecord> records);
    void clearRecords();
    int recordCount() const { return m_records.size(); }
    const DiffRecord& record(int row) const { return m_records.at(row); }
    const QVector<DiffRecord>& records() const { return m_records; }

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

    void setDecision(int row, stsync::core::DecisionChoice choice);
    void setDecisions(const QVector<int>& rows, stsync::core::DecisionChoice choice);
    int pendingDecisionCount() const;
    int conflictCount() const;

signals:
    void summaryChanged();

private:
    QVector<DiffRecord> m_records;
};

class DiffFilterProxy : public QSortFilterProxyModel {
    Q_OBJECT

public:
    explicit DiffFilterProxy(QObject* parent = nullptr);

    void setActionFilter(int filter);
    int actionFilter() const { return m_actionFilter; }
    void setDirectionFilter(int direction);
    void setSearchText(const QString& text);
    void setConflictsOnly(bool conflictsOnly);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;

private:
    int m_actionFilter = DiffTableModel::kFilterAll;
    int m_directionFilter = 0;
    bool m_conflictsOnly = false;
    QString m_search;
};

}  // namespace stsync::desktop