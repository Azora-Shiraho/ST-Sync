#pragma once

#include <QObject>
#include <QSslSocket>
#include <QTimer>
#include "runtime/native_identity.hpp"
#include "runtime/native_receive.hpp"
#include <set>
#include "stsync/protocol/messages.hpp"

namespace stsync::desktop {

// Authenticated control and read-to-staging session. Deployment stays unavailable.
// The caller owns the socket and starts TLS after constructing this object.
class NativeSession : public QObject {
public:
    enum class State { Connecting, AwaitingConfirmation, Ready, Closed, Failed };
    NativeSession(QSslSocket& socket, const QString& identity_path,
                  const QString& expected_fingerprint, bool initiator, QObject* parent = nullptr);
    void confirm_pairing(bool accepted);
    bool ping();
    State state() const { return m_state; }
    QString error() const { return m_error; }
    QString peer_id() const { return native_device_id(m_socket.peerCertificate()); }
    int pong_count() const { return m_pongs; }
    QString confirmation_code() const;
    bool trusted_peer() const { return m_local_confirmed; }
    bool request_manifest();
    bool can_read_files() const { return m_state == State::Ready && m_remote_capabilities.has("file.read.manifest") && m_remote_capabilities.has("file.read.content"); }
    bool receive_file(std::size_t index, const QString& data_space);
    bool file_busy() const { return m_manifest_busy || m_receiving; }
    bool manifest_ready() const { return m_manifest_ready; }
    const Manifest& manifest() const { return m_manifest; }
    QString transfer_error() const { return m_transfer_error; }
    QString received_path() const { return m_receive && m_receive->complete() ? m_receive->path() : QString{}; }
    quint64 received_bytes() const { return m_receive ? m_receive->bytes() : 0; }

private:
    void encrypted();
    void read();
    void receive(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body);
    void send(stsync::protocol::MessageType type, const stsync::protocol::JsonValue& body);
    void send_envelope(stsync::protocol::MessageType type);
    void complete_pairing();
    void send_pair_confirmation();
    void fail(const QString& error);
    QSslSocket& m_socket;
    QString m_path, m_expected, m_error;
    NativeIdentity m_identity;
    State m_state{State::Connecting};
    bool m_initiator, m_hello{false}, m_local_confirmed{false}, m_remote_confirmed{false};
    bool m_confirm_sent{false};
    bool m_compare{false};
    QByteArray m_buffer;
    QTimer m_timer;
    stsync::protocol::ControlEnvelope m_envelope;
    std::string m_nonce;
    std::uint32_t m_sent{0}, m_received{0};
    int m_pongs{0};
    stsync::protocol::CapabilitySet m_remote_capabilities;
    Manifest m_manifest;
    std::set<std::string> m_manifest_seen;
    QString m_root_id, m_transfer_error;
    bool m_manifest_busy{false}, m_manifest_ready{false}, m_receiving{false};
    std::uint64_t m_manifest_sequence{0}, m_manifest_bytes{0};
    std::uint32_t m_stream{0}, m_chunk_sequence{0};
    std::unique_ptr<NativeReceive> m_receive;
    ManifestEntry m_receiving_entry;
};
}  // namespace stsync::desktop
