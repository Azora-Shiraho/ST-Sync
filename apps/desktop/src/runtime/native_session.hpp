#pragma once

#include <QByteArray>
#include <QObject>
#include <QStringList>
#include <QSslSocket>
#include <QTimer>
#include <QPointer>
#include <QVector>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <string_view>
#include "runtime/native_identity.hpp"
#include "runtime/native_receive_worker.hpp"
#include "runtime/native_share.hpp"
#include "runtime/native_bootstrap.hpp"
#include "stsync/protocol/bootstrap.hpp"
#include "runtime/native_task_store.hpp"
#include "stsync/protocol/messages.hpp"
#include "stsync/protocol/paired_sync.hpp"
#include "stsync/protocol/paired_whole.hpp"
#include "stsync/protocol/paired_file.hpp"
#include "stsync/core/sha256.hpp"

namespace stsync::desktop {
class ManagedLiveSourceHold;
class TavernRunner;
class TaskController;

// Authenticated control and read-to-staging session. Deployment stays unavailable.
// The caller owns the socket and starts TLS after constructing this object.
//
// The same session can carry both directions defined by the protocol:
//   * §13 read side: this node requests the phone's authorized directory and
//     receives file chunks into an isolated staging area.
//   * §14 serve side: this node answers the phone's manifest_request and
//     file_request from a locally authorized share, chunk by chunk, and records
//     the resulting tasks for task.query.
class NativeSession : public QObject {
    friend struct NativeSessionTestAccess;
    friend struct NativeStoreRaceTestAccess;
    friend struct NativeReceiveWindowTestAccess;
    friend struct BootstrapSourceBridgeTestAccess;
public:
    enum class State { Connecting, AwaitingConfirmation, Ready, Closed, Failed };
    NativeSession(QSslSocket& socket, const QString& identity_path,
                  const QString& expected_fingerprint, bool initiator, QObject* parent = nullptr);
    ~NativeSession() override;
    void confirm_pairing(bool accepted);
    bool ping();
    State state() const { return m_state; }
    QString error() const { return m_error; }
    QString peer_id() const { return native_device_id(m_socket.peerCertificate()); }
    int pong_count() const { return m_pongs; }
    QString confirmation_code() const;
    bool trusted_peer() const { return m_local_confirmed; }
    bool request_manifest();
    bool can_read_files() const { return !m_bootstrap_live_hold && m_state == State::Ready && m_remote_capabilities.has("file.read.manifest") && m_remote_capabilities.has("file.read.content"); }
    // True means preparation was queued; file_busy remains true until the
    // worker drains. Observe received_path/transfer_error for the final result.
    bool receive_file(std::size_t index, const QString& data_space);
    // Actual transfer drain state, not admission. A terminal live-source owner
    // blocks new transfers without making shutdown wait for a nonexistent worker.
    bool file_busy() const { return m_manifest_busy || m_receiving || m_receive_worker != nullptr || serving() || m_bootstrap_pending || m_local_capture || m_local_capture_waiting || m_share_scan != nullptr; }
    bool manifest_ready() const { return m_manifest_ready; }
    const Manifest& manifest() const { return m_manifest; }
    QString transfer_error() const { return m_transfer_error; }
    QString received_path() const { return m_received_path; }
    std::optional<NativeTaskRecord> verified_receive_record() const;
    const stsync::protocol::ControlEnvelope& paired_sync_envelope() const { return m_envelope; }
    quint64 received_bytes() const { return m_receive_snapshot.bytes; }
    quint64 receive_checked_bytes() const { return m_receive_snapshot.checked_bytes; }
    quint64 receive_total_bytes() const { return m_receive_snapshot.total_bytes; }
    bool receive_preparing() const { return m_receiving && !m_receive_requested && !m_receive_cancelling; }
    bool receive_finishing() const { return m_receiving && m_receive_finishing; }
    bool receive_draining() const { return m_receive_cancelling && m_receive_worker != nullptr; }
    bool receive_worker_active() const { return m_receive_worker != nullptr; }
    // Cancel without waiting; retain the session/socket until receive_worker_active
    // becomes false when asynchronously closing or reconnecting.
    void stop_receive();

    // §14 serve side and task query. The caller keeps the stores alive for the
    // lifetime of the session.
    void attach_share(NativeShareStore* shares, NativeShareSource* source);
    void attach_task_store(NativeTaskStore* tasks);
    void set_event_handler(std::function<void(const QString&)> handler);
    // §14.4: a reader answers file_end with a verified task_result. The §13 read
    // side leaves this off because the phone sender does not expect a receipt.
    void set_terminal_receipt(bool enabled) { m_terminal_receipt = enabled; }
    bool report_capabilities();
    // Binding a managed lease grants no publication authority and never enables
    // bootstrap. Ownership stays with the local caller, not the remote peer.
    void attach_bootstrap_pause(ManagedSourcePause* pause);
    // A local, session-owned job reservation; never callable through wire input.
    // Complete-state publication remains denied while browser/writer proof is absent.
    bool begin_bootstrap_live_hold(TavernRunner&, TaskController&,
        std::shared_ptr<const NativeShareStore> grants, const QString& job,
        const QString& user, QString* error, std::uint32_t timeout_ms = 30000);
    // Local job entry only. A true result callback means private capture completed,
    // never that publication or peer transfer was authorized.
    bool start_local_bootstrap_capture(TavernRunner&, TaskController&,
        std::shared_ptr<const NativeShareStore> grants, const QString& user,
        const stsync::protocol::BootstrapMessage& prepare, QString* error);
    // A paired phone request is inert until the local application explicitly
    // authorizes this exact pending request, instance and account.
    void set_remote_bootstrap_request_handler(std::function<bool(const stsync::protocol::BootstrapMessage&,QString*)> handler) {
        m_remote_bootstrap_handler=std::move(handler);
    }
    bool start_authorized_bootstrap_capture(TavernRunner&,TaskController&,
        std::shared_ptr<const NativeShareStore> grants,const QString& user,
        const stsync::protocol::BootstrapMessage& prepare,QString* error);
    bool start_stopped_bootstrap_capture(const stsync::protocol::BootstrapMessage& prepare,
        const QString& source, std::function<bool()> stopped, QString* error);
    bool bootstrap_request_pending(const QString& job) const {
        return m_remote_bootstrap_request && QString::fromStdString(m_remote_bootstrap_request->job_id) == job;
    }
    void cancel_stopped_bootstrap(const QString& job);
    void set_stopped_bootstrap_observer(std::function<void(const QString&, bool, const QString&, int)> observer) {
        m_stopped_observer = std::move(observer);
    }
    void cancel_local_bootstrap_capture(const QString& job_id);
    void set_local_bootstrap_result_handler(std::function<void(bool,const QString&)> handler) {
        m_local_capture_handler = std::move(handler);
    }
    bool recheck_bootstrap_live_hold();
    void cancel_bootstrap_live_hold();
    bool peer_can(std::string_view capability) const;
    using PairedSyncHandler = std::function<void(const stsync::protocol::PairedSyncMessage&)>;
    // Both callbacks belong to the session owner. Never set readiness until
    // the actual destination adapter and recovery store are usable.
    void set_paired_sync_endpoint(std::function<bool()> ready, PairedSyncHandler handler);
    bool can_paired_sync() const;
    bool send_paired_sync(stsync::protocol::PairedSyncMessage message);
    using PairedWholeHandler = std::function<void(const stsync::protocol::PairedWholeMessage&)>;
    void set_paired_whole_endpoint(std::function<bool()> ready, PairedWholeHandler);
    bool can_paired_whole() const;
    using PairedFileHandler = std::function<void(const stsync::protocol::PairedFileMessage&)>;
    void set_paired_file_endpoint(PairedFileHandler handler) { m_paired_file_handler=std::move(handler); }
    bool send_paired_file(stsync::protocol::PairedFileMessage);
    bool send_paired_whole(stsync::protocol::PairedWholeMessage);
    using AttachedExtrasHandler = std::function<void(const QJsonObject&)>;
    void set_attached_extras_handler(AttachedExtrasHandler handler) { m_attached_extras_handler = std::move(handler); }
    bool send_attached_extras(const QJsonObject& payload);
    using RemoteSyncRequestHandler = std::function<void(const QString&)>;
    void set_remote_sync_request_handler(RemoteSyncRequestHandler handler) { m_remote_sync_request_handler = std::move(handler); }
    const QString& received_root_id() const { return m_root_id; }
    bool serving() const;
    QString serving_task_id() const;
    int serve_chunks_acked() const { return m_serve_chunks_acked; }
    int shared_manifest_batches() const { return m_shared_batches; }
    quint64 shared_manifest_entries() const { return m_shared_entries; }
    bool query_tasks(const QString& query_id, const QStringList& task_ids,
                     const QString& direction, QString* error);
    bool query_pending() const { return m_query_pending; }
    QVector<NativeTaskRecord> query_result() const { return m_query_result; }
    QString query_error() const { return m_query_error; }
    // §14.4/14.8: stop the current file request. Late chunks are consumed without
    // failing the session; the provider stops at the next message boundary.
    bool cancel_transfer();

private:
    struct ServeFile {
        bool active{true};
        bool bootstrap{false};
        stsync::protocol::BootstrapMessage bootstrap_request;
        NativeShareMapping source_mapping;
        QString task_id, mapping_id, root_id, path, digest_hex;
        quint64 size{0}, sent{0}, acked{0}, saved_sent{0}, generation{0}, bootstrap_mtime{0};
        std::uint32_t stream{0}, sequence{0};
        QFile file;
        stsync::core::Sha256 hash;
        bool hash_done{false};
        bool awaiting_ack{false};
        bool awaiting_result{false};
        qint64 last_save_ms{0};
    };
    struct SharePublication;
    std::unique_ptr<QLockFile> authorize_pairing() const;
    std::unique_ptr<SharePublication> authorize_share_publication(const NativeShareMapping& expected) const;
    bool serving_grant_authorized() const;
    void stop_unauthorized_serve();
    QTimer m_authorization_timer;
    void serve_bootstrap(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body);
    void poll_bootstrap();
    void poll_local_bootstrap_capture();
    QTimer m_local_capture_timer;
    bool m_local_capture{false}, m_local_capture_waiting{false}, m_local_capture_completed{false};
    bool m_stopped_capture{false};
    std::function<void(const QString&, bool, const QString&, int)> m_stopped_observer;
    quint64 m_bootstrap_verified_files{0};
    quint64 m_bootstrap_verified_bytes{0};
    qint64 m_bootstrap_speed_window_ms{0};
    quint64 m_bootstrap_speed_window_bytes{0};
    double m_bootstrap_speed_bps{0.0};
    qint64 m_bootstrap_last_progress_ms{0};
    qint64 m_bootstrap_auth_verified_ms{0};
    void notify_bootstrap_transfer_progress(quint64 delta_bytes = 0, bool force = false);
    bool m_remote_capture{false};
    std::optional<stsync::protocol::BootstrapMessage> m_remote_bootstrap_request;
    std::function<bool(const stsync::protocol::BootstrapMessage&,QString*)> m_remote_bootstrap_handler;
    QString m_local_capture_detail;
    std::function<void(bool,const QString&)> m_local_capture_handler;
    bool bootstrap_publication_allowed(const NativeShareMapping& mapping,
        const stsync::protocol::BootstrapMessage& request, QString* error) const;
    // Called while the caller may hold share/identity permits. These checks
    // never reacquire those locks or publish callbacks on rejection.
    bool bootstrap_context_matches(QString* error) const;
    bool bootstrap_control_publication_allowed(stsync::protocol::MessageType type,
        const stsync::protocol::JsonValue& body, QString* error) const;
    bool bootstrap_binary_publication_allowed(quint32 stream, QString* error) const;
    void reset_bootstrap_state();
    void cancel_bootstrap(const QString& detail);
    void handle_disconnected();
    bool prepare_bootstrap(const NativeShareMapping& mapping,
        const stsync::protocol::BootstrapMessage& request, QString* error);
    QPointer<ManagedSourcePause> m_bootstrap_pause;
    std::unique_ptr<ManagedLiveSourceHold> m_bootstrap_live_hold;
    std::shared_ptr<PreparedOwnedHelper> m_prepared_capture_helper;
    std::uint64_t m_capture_preparation_generation = 0;
    std::unique_ptr<NativeBootstrapSource> m_bootstrap;
    stsync::protocol::BootstrapMessage m_bootstrap_prepare, m_bootstrap_ready;
    NativeShareMapping m_bootstrap_mapping;
    QTimer m_bootstrap_timer;
    bool m_bootstrap_pending{false};
    void encrypted();
    void read();
    void receive(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body);
    void send(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body);
    bool queue_control(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body,
                       QString* error);
    bool queue_binary(quint32 stream, quint32 sequence, const QByteArray& payload, QString* error);
    bool queue_bytes(const QByteArray& bytes, QString* error);
    bool send_share_control(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body,
                            const NativeShareMapping& expected);
    void send_envelope(stsync::protocol::MessageType type);
    void send_error(const stsync::protocol::ControlEnvelope& envelope,
                    stsync::protocol::ErrorCategory category, const QString& detail);
    void complete_pairing();
    void send_pair_confirmation();
    void fail(const QString& error);
    stsync::protocol::CapabilitySet advertised_capabilities() const;
    void publish_event(const QString& text);
    void serve_manifest(const stsync::protocol::ControlEnvelope& envelope,
                        const stsync::protocol::JsonValue& body);
    void poll_shared_manifest();
    void cancel_shared_manifest(const QString& reason, bool notify = true,
        stsync::protocol::ErrorCategory category = stsync::protocol::ErrorCategory::kTransferInterrupted);
    bool shared_scan_authorized() const;
    std::unique_ptr<NativeShareScan> m_share_scan;
    NativeShareMapping m_scan_mapping;
    stsync::protocol::ControlEnvelope m_scan_envelope;
    QTimer m_scan_timer;
    std::size_t m_scan_offset{0}, m_scan_reported{0};
    bool m_scan_publishing{false};
    std::uint64_t m_scan_generation{0};
    void serve_file(const stsync::protocol::ControlEnvelope& envelope,
                    const stsync::protocol::JsonValue& body);
    void continue_serve();
    void handle_ack(const stsync::protocol::TaskStatusMessage& message);
    void handle_result(const stsync::protocol::TaskResultMessage& message);
    void finish_serve(const QString& state, const QString& detail);
    bool save_serve_record(const QString& state);
    void answer_query(const stsync::protocol::ControlEnvelope& envelope,
                      const stsync::protocol::TaskStatusMessage& request);
    bool share_mapping(NativeShareMapping* mapping) const;
    void upsert_receive_record(const QString& task_id, const QString& state,
                               quint64 transferred, const QString& staged_content_path = {});
    QSslSocket& m_socket;
    QString m_path, m_expected, m_error;
    NativeIdentity m_identity;
    State m_state{State::Connecting};
    bool m_initiator, m_hello{false}, m_local_confirmed{false}, m_remote_confirmed{false};
    bool m_confirm_sent{false};
    bool m_compare{false};
    QByteArray m_buffer;
    QTimer m_timer;
    QTimer m_reply_timer;
    stsync::protocol::ControlEnvelope m_envelope;
    std::string m_nonce;
    std::uint32_t m_sent{0}, m_received{0};
    int m_pongs{0};
    stsync::protocol::CapabilitySet m_remote_capabilities;
    std::function<bool()> m_paired_sync_ready;
    PairedSyncHandler m_paired_sync_handler;
    std::function<bool()> m_paired_whole_ready;
    PairedWholeHandler m_paired_whole_handler;
    AttachedExtrasHandler m_attached_extras_handler;
    RemoteSyncRequestHandler m_remote_sync_request_handler;
    PairedFileHandler m_paired_file_handler;
    Manifest m_manifest;
    std::set<std::string> m_manifest_seen;
    QString m_root_id, m_transfer_error;
    bool m_manifest_busy{false}, m_manifest_ready{false}, m_receiving{false};
    std::uint64_t m_manifest_sequence{0}, m_manifest_bytes{0};
    std::uint32_t m_stream{0}, m_chunk_sequence{0};
    void poll_receive();
    bool receive_binding_current() const;
    std::unique_ptr<NativeReceiveWorker> m_receive_worker;
    NativeReceiveWorker::Request m_receive_request;
    NativeReceiveWorker::Snapshot m_receive_snapshot;
    QTimer m_receive_timer;
    QString m_received_path;
    std::uint64_t m_receive_generation{0}, m_receive_capability_revision{0};
    quint64 m_receive_acked_chunks{0};
    quint32 m_retired_receive_stream{0};
    QString m_retired_receive_task;
    bool m_receive_requested{false}, m_receive_finishing{false}, m_receive_cancelling{false};
    ManifestEntry m_receiving_entry;

    NativeShareStore* m_shares{nullptr};
    NativeShareSource* m_source{nullptr};
    NativeTaskStore* m_tasks{nullptr};
    std::function<void(const QString&)> m_event;
    bool m_terminal_receipt{false};
    Manifest m_shared_manifest;
    QString m_shared_mapping_id, m_shared_root_id;
    bool m_shared_manifest_ready{false};
    int m_shared_batches{0};
    quint64 m_shared_entries{0};
    std::unique_ptr<ServeFile> m_serve;
    int m_serve_chunks_acked{0};
    std::uint64_t m_capability_revision{0}, m_remote_capability_revision{0};
    bool m_query_pending{false};
    QString m_query_id, m_query_error;
    QVector<NativeTaskRecord> m_query_result;
};
}  // namespace stsync::desktop


