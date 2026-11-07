#pragma once

#include <QAbstractTableModel>
#include <QSortFilterProxyModel>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>

#include "app/icons.hpp"
#include "engine/tavern_content.hpp"
#include "engine/sync_session.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/plan.hpp"

namespace stsync::desktop {

// One row of the difference table. The action, direction and decision values are
// the shared core enums, so the display layer and the public model can never
// disagree about what an entry means.
struct DiffRecord {
    QString path;
    TavernDisplayGroup displayGroup{TavernDisplayGroup::kUnknown};
    QString displayName;
    QString displayContext;
    QString displayExplanation;
    QString contentTitle;
    QString localContentSummary;
    QString remoteContentSummary;
    TavernContentKind contentKind{TavernContentKind::kOther};
    stsync::core::SyncAction action{stsync::core::SyncAction::kNone};
    stsync::core::SyncDirection direction{stsync::core::SyncDirection::kNone};
    stsync::core::DecisionChoice decision{stsync::core::DecisionChoice::kUnresolved};
    stsync::core::ChangeKind localChange{stsync::core::ChangeKind::kUnknown};
    stsync::core::ChangeKind remoteChange{stsync::core::ChangeKind::kUnknown};
    bool requiresDecision = false;
    bool executable = false;
    // Mirrors SyncItem::changed_since_preview: the file no longer matches what
    // the preview observed, so the row has to be previewed again before it can
    // run. Set by verify_preview through the controller.
    bool needsRecheck = false;
    // Managed program content: aligned by version instead of by file content, so
    // the table marks it rather than offering it as ordinary data.
    bool managedProgram = false;
    qint64 localSize = -1;
    qint64 remoteSize = -1;
    qint64 localMtimeMs = 0;
    qint64 remoteMtimeMs = 0;
    QString localDigest;
    QString remoteDigest;
    QString reasonCode;
    QString note;
};

inline void populate_display_identity(DiffRecord& record) {
    const auto identity = describe_tavern_file(record.path.toStdString());
    record.displayGroup = identity.group;
    record.displayName = QString::fromStdString(identity.name);
    record.displayContext = QString::fromStdString(identity.context);
    record.displayExplanation = record.contentTitle.isEmpty()
        ? QString::fromStdString(identity.explanation)
        : QStringLiteral("文件名与内容摘要分别展示；摘要不作为同步身份，关联未核验。");
}
inline QString record_display_label(const DiffRecord& record) {
    QString label = QString::fromUtf8(tavern_display_group_label(record.displayGroup)) +
        QStringLiteral(" · ") + record.displayName;
    if (!record.contentTitle.isEmpty()) label += QStringLiteral(" · ") + record.contentTitle;
    if (!record.displayContext.isEmpty()) label += QStringLiteral(" · ") + record.displayContext;
    return label;
}

inline core::SyncAction record_effective_action(const DiffRecord& record) {
    core::PlanEntry entry;
    entry.judgement.action = record.action;
    entry.judgement.local_change = record.localChange;
    entry.judgement.remote_change = record.remoteChange;
    entry.decision = record.decision;
    return core::effective_action(entry);
}

// Converts one engine preview item into a table row. This is transport only: the
// action, direction, decision, change kinds and reason code are produced by the
// shared core and are copied unchanged, so the interface never re-judges a file.
//
// The conversion is inline because two layers need it: the sync controller runs
// the engine in the Qt Core only support library, while the table model lives in
// the application target. An out of line definition in diff_model.cpp would leave
// the support library (and every test that links it) with an unresolved symbol.
inline DiffRecord record_from_session_item(const SyncItem& item) {
    DiffRecord record;
    record.path = QString::fromStdString(item.path);
    record.contentKind = classify_tavern_content(item.path);
    const auto summaryText = [](const TavernObjectSummary& summary) {
        const QString detail = QString::fromStdString(summary.detail);
        return summary.title.empty() ? detail : QString::fromStdString(summary.title) + QStringLiteral("\n") + detail;
    };
    record.localContentSummary = summaryText(item.local_summary);
    record.remoteContentSummary = summaryText(item.remote_summary);
    if (item.local_summary.recognized && item.remote_summary.recognized &&
        item.local_summary.title == item.remote_summary.title) {
        record.contentTitle = QString::fromStdString(item.local_summary.title);
    } else {
        QStringList titles;
        if (item.local_summary.recognized) titles.append(QStringLiteral("本机 ") + QString::fromStdString(item.local_summary.title));
        if (item.remote_summary.recognized) titles.append(QStringLiteral("另一端 ") + QString::fromStdString(item.remote_summary.title));
        record.contentTitle = titles.join(QStringLiteral(" / "));
    }
    populate_display_identity(record);
    record.action = item.judgement.action;
    record.direction = item.judgement.direction;
    record.decision = item.entry.decision;
    record.localChange = item.judgement.local_change;
    record.remoteChange = item.judgement.remote_change;
    // A conflict stays decidable after it was resolved, so the user can change the
    // choice again; a confirmed row that needs no choice keeps requiresDecision
    // false and therefore shows the placeholder in the decision column.
    record.requiresDecision = !item.managed_program &&
        (item.judgement.requires_decision || core::is_conflict(item.entry) ||
         item.judgement.action == core::SyncAction::kPropagateDeleteToLocal ||
         item.judgement.action == core::SyncAction::kPropagateDeleteToRemote);
    record.executable = core::is_executable(item.entry) && !item.changed_since_preview &&
                        !item.managed_program;
    // Mirrors the engine's own re-check state: a changed item is no longer part of
    // the executable plan and has to be previewed again.
    record.needsRecheck = item.changed_since_preview;
    record.managedProgram = item.managed_program;

    if (item.states.local.is_present()) {
        record.localSize = static_cast<qint64>(item.states.local.content.size_bytes);
        record.localMtimeMs = item.states.local.content.has_mtime()
                                  ? static_cast<qint64>(item.states.local.content.mtime_ns / 1000000ull)
                                  : 0;
        record.localDigest = QString::fromStdString(item.states.local.content.digest.hex);
    }
    if (item.states.remote.is_present()) {
        record.remoteSize = static_cast<qint64>(item.states.remote.content.size_bytes);
        record.remoteMtimeMs = item.states.remote.content.has_mtime()
                                   ? static_cast<qint64>(item.states.remote.content.mtime_ns / 1000000ull)
                                   : 0;
        record.remoteDigest = QString::fromStdString(item.states.remote.content.digest.hex);
    }

    record.reasonCode = QString::fromStdString(item.judgement.reason_code);
    // The engine's own explanation of a re-check finding, shown with the row.
    record.note = QString::fromStdString(item.change_detail);
    return record;
}

// Converts a whole preview. The order of the session items is kept, so a row
// index maps to the same path the controller will execute.
inline QVector<DiffRecord> records_from_session(const SyncSession& session) {
    QVector<DiffRecord> records;
    records.reserve(static_cast<int>(session.items.size()));
    for (const SyncItem& item : session.items) {
        records.append(record_from_session_item(item));
    }
    return records;
}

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
    // Leaves both model and supplied records untouched on failure for reset fallback.
    bool updateRecordsInPlace(QVector<DiffRecord>&& records);
    void clearRecords();
    // Replaces one row in place. A decision or a re-verification changes a single
    // row, so the table keeps its scroll position and its selection.
    void setRecord(int row, const DiffRecord& record);
    int rowForPath(const QString& path) const;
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

    void setDisplayGroupFilter(int group);
    void setActionFilter(int filter);
    int actionFilter() const { return m_actionFilter; }
    void setDirectionFilter(int direction);
    void setSearchText(const QString& text);
    void setConflictsOnly(bool conflictsOnly);

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;

private:
    int m_displayGroup = -1;
    int m_actionFilter = DiffTableModel::kFilterAll;
    int m_directionFilter = 0;
    bool m_conflictsOnly = false;
    QString m_search;
};

}  // namespace stsync::desktop
