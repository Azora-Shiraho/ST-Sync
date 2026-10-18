#pragma once

#include <QObject>
#include <QSslSocket>
#include <QTimer>
#include "runtime/native_identity.hpp"
#include "stsync/protocol/messages.hpp"

namespace stsync::desktop {

// A bounded control-only session. File/deployment capabilities stay unavailable.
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
    QByteArray m_buffer;
    QTimer m_timer;
    stsync::protocol::ControlEnvelope m_envelope;
    std::string m_nonce;
    std::uint32_t m_sent{0}, m_received{0};
    int m_pongs{0};
};
}  // namespace stsync::desktop
