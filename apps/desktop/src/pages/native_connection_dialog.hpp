#pragma once

#include <QDialog>
#include <QFutureWatcher>
#include <QTimer>
#include <QVector>
#include <memory>
#include "engine/profile.hpp"
#include "runtime/native_discovery.hpp"
#include "runtime/native_session.hpp"
#include "runtime/native_share.hpp"
#include "runtime/native_task_store.hpp"

class QLineEdit;
class QLabel;
class QListWidget;
class QProgressBar;
class QSpinBox;
class QThread;

namespace stsync::desktop {
class Button;
class StatusPill;
class Card;
class TavernRunner;
class TaskController;
class NativeConnectionDialog : public QDialog {
    Q_OBJECT
    friend struct NativeReceiveWindowTestAccess;
    friend struct NativeConnectionDisplayTestAccess;
public:
    NativeConnectionDialog(QString identity_path, QWidget* parent = nullptr);
    ~NativeConnectionDialog() override;
    bool prepare_identity();
    bool connect_node();
    void setReceiveDestination(const QString& path);
    QVector<NativeTaskRecord> latestVerifiedReceivedTasks() const;
    bool operationBusy() const;
    bool beginReceiveLease(quint64 generation, const QString& destination, QString* error);
    void finishReceiveLease(quint64 generation, bool cancelled);
    quint64 receiveLeaseGeneration() const { return m_receiveLeaseGeneration; }
    QString receiveDestination() const { return m_destination; }
    bool preparing() const { return m_worker != nullptr; }
    bool authenticated() const;
    // Application owner entry, not a second user-facing connection or an
    // independent socket. Caller must reserve the transfer while using it.
    NativeSession* pairedSyncSession() const;
    NativeSession* authenticatedSession() const;
    void holdPairedSyncStage(bool hold) { m_paired_stage_active = hold; }
    QString status_text() const;
    QString connection_diagnostic() const;
    void disconnect_node();
    void setSwitchMode(bool switching);
    void beginApplicationExit();
    bool applicationExitReady() const;
    void resumeAfterCancelledExit();
    void done(int result) override;
    void setTaskController(TaskController* tasks);
    void invalidateCaptureAuthorization();
    void setDeploymentContext(const Profile& profile, TavernRunner* runner);
    QString connection_summary() const { return m_summary; }
    QString device_name() const;
    void rename_device();
    void rename_peer(const QString& peerId);
    void remove_paired_peer(const QString& peerId, const QString& displayName);
    void open_file_transfer_for_peer(const QString& peerId);

    // §14 serve side and cross-device task query, exposed for the check run.
    // Explicit local job only; never called by a peer message or auto-connect.
    bool startLocalCompleteCapture(TaskController& tasks, const QString& user,
        const stsync::protocol::BootstrapMessage& prepare,
        std::function<void(bool, const QString&)> completion, QString* error);
    void cancelLocalCompleteCapture(const QString& job);
    bool grant_share(const QString& path);
    bool stop_sharing();
    void query_remote_tasks();
    bool share_active() const;
    QString share_status_text() const;
    bool task_query_pending() const;
    QString task_query_error() const;
    int remote_task_count() const;
signals:
    void sessionAuthorityChanged();
    void connectionStateChanged(const QString& summary);
    void receiveLeaseFinished(quint64 generation, const QVector<NativeTaskRecord>& records, bool cancelled);
protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
private:
    // Immutable for this dialog: no discovery or non-loopback native transport.
    const bool m_loopbackOnly{qEnvironmentVariable("STSYNC_NATIVE_LOOPBACK_ONLY") == QStringLiteral("1")};
    bool startDiscovery();
    bool connectionTargetAllowed() const;
    struct StoreDisplaySnapshot {
        quint64 generation{0};
        QString target_peer;
        QString share_peer;
        NativeTaskDisplaySnapshot tasks;
    };
    bool authorizeRemoteBootstrap(const stsync::protocol::BootstrapMessage& prepare, QString* error);
    void refresh();
    void maintainConnection();
    void refreshDisplay();
    enum class ViewStage { kNone, kDeviceList, kConfirmCode, kConnected };
    void transitionToStage(ViewStage nextStage);
    void updateCandidateRowStates(bool connecting, bool retrying);
    void requestDisplaySnapshot();
    void invalidateDisplaySnapshot();
    void syncDisplayContext();
    void completeReceiveLeaseIfDrained();
    QVector<NativeTaskRecord> receiveLeaseRecords() const;
    QString ordinaryReceiveDestination(const QString& authenticatedPeer) const;
    void refreshShareSection(const NativeShareMapping& mapping, bool granted);
    void applyRemoteTasks();
    void refreshStagedTasks();
    void ensureDefaultTavernShare();
    void applyDialogChromeStyle();
    void receive_next_batch_file();
    void advance_batch_receive();
    void begin_connection();
    void select_saved_peer(const QString& id);
    void remove_peer(QString id, QString displayName);
    quint64 m_receiveLeaseGeneration{0};
    bool m_receiveLeaseFinishing{false};
    bool m_receiveLeaseCancelled{false};
    bool m_deploymentActive{false};
    bool m_paired_stage_active{false};
    QString m_receiveLeaseRoot;
    Qt::WindowModality m_previousModality{Qt::NonModal};
    Button* m_closeButton = nullptr;
    Button* m_chooseDestination = nullptr;
    bool m_applicationClosing{false};
    bool m_discoveryBeforeExit{false};
    bool m_connectionBeforeExit{false};
    QString m_path;
    NativeIdentity m_identity;
    NativeDiscovery m_discovery;
    std::unique_ptr<QSslSocket> m_socket;
    NativeSession* m_session{nullptr};
    QThread* m_worker{nullptr};
    QTimer m_timer; // Connection maintenance keeps running while hidden.
    QTimer m_displayTimer;
    QFutureWatcher<StoreDisplaySnapshot> m_displayWatcher;
    StoreDisplaySnapshot m_displaySnapshot;
    quint64 m_displayGeneration{0};
    QString m_displayTargetPeer, m_displaySharePeer;
    bool m_displayInFlight{false}, m_displayPending{false};
    QString m_statusText;
    QLineEdit* m_host;
    QLineEdit* m_pin;
    QSpinBox* m_port;
    QLabel* m_local;
    QLabel* m_peer;
    QLabel* m_status;
    QListWidget* m_candidates;
    Button* m_prepare;
    Button* m_discover;
    Button* m_connect;
    Button* m_confirm;
    Button* m_reject;
    Button* m_disconnect;
    Button* m_remove;
    QLabel* m_step_label;
    QLabel* m_headerTitle = nullptr;
    QProgressBar* m_connectProgress = nullptr;
    QLabel* m_device_info;
    StatusPill* m_authorization;
    QProgressBar* m_receive_progress;
    QLabel* m_code;
    QLabel* m_diagnostics;
    QWidget* m_deviceCard = nullptr;
    QWidget* m_manualBox = nullptr;
    QWidget* m_inlineStatusRow = nullptr;
    QLabel* m_inlineStatusLabel = nullptr;
    QWidget* m_confirmCard = nullptr;
    QWidget* m_connectedCard = nullptr;
    QLabel* m_connectedSummary = nullptr;
    Button* m_transferToggle = nullptr;
    QWidget* m_transferPanel = nullptr;
    ViewStage m_viewStage = ViewStage::kNone;
    QString m_activeCandidateKey;
    QString m_failedCandidateKey;
    QString m_failedCandidateMessage;

    // §14 serve side: share records, the shared source and task records are
    // owned by the dialog and attached to the live session only.
    std::shared_ptr<NativeShareStore> m_shares;
    std::unique_ptr<NativeTaskStore> m_tasks;
    NativeShareSource m_share_source;
    QLabel* m_share_status = nullptr;
    QLabel* m_share_detail = nullptr;
    QLabel* m_share_progress_label = nullptr;
    QLabel* m_share_result = nullptr;
    QProgressBar* m_share_progress = nullptr;
    Button* m_share_choose = nullptr;
    Button* m_share_stop = nullptr;
    Button* m_query_tasks = nullptr;
    QListWidget* m_remote_tasks = nullptr;
    QLabel* m_remote_tasks_empty = nullptr;
    QWidget* m_staged_card = nullptr;
    QLabel* m_staged_status = nullptr;
    QListWidget* m_staged_tasks = nullptr;
    Button* m_deploy_received = nullptr;
    QString m_staged_fingerprint;
    Profile m_profile;
    TavernRunner* m_runner{nullptr};
    QPointer<TaskController> m_captureTasks;
    quint64 m_captureContextRevision{0};
    QPointer<QDialog> m_capturePrompt;
    bool m_captureAuthorizing{false};
    QString m_share_event;
    QString m_share_error;
    bool m_share_completed{false};
    bool m_query_was_pending{false};
    bool m_task_list_loaded{false};
    QWidget* m_advanced;
    QWidget* m_files;
    QListWidget* m_file_list;
    QLabel* m_file_status;
    Button* m_read_files;
    Button* m_select_all_files;
    Button* m_receive_file;
    QVector<int> m_receive_queue;
    int m_receive_queue_cursor{0};
    int m_receive_queue_completed{0};
    int m_receive_queue_failed{0};
    int m_receive_current_index{-1};
    bool m_batch_receiving{false};
    bool m_batch_waiting_file{false};
    bool m_batch_incomplete{false};
    QString m_destination;
    QString m_forced_destination;
    QString m_summary;
    QString m_batch_result;
    bool m_list_loaded{false};
    QString m_target_peer, m_service, m_diagnostic;
    qint64 m_retry_at{0};
    int m_retries{0};
    bool m_reconnect{false}, m_saved{false};
    QString m_report;
    qint64 m_last_ping{0};
    bool m_confirmed{false};
    bool m_disconnect_pending{false}, m_connect_after_drain{false}, m_done_after_drain{false};
    int m_done_result{0};
};
}  // namespace stsync::desktop
