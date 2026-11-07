#include "sync/diff_model.hpp"

#include <QDateTime>
#include <QFont>
#include <QLocale>
#include <QSet>

#include "app/theme.hpp"

using stsync::core::ChangeKind;
using stsync::core::DecisionChoice;
using stsync::core::SyncAction;
using stsync::core::SyncDirection;

namespace stsync::desktop {

QString describeAction(SyncAction action) {
    switch (action) {
        case SyncAction::kConfirmIdentical:
            return QStringLiteral("内容一致");
        case SyncAction::kConfirmDeletion:
            return QStringLiteral("确认删除");
        case SyncAction::kCopyLocalToRemote:
            return QStringLiteral("推送本机");
        case SyncAction::kCopyRemoteToLocal:
            return QStringLiteral("拉取另一端");
        case SyncAction::kPropagateDeleteToRemote:
            return QStringLiteral("删除另一端副本");
        case SyncAction::kPropagateDeleteToLocal:
            return QStringLiteral("删除本机副本");
        case SyncAction::kConflictContent:
            return QStringLiteral("内容冲突");
        case SyncAction::kConflictSameName:
            return QStringLiteral("同名新增冲突");
        case SyncAction::kConflictDeleteModify:
            return QStringLiteral("删除与修改冲突");
        case SyncAction::kNone:
        default:
            return QStringLiteral("未处理");
    }
}

QString describeDirection(SyncDirection direction) {
    switch (direction) {
        case SyncDirection::kToRemote:
            return QStringLiteral("本机 → 另一端");
        case SyncDirection::kToLocal:
            return QStringLiteral("另一端 → 本机");
        case SyncDirection::kBoth:
            return QStringLiteral("两端");
        case SyncDirection::kNone:
        default:
            return QStringLiteral("—");
    }
}

QString describeDecision(DecisionChoice choice) {
    switch (choice) {
        case DecisionChoice::kKeepLocal:
            return QStringLiteral("保留本机");
        case DecisionChoice::kKeepRemote:
            return QStringLiteral("保留另一端");
        case DecisionChoice::kKeepBothRenamed:
            return QStringLiteral("两者保留（重命名）");
        case DecisionChoice::kSkip:
            return QStringLiteral("跳过");
        case DecisionChoice::kUnresolved:
        default:
            return QStringLiteral("待裁决");
    }
}

QString decisionText(const DiffRecord& record) {
    // Only rows that ask for a decision may be described as pending; everything
    // else shows a placeholder, so this text agrees with the conflict and
    // pending counters in the summary wherever it is shown.
    if (record.decision == DecisionChoice::kSkip) return QStringLiteral("暂缓，不推进共识");
    const auto action = record_effective_action(record);
    if (action == SyncAction::kPropagateDeleteToLocal) return QStringLiteral("将删除本机副本（先回收）");
    if (action == SyncAction::kPropagateDeleteToRemote) return QStringLiteral("将删除另一端副本（先回收）");
    if (record.decision != DecisionChoice::kUnresolved) {
        return describeDecision(record.decision);
    }
    return record.requiresDecision ? QStringLiteral("待裁决") : QStringLiteral("—");
}

QString describeChange(ChangeKind change) {
    switch (change) {
        case ChangeKind::kUnchanged:
            return QStringLiteral("未变化");
        case ChangeKind::kAdded:
            return QStringLiteral("新增");
        case ChangeKind::kModified:
            return QStringLiteral("修改");
        case ChangeKind::kDeleted:
            return QStringLiteral("删除");
        case ChangeKind::kUnknown:
        default:
            return QStringLiteral("未知");
    }
}

bool isConflictAction(SyncAction action) {
    return action == SyncAction::kConflictContent || action == SyncAction::kConflictSameName ||
           action == SyncAction::kConflictDeleteModify;
}

Icon iconForAction(SyncAction action) {
    switch (action) {
        case SyncAction::kConfirmIdentical:
            return Icon::kCheck;
        case SyncAction::kConfirmDeletion:
            return Icon::kTrash;
        case SyncAction::kCopyLocalToRemote:
            return Icon::kArrowRight;
        case SyncAction::kCopyRemoteToLocal:
            return Icon::kDownload;
        case SyncAction::kPropagateDeleteToRemote:
        case SyncAction::kPropagateDeleteToLocal:
            return Icon::kTrash;
        case SyncAction::kConflictContent:
        case SyncAction::kConflictSameName:
        case SyncAction::kConflictDeleteModify:
            return Icon::kAlert;
        case SyncAction::kNone:
        default:
            return Icon::kInfo;
    }
}

QString formatBytes(qint64 bytes) {
    if (bytes < 0) {
        return QStringLiteral("—");
    }
    const double value = static_cast<double>(bytes);
    if (value < 1024.0) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    if (value < 1024.0 * 1024.0) {
        return QStringLiteral("%1 KB").arg(value / 1024.0, 0, 'f', 1);
    }
    if (value < 1024.0 * 1024.0 * 1024.0) {
        return QStringLiteral("%1 MB").arg(value / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 GB").arg(value / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString formatTimestamp(qint64 mtimeMs) {
    if (mtimeMs <= 0) {
        return QStringLiteral("—");
    }
    return QDateTime::fromMSecsSinceEpoch(mtimeMs).toString(QStringLiteral("MM-dd HH:mm:ss"));
}

DiffTableModel::DiffTableModel(QObject* parent) : QAbstractTableModel(parent) {}

void DiffTableModel::setRecords(QVector<DiffRecord> records) {
    beginResetModel();
    for (auto& record : records) populate_display_identity(record);
    m_records = std::move(records);
    endResetModel();
    emit summaryChanged();
}

bool DiffTableModel::updateRecordsInPlace(QVector<DiffRecord>&& records) {
    if (records.size() != m_records.size()) return false;
    QSet<QString> paths;
    paths.reserve(records.size());
    for (qsizetype row = 0; row < records.size(); ++row) {
        const auto& path = records[row].path;
        if (path != m_records[row].path || paths.contains(path)) return false;
        paths.insert(path);
    }
    // Stable, unique source rows let Qt preserve selection through proxy sorting
    // and filtering. Recompute identity just as the general reset path does.
    for (auto& record : records) populate_display_identity(record);
    m_records = std::move(records);
    if (!m_records.isEmpty())
        emit dataChanged(index(0, 0), index(m_records.size() - 1, kColumnCount - 1));
    emit summaryChanged();
    return true;
}

int DiffTableModel::rowForPath(const QString& path) const {
    int found = -1;
    for (int row = 0; row < m_records.size(); ++row) {
        if (m_records[row].path != path) continue;
        if (found >= 0) return -1; // An ambiguous identity must never select a target.
        found = row;
    }
    return found;
}

void DiffTableModel::clearRecords() {
    beginResetModel();
    m_records.clear();
    endResetModel();
    emit summaryChanged();
}

void DiffTableModel::setRecord(int row, const DiffRecord& record) {
    if (row < 0 || row >= m_records.size()) {
        return;
    }
    m_records[row] = record;
    populate_display_identity(m_records[row]);
    emit dataChanged(index(row, 0), index(row, kColumnCount - 1));
    emit summaryChanged();
}

int DiffTableModel::rowCount(const QModelIndex& parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return m_records.size();
}

int DiffTableModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : kColumnCount;
}

QVariant DiffTableModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_records.size()) {
        return {};
    }
    const DiffRecord& record = m_records.at(index.row());
    const Theme& theme = Theme::instance();
    const ThemeTokens& tokens = theme.tokens();

    switch (role) {
        case Qt::DisplayRole:
            switch (index.column()) {
                case kPath:
                    return record_display_label(record);
                case kStatus:
                    return describeAction(record.action);
                case kDirection:
                    return describeDirection(record.direction);
                case kLocal:
                    return QStringLiteral("%1 · %2")
                        .arg(formatBytes(record.localSize), formatTimestamp(record.localMtimeMs));
                case kRemote:
                    return QStringLiteral("%1 · %2")
                        .arg(formatBytes(record.remoteSize), formatTimestamp(record.remoteMtimeMs));
                case kDecision:
                default:
                    return decisionText(record);
            }
        case Qt::DecorationRole:
            if (index.column() == kStatus) {
                QColor color = tokens.textSecondary;
                if (isConflictAction(record.action)) {
                    color = record.decision == DecisionChoice::kUnresolved ? tokens.danger
                                                                          : tokens.warning;
                } else if (record.action == SyncAction::kConfirmIdentical) {
                    color = tokens.success;
                } else if (record.action == SyncAction::kCopyLocalToRemote ||
                           record.action == SyncAction::kCopyRemoteToLocal) {
                    color = tokens.accent;
                }
                return themedIcon(iconForAction(record.action), tokens.iconMd, color);
            }
            break;
        case Qt::ForegroundRole:
            if (index.column() == kStatus) {
                if (isConflictAction(record.action) &&
                    record.decision == DecisionChoice::kUnresolved) {
                    return QBrush(tokens.danger);
                }
            } else if (index.column() == kDecision) {
                if (record.decision == DecisionChoice::kUnresolved && record.requiresDecision) {
                    return QBrush(tokens.warning);
                }
                if (record.decision != DecisionChoice::kUnresolved) {
                    return QBrush(tokens.success);
                }
                return QBrush(tokens.textSecondary);
            } else if (index.column() == kDirection) {
                return QBrush(tokens.textSecondary);
            } else if (index.column() == kLocal || index.column() == kRemote) {
                return QBrush(tokens.textSecondary);
            }
            return QBrush(tokens.textPrimary);
        case Qt::FontRole:
            if (index.column() == kPath) {
                return theme.fontBody();
            }
            if (index.column() == kLocal || index.column() == kRemote) {
                return theme.fontCaption();
            }
            return theme.fontBody();
        case Qt::TextAlignmentRole:
            if (index.column() == kDirection || index.column() == kDecision) {
                return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
            }
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        case Qt::ToolTipRole: {
            QString tip = QStringLiteral("%1\n%2\n状态：%3\n方向：%4\n完整路径与校验摘要请打开详情。")
                .arg(record_display_label(record), record.displayExplanation,
                     decisionText(record), describeDirection(record.direction));
            tip += QStringLiteral("\n文件位置（区分同名文件）：%1").arg(record.path);
            if (!record.localContentSummary.isEmpty()) tip += QStringLiteral("\n本机：") + record.localContentSummary;
            if (!record.remoteContentSummary.isEmpty()) tip += QStringLiteral("\n另一端：") + record.remoteContentSummary;
            if (!record.note.isEmpty()) {
                tip += QStringLiteral("\n说明：%1").arg(record.note);
            }
            if (record.managedProgram) {
                tip += QStringLiteral("\n受管理程序内容：按版本对齐，不作为普通资料同步。");
            }
            if (record.needsRecheck) {
                tip += QStringLiteral("\n执行前复核发现变化：需要重新预览后再执行。");
            }
            return QStringLiteral("<qt><p style=\"white-space:pre-wrap\">%1</p></qt>").arg(tip.toHtmlEscaped());
        }
        case Qt::AccessibleTextRole:
            return QStringLiteral("%1，%2，%3")
                .arg(record_display_label(record), describeAction(record.action), decisionText(record));
        default:
            break;
    }
    return {};
}

QVariant DiffTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
        return {};
    }
    switch (section) {
        case kPath:
            return QStringLiteral("资料名称（按类型分组）");
        case kStatus:
            return QStringLiteral("状态");
        case kDirection:
            return QStringLiteral("方向");
        case kLocal:
            return QStringLiteral("本机");
        case kRemote:
            return QStringLiteral("另一端");
        case kDecision:
            return QStringLiteral("裁决");
        default:
            return {};
    }
}

void DiffTableModel::setDecision(int row, DecisionChoice choice) {
    if (row < 0 || row >= m_records.size()) {
        return;
    }
    DiffRecord& record = m_records[row];
    if (!record.requiresDecision) {
        // Rows without a pending conflict have nothing to decide; a bulk action
        // must not turn them into decided rows.
        return;
    }
    if (record.decision == choice) {
        return;
    }
    record.decision = choice;
    emit dataChanged(index(row, kDecision), index(row, kDecision),
                     {Qt::DisplayRole, Qt::ForegroundRole});
    emit dataChanged(index(row, kStatus), index(row, kStatus),
                     {Qt::DecorationRole, Qt::ForegroundRole});
    emit summaryChanged();
}

void DiffTableModel::setDecisions(const QVector<int>& rows, DecisionChoice choice) {
    for (int row : rows) {
        setDecision(row, choice);
    }
}

int DiffTableModel::pendingDecisionCount() const {
    int pending = 0;
    for (const DiffRecord& record : m_records) {
        if (record.requiresDecision && record.decision == DecisionChoice::kUnresolved) {
            ++pending;
        }
    }
    return pending;
}

int DiffTableModel::conflictCount() const {
    int conflicts = 0;
    for (const DiffRecord& record : m_records) {
        if (isConflictAction(record.action)) {
            ++conflicts;
        }
    }
    return conflicts;
}

DiffFilterProxy::DiffFilterProxy(QObject* parent) : QSortFilterProxyModel(parent) {
    setDynamicSortFilter(true);
    setSortCaseSensitivity(Qt::CaseInsensitive);
}

void DiffFilterProxy::setDisplayGroupFilter(int group) {
    if (m_displayGroup == group) return;
    beginFilterChange();
    m_displayGroup = group;
    endFilterChange();
}

bool DiffFilterProxy::lessThan(const QModelIndex& left, const QModelIndex& right) const {
    const auto* model = qobject_cast<const DiffTableModel*>(sourceModel());
    if (model && left.column() == DiffTableModel::kPath) {
        const auto& a = model->record(left.row());
        const auto& b = model->record(right.row());
        if (a.displayGroup != b.displayGroup)
            return static_cast<int>(a.displayGroup) < static_cast<int>(b.displayGroup);
        const int names = QString::compare(a.displayName, b.displayName, Qt::CaseInsensitive);
        if (names != 0) return names < 0;
        return a.path < b.path; // Stable distinction between equal file names.
    }
    return QSortFilterProxyModel::lessThan(left, right);
}

void DiffFilterProxy::setActionFilter(int filter) {
    if (m_actionFilter == filter) {
        return;
    }
    beginFilterChange();
    m_actionFilter = filter;
    endFilterChange();
}

void DiffFilterProxy::setDirectionFilter(int direction) {
    if (m_directionFilter == direction) {
        return;
    }
    beginFilterChange();
    m_directionFilter = direction;
    endFilterChange();
}

void DiffFilterProxy::setSearchText(const QString& text) {
    if (m_search == text) {
        return;
    }
    beginFilterChange();
    m_search = text.trimmed();
    endFilterChange();
}

void DiffFilterProxy::setConflictsOnly(bool conflictsOnly) {
    if (m_conflictsOnly == conflictsOnly) {
        return;
    }
    beginFilterChange();
    m_conflictsOnly = conflictsOnly;
    endFilterChange();
}

bool DiffFilterProxy::filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const {
    Q_UNUSED(sourceParent);
    auto* model = qobject_cast<DiffTableModel*>(sourceModel());
    if (model == nullptr || sourceRow < 0 || sourceRow >= model->recordCount()) {
        return false;
    }
    const DiffRecord& record = model->record(sourceRow);

    if (m_displayGroup >= 0 && static_cast<int>(record.displayGroup) != m_displayGroup) return false;
    if (m_conflictsOnly && !isConflictAction(record.action)) {
        return false;
    }
    switch (m_actionFilter) {
        case DiffTableModel::kFilterPending:
            if (!(isConflictAction(record.action) &&
                  record.decision == DecisionChoice::kUnresolved)) {
                return false;
            }
            break;
        case DiffTableModel::kFilterPush:
            if (record.direction != SyncDirection::kToRemote &&
                record.direction != SyncDirection::kBoth) {
                return false;
            }
            break;
        case DiffTableModel::kFilterPull:
            if (record.direction != SyncDirection::kToLocal &&
                record.direction != SyncDirection::kBoth) {
                return false;
            }
            break;
        case DiffTableModel::kFilterDelete:
            if (record.action != SyncAction::kPropagateDeleteToLocal &&
                record.action != SyncAction::kPropagateDeleteToRemote &&
                record.action != SyncAction::kConfirmDeletion) {
                return false;
            }
            break;
        case DiffTableModel::kFilterIdentical:
            if (record.action != SyncAction::kConfirmIdentical) {
                return false;
            }
            break;
        case DiffTableModel::kFilterAll:
        default:
            break;
    }

    if (m_directionFilter > 0) {
        const int wanted = m_directionFilter - 1;  // 1: to remote, 2: to local, 3: both
        const bool matches = (wanted == 0 && record.direction == SyncDirection::kToRemote) ||
                             (wanted == 1 && record.direction == SyncDirection::kToLocal) ||
                             (wanted == 2 && record.direction == SyncDirection::kBoth);
        if (!matches) {
            return false;
        }
    }

    if (!m_search.isEmpty() && !record.path.contains(m_search, Qt::CaseInsensitive) &&
        !record_display_label(record).contains(m_search, Qt::CaseInsensitive)) {
        return false;
    }
    return true;
}

}  // namespace stsync::desktop
