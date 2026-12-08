#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include "engine/profile.hpp"
#include "pages/page.hpp"
#include "runtime/sync_controller.hpp"
#include "sync/diff_model.hpp"
#include "sync/paired_sync_view_state.hpp"
#include "sync/sync_detail_panel.hpp"

class QComboBox;
class QDialog;
class QGridLayout;
class QLabel;
class QLineEdit;
class QProgressBar;
class QScrollArea;
class QStackedWidget;
class QTableView;

namespace stsync::desktop {
class NativeConnectionDialog;
class NativeConnectionCoordinator;
class TavernRunner;

// Sync workspace: device and scope strip, status filters, difference table,
// file detail region and the batch decision bar.
//
// The page owns no engine state. It drives the SyncController (scan, preview,
// decisions, pre-execution verification, execution, cancellation) and shows the
// records the controller published, so what the table displays and what the
// engine would run can never drift apart. Panels for scan problems, excluded
// paths, changed-since-preview items, execution results and recovery notes appear
// only when they carry something.
class SyncPage : public Page {
    Q_OBJECT

public:
    explicit SyncPage(QWidget* parent = nullptr);

    QString pageTitle() const override { return QString(); }
    QString pageSubtitle() const override;
    QString pageKey() const override { return QStringLiteral("sync"); }
    QWidget* primaryAction() override;
    bool primaryActionInContent() const override { return true; }
    QVector<QWidget*> secondaryActions() override;
    void activate() override;
    void setOnboardingReady(bool ready);
    void setDemoData(bool enabled) override;
    void showDirectoryComparison();
    void showOfflinePairedSyncPreview();
    void setPairedSyncHandlers(PairedSyncHandlers handlers);
    void setPairedSyncView(const PairedSyncViewState& state);
    void openPairedSyncDialog();

    DiffTableModel* model() const { return m_model; }
    DiffFilterProxy* proxy() const { return m_proxy; }
    QTableView* tableView() const { return m_table; }
    SyncDetailPanel* detailPanel() const { return m_detail; }
    bool demoLoaded() const { return m_demoMode && m_model->recordCount() > 0; }

    // Real business state: the controller runs the engine, the profile supplies
    // the scope, the mapping and the material space.
    void setController(SyncController* controller);
    SyncController* controller() const { return m_controller; }
    void setProfile(const Profile& profile);
    void setDeploymentRunner(TavernRunner* runner);
    void setConnectionCoordinator(NativeConnectionCoordinator* coordinator);
    const Profile& profile() const { return m_profile; }
    void setRecoveryNotes(const QStringList& notes);
    // Used by older desktop shell overlays; device state still comes from the coordinator.
    void setConnectionState(const QString& text, StatusPill::Tone tone);

    // Mapping and peer selection of the context strip.
    QString currentMappingId() const;
    void selectMappingById(const QString& mappingId);
    QString peerRoot() const;
    void setPeerRoot(const QString& path);
    bool skipPeer() const;
    QString nativeConnectionSummary() const;

    // The three actions the interface offers. They return false when the request
    // was refused (no mapping, no peer root, pending decisions, changed items).
    bool requestPreview();
    bool requestExecution();
    void cancelCurrentTask();

    // Decisions go through the controller so the engine plan follows the table.
    bool applyDecisionForPath(const QString& path, stsync::core::DecisionChoice choice);
    int applyBatchDecision(const QVector<int>& sourceRows, stsync::core::DecisionChoice choice);

    // State the check run reads instead of reaching into the widgets.
    QString progressText() const;
    QString issuesText() const;
    QString recheckText() const;
    bool recheckRequired() const { return m_recheckRequired; }
    QStringList changedPaths() const;
    QString resultSummaryText() const;
    QString resultDetailText() const;
    QStringList failedPaths() const { return m_lastFailedPaths; }
    QString recoveryText() const;
    bool resultVisible() const;
    bool recheckVisible() const;
    bool recoveryVisible() const;
    bool previewStale() const { return m_previewStale; }
    QStringList selectedPaths() const;
    // The source selection card, exposed so the check run can verify that the
    // mapping, peer and debug controls stay whole inside their own surface.
    QWidget* contextCard() const { return m_contextCard; }

    // Helpers used by the interactive check run.
    void selectRows(const QVector<int>& proxyRows);
    void openDetailForProxyRow(int proxyRow);
    int visibleRowCount() const;
    // Wraps the filter controls in whole blocks when the table is narrowed by
    // the detail panel, so no two controls overlap and the summary stays whole.
    void reflowFilterRow();

signals:
    void nativeConnectionChanged();
    void taskRequested(const QString& id, const QString& title, const QString& detail);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void refreshShownDetail();
    void ensureNativeConnection();
    QWidget* buildHomeView();
    void refreshPairedDevices();
    void refreshPairedSyncView();
    void refreshPairedSyncAction();
    void dispatchPairedSyncAction();
    void rebuildPairedSyncConflicts();
    QWidget* buildSecondaryView(const QString& title, Button** back);
    void showView(QWidget* view, QWidget* focus = nullptr);
    void updateProgressVisibility();
    QWidget* buildContextStrip();
    QWidget* buildFilterRow();
    QWidget* buildProgressRow();
    QWidget* buildIssuesCard();
    QWidget* buildRecheckCard();
    QWidget* buildResultCard();
    QWidget* buildRecoveryCard();
    QWidget* buildTableArea();
    QWidget* buildBulkBar();

    void applyFilters();
    void refreshSummary();
    struct SelectionSummary {
        qsizetype count = 0;
        int firstProxyRow = -1;
    };
    SelectionSummary selectionSummary() const;
    void refreshSelection();
    void openDetailForCurrent();
    void applyDecisionToSelection(stsync::core::DecisionChoice choice);
    void startScan();
    void runExecution();
    int scaledRowHeight() const;

    // Controller state changes.
    void updateBusyUi(bool busy);
    void applyControllerRecords(bool preserveRows = false);
    void updateRowFromController(const QString& path);
    void showIssues(const QStringList& problems, const QStringList& exclusions);
    void showRecheck(const QStringList& paths);
    void clearRecheck();
    void showResult(const SyncExecuteSummary& summary);
    void showMessage(const QString& message, StatusPill::Tone tone);
    void rebuildMappingSelector();
    void refreshScopeLabels();
    void updateScopeChips();
    void updateScopeElide();
    // Re-applies the column's required height after a state card appears or
    // disappears: the scroll area keeps a stale content size otherwise, and the
    // column layout would then squeeze a card below the height of its own text.
    void refreshColumnGeometry();
    void setProgress(const QString& text);
    SyncPreviewRequest previewRequest() const;
    SyncExecuteRequest executeRequest() const;
    const ProfileMapping* currentMapping() const;
    QVector<DiffRecord> controllerRecords() const;
    bool canPreview() const;
    bool canExecute() const;

    DiffTableModel* m_model = nullptr;
    DiffFilterProxy* m_proxy = nullptr;
    QTableView* m_table = nullptr;
    SyncDetailPanel* m_detail = nullptr;
    EmptyState* m_empty = nullptr;
    QWidget* m_tableArea = nullptr;
    QWidget* m_contextCard = nullptr;
    QWidget* m_contextDetails = nullptr;
    Button* m_contextToggle = nullptr;
    StatusPill* m_deviceChip = nullptr;
    StatusPill* m_scopeChip = nullptr;
    QWidget* m_leftColumn = nullptr;
    QScrollArea* m_leftScroll = nullptr;

    QComboBox* m_displayGroupFilter = nullptr;
    SegmentedControl* m_statusFilter = nullptr;
    SegmentedControl* m_directionFilter = nullptr;
    QWidget* m_filterRow = nullptr;
    QGridLayout* m_filterGrid = nullptr;
    QLineEdit* m_searchEdit = nullptr;
    Label* m_countLabel = nullptr;
    Label* m_localScopeLabel = nullptr;
    Label* m_peerScopeLabel = nullptr;
    QString m_localScopeText;
    QString m_peerScopeText;
    Label* m_deviceLabel = nullptr;
    QComboBox* m_mappingCombo = nullptr;
    QLineEdit* m_peerEdit = nullptr;
    Switch* m_skipPeerSwitch = nullptr;
    StatusPill* m_connectionPill = nullptr;
    StatusPill* m_demoPill = nullptr;
    StatusPill* m_previewPill = nullptr;
    Label* m_bulkLabel = nullptr;
    QWidget* m_bulkBar = nullptr;
    Button* m_setupButton = nullptr;
    Button* m_scanButton = nullptr;
    Button* m_executeButton = nullptr;
    QStackedWidget* m_views = nullptr;
    QWidget* m_homeView = nullptr;
    QWidget* m_comparisonView = nullptr;
    QWidget* m_legacyView = nullptr;
    Button* m_comparisonEntry = nullptr;
    Button* m_comparisonBack = nullptr;
    Button* m_legacyEntry = nullptr;
    Label* m_homeDeviceLabel = nullptr;
    QWidget* m_homeDeviceCard = nullptr;
    Button* m_pairedDevicesToggle = nullptr;
    QWidget* m_pairedDevicesCard = nullptr;
    QVBoxLayout* m_pairedDevicesLayout = nullptr;
    QWidget* m_offlinePairedSyncPreview = nullptr;
    QWidget* m_livePairedSyncView = nullptr;
    Label* m_pairedSyncStatus = nullptr;
    QWidget* m_pairedSyncConflicts = nullptr;
    Button* m_pairedSyncAction = nullptr;
    Button* m_pairedSyncCloseButton = nullptr;
    Button* m_pairedSyncCancel = nullptr;
    QHBoxLayout* m_pairedSyncFooterLayout = nullptr;
    PairedSyncViewState m_pairedSyncState;
    PairedSyncHandlers m_pairedSyncHandlers;
    QHash<QString, bool> m_pairedSyncChoices;
    bool m_pairedSyncDispatching = false;
    Button* m_legacyButton = nullptr;
    Button* m_nativeButton = nullptr;
    NativeConnectionDialog* m_nativeDialog = nullptr;
    NativeConnectionCoordinator* m_connections = nullptr;
    TavernRunner* m_runner{nullptr};

    QWidget* m_progressRow = nullptr;
    Label* m_progressLabel = nullptr;
    Button* m_progressCancel = nullptr;
    QWidget* m_pairedSyncSteps = nullptr;
    QVector<QLabel*> m_pairedSyncStepLabels;
    StatusPill* m_pairedSyncPill = nullptr;
    QProgressBar* m_pairedSyncProgress = nullptr;
    QDialog* m_pairedSyncDialog = nullptr;
    Label* m_pairedSyncDialogSubtitle = nullptr;
    StatusPill* m_pairedSyncDialogPill = nullptr;
    Label* m_pairedSyncDialogStatus = nullptr;
    QWidget* m_pairedSyncDialogHelp = nullptr;
    Button* m_pairedSyncOpenButton = nullptr;

    QWidget* m_issuesCard = nullptr;
    Label* m_issuesTitle = nullptr;
    SelectableText* m_issuesText = nullptr;

    QWidget* m_recheckCard = nullptr;
    Label* m_recheckTitle = nullptr;
    SelectableText* m_recheckText = nullptr;
    Button* m_recheckButton = nullptr;

    QWidget* m_resultCard = nullptr;
    Label* m_resultTitle = nullptr;
    SelectableText* m_resultText = nullptr;

    QWidget* m_recoveryCard = nullptr;
    Label* m_recoveryTitle = nullptr;
    SelectableText* m_recoveryText = nullptr;

    SyncController* m_controller = nullptr;
    Profile m_profile;
    bool m_demoMode = false;
    bool m_realPreviewLoaded = false;
    bool m_previewStale = false;
    std::uint64_t m_contextRevision{0};
    std::uint64_t m_previewContextRevision{0};
    bool m_recheckRequired = false;
    QStringList m_lastFailedPaths;
    QStringList m_recoveryNotes;
    QString m_resultSummaryText;
    QString m_lastMessage;
    StatusPill::Tone m_lastMessageTone = StatusPill::Tone::kNeutral;
    QString m_progressText;
};

}  // namespace stsync::desktop
