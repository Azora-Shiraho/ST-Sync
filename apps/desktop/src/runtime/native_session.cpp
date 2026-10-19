#include "runtime/native_session.hpp"

#include <QDateTime>
#include <QNetworkProxy>
#include <QUuid>
#include "stsync/protocol/frame.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;

NativeSession::NativeSession(QSslSocket& socket, const QString& identity_path,
    const QString& expected_fingerprint, bool initiator, QObject* parent)
    : QObject(parent), m_socket(socket), m_path(identity_path), m_expected(expected_fingerprint),
      m_initiator(initiator) {
    // Native peer traffic uses local interfaces independently of download proxies.
    m_socket.setProxy(QNetworkProxy::NoProxy);
    if (!load_native_identity(m_path, &m_identity, &m_error) ||
        m_expected.size() != 64 || QByteArray::fromHex(m_expected.toLatin1()).toHex() != m_expected.toLatin1()) {
        fail(QStringLiteral("原生身份或待核对指纹无效"));
        return;
    }
    m_socket.setLocalCertificate(m_identity.certificate);
    m_socket.setPrivateKey(m_identity.private_key);
    m_socket.setProtocol(QSsl::TlsV1_2OrLater);
    m_socket.setPeerVerifyMode(initiator ? QSslSocket::VerifyPeer : QSslSocket::QueryPeer);
    m_socket.setReadBufferSize(static_cast<qint64>(p::kMaxControlPayload + p::kHeaderSize));
    QObject::connect(&m_socket, &QSslSocket::sslErrors, this, [this](const QList<QSslError>& errors) {
        // Pinning replaces address-based trust, never certificate validity checks.
        if (native_fingerprint(m_socket.peerCertificate()) != m_expected) {
            fail(QStringLiteral("设备证书指纹不符"));
            return;
        }
        for (const auto& error : errors) {
            if (error.error() != QSslError::SelfSignedCertificate &&
                error.error() != QSslError::HostNameMismatch) {
                fail(QStringLiteral("设备证书校验失败：%1").arg(error.errorString()));
                return;
            }
        }
        m_socket.ignoreSslErrors(errors);
    });
    QObject::connect(&m_socket, &QSslSocket::encrypted, this, [this] { encrypted(); });
    QObject::connect(&m_socket, &QSslSocket::readyRead, this, [this] { read(); });
    QObject::connect(&m_socket, &QSslSocket::disconnected, this, [this] {
        m_timer.stop();
        if (m_state != State::Failed) m_state = State::Closed;
    });
    QObject::connect(&m_socket, &QSslSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (m_state != State::Closed && m_state != State::Failed)
            fail(QStringLiteral("原生连接中断：%1").arg(m_socket.errorString()));
    });
    m_timer.setSingleShot(true);
    QObject::connect(&m_timer, &QTimer::timeout, this, [this] { fail(QStringLiteral("原生会话等待超时")); });
    m_timer.start(static_cast<int>(p::kAckTimeoutMs));
}

void NativeSession::fail(const QString& error) {
    if (m_state == State::Failed) return;
    m_error = error;
    m_state = State::Failed;
    m_timer.stop();
    m_socket.abort();
}

void NativeSession::encrypted() {
    const auto certificate = m_socket.peerCertificate();
    if (certificate.isNull() || native_fingerprint(certificate) != m_expected ||
        certificate.effectiveDate() > QDateTime::currentDateTimeUtc() ||
        certificate.expiryDate() <= QDateTime::currentDateTimeUtc() || peer_id() == m_identity.device_id()) {
        fail(QStringLiteral("设备身份或证书有效期无效"));
        return;
    }
    if (m_identity.peers.contains(peer_id())) {
        if (m_identity.peers.value(peer_id()).certificate_sha256 != m_expected) {
            fail(QStringLiteral("已配对设备证书变化，需要重新核验"));
            return;
        }
        m_local_confirmed = true;
    }
    if (m_initiator) {
        m_envelope.request_id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        m_envelope.session_id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        m_nonce = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        p::HelloMessage hello;
        hello.envelope = m_envelope;
        hello.device_id = m_identity.device_id().toStdString();
        hello.device_name = "ST-Sync";
        hello.platform = "windows";
        hello.app_version = "0.1.0";
        hello.nonce = m_nonce;
        hello.capabilities.add("protocol.native");
        send(p::MessageType::kHello, p::to_json(hello));
    }
}

void NativeSession::send(p::MessageType type, const p::JsonValue& body) {
    if (m_state == State::Failed || !m_socket.isEncrypted()) return;
    const auto payload = p::encode_control(type, body);
    if (payload.empty() || m_socket.bytesToWrite() > static_cast<qint64>(p::kMaxControlPayload)) {
        fail(QStringLiteral("原生控制发送队列超出上限"));
        return;
    }
    p::FrameHeader header;
    header.type = type;
    header.flags = static_cast<std::uint16_t>(p::MessageFlag::kControlJson);
    header.sequence = m_sent++;
    header.payload_length = payload.size();
    header.payload_crc32 = p::crc32(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    const auto encoded = p::encode_header(header);
    QByteArray bytes(reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
    bytes.append(payload.data(), static_cast<qsizetype>(payload.size()));
    if (m_socket.write(bytes) != bytes.size()) fail(QStringLiteral("原生控制发送失败"));
}

void NativeSession::send_envelope(p::MessageType type) { send(type, p::to_json(m_envelope, type)); }

void NativeSession::read() {
    if (m_state == State::Failed || !m_socket.isEncrypted()) return;
    const auto capacity = static_cast<qsizetype>(p::kMaxControlPayload + p::kHeaderSize);
    m_buffer += m_socket.read(capacity - m_buffer.size());
    while (m_buffer.size() >= static_cast<qsizetype>(p::kHeaderSize)) {
        p::FrameHeader header;
        if (p::decode_header(reinterpret_cast<const std::uint8_t*>(m_buffer.constData()),
                static_cast<std::size_t>(m_buffer.size()), header) != p::FrameError::kOk ||
            header.payload_length > p::kMaxControlPayload || header.stream_id != 0 ||
            header.sequence != m_received ||
            header.flags != static_cast<std::uint16_t>(p::MessageFlag::kControlJson)) {
            fail(QStringLiteral("原生控制帧头无效")); return;
        }
        const auto size = static_cast<qsizetype>(p::kHeaderSize + header.payload_length);
        if (m_buffer.size() < size) {
            if (m_socket.bytesAvailable() > 0)
                QTimer::singleShot(0, this, [this] { read(); });
            return;
        }
        const auto payload = m_buffer.mid(static_cast<qsizetype>(p::kHeaderSize),
            static_cast<qsizetype>(header.payload_length));
        if (p::validate_payload(header, reinterpret_cast<const std::uint8_t*>(payload.constData()),
                static_cast<std::size_t>(payload.size())) != p::FrameError::kOk) {
            fail(QStringLiteral("原生控制内容校验失败")); return;
        }
        const auto body = p::decode_control(header.type, payload.toStdString());
        p::ControlEnvelope envelope;
        if (!body || !p::from_json(*body, envelope) || !p::is_compatible(envelope.version) ||
            envelope.session_id.empty() || envelope.request_id.empty()) {
            fail(QStringLiteral("原生控制消息无效")); return;
        }
        m_buffer.remove(0, size);
        ++m_received;
        receive(header.type, *body);
        if (m_state == State::Failed) return;
        m_timer.start(static_cast<int>(m_state == State::Connecting ? p::kAckTimeoutMs : p::kInactivityTimeoutMs));
    }
    // Schedule another bounded read if a coalesced TLS record still holds data.
    if (m_socket.bytesAvailable() > 0)
        QTimer::singleShot(0, this, [this] { read(); });
}

void NativeSession::receive(p::MessageType type, const p::JsonValue& body) {
    if (!m_hello) {
        if (!m_initiator && type == p::MessageType::kHello) {
            p::HelloMessage hello;
            if (!p::from_json(body, hello) || hello.device_id != peer_id().toStdString() ||
                hello.nonce.empty() || !hello.capabilities.has("protocol.native")) {
                fail(QStringLiteral("原生设备声明与 TLS 身份不符")); return;
            }
            m_envelope = hello.envelope;
            p::HelloAckMessage ack;
            ack.envelope = m_envelope;
            ack.device_id = m_identity.device_id().toStdString();
            ack.device_name = "ST-Sync";
            ack.app_version = "0.1.0";
            ack.platform = "windows";
            ack.accepted_nonce = hello.nonce;
            ack.pairing_required = !m_local_confirmed;
            ack.capabilities.add("protocol.native");
            send(p::MessageType::kHelloAck, p::to_json(ack));
        } else if (m_initiator && type == p::MessageType::kHelloAck) {
            p::HelloAckMessage ack;
            if (!p::from_json(body, ack) || ack.device_id != peer_id().toStdString() ||
                ack.accepted_nonce != m_nonce || ack.envelope.session_id != m_envelope.session_id ||
                ack.envelope.request_id != m_envelope.request_id ||
                !ack.capabilities.has("protocol.native") ||
                !ack.required_capabilities.unknown_names().empty()) {
                fail(QStringLiteral("原生握手应答不符")); return;
            }
            for (const auto& required : ack.required_capabilities.names)
                if (required != "protocol.native") { fail(QStringLiteral("原生必需能力不可用")); return; }
        } else { fail(QStringLiteral("原生会话需要先完成握手")); return; }
        m_hello = true;
        m_state = State::AwaitingConfirmation;
        send_envelope(p::MessageType::kPairRequest);
        return;
    }
    p::ControlEnvelope envelope;
    if (!p::from_json(body, envelope) || envelope.session_id != m_envelope.session_id ||
        envelope.request_id != m_envelope.request_id) {
        fail(QStringLiteral("原生会话身份不符")); return;
    }
    if (type == p::MessageType::kPairRequest && m_state == State::AwaitingConfirmation) {
        send_pair_confirmation();
    } else if (type == p::MessageType::kPairConfirm && m_state == State::AwaitingConfirmation) {
        m_remote_confirmed = true;
        complete_pairing();
    } else if (type == p::MessageType::kPing && m_state == State::Ready) {
        send_envelope(p::MessageType::kPong);
    } else if (type == p::MessageType::kPong && m_state == State::Ready) {
        ++m_pongs;
    } else if (type == p::MessageType::kSessionClose) {
        m_state = State::Closed;
        m_socket.disconnectFromHost();
    } else { fail(QStringLiteral("原生会话状态或操作能力不符")); }
}

void NativeSession::confirm_pairing(bool accepted) {
    if (m_state != State::AwaitingConfirmation) return;
    if (!accepted) { fail(QStringLiteral("本机拒绝配对")); return; }
    if (!m_local_confirmed) {
        m_local_confirmed = true;
        send_pair_confirmation();
    }
    complete_pairing();
}

void NativeSession::complete_pairing() {
    if (!m_local_confirmed || !m_remote_confirmed) return;
    QString error;
    if (!remember_native_peer(m_path, m_socket.peerCertificate(), true, true, &error)) {
        fail(error); return;
    }
    m_state = State::Ready;
    m_timer.start(static_cast<int>(p::kInactivityTimeoutMs));
}

void NativeSession::send_pair_confirmation() {
    if (!m_local_confirmed || m_confirm_sent) return;
    m_confirm_sent = true;
    send_envelope(p::MessageType::kPairConfirm);
}

bool NativeSession::ping() {
    if (m_state != State::Ready) return false;
    send_envelope(p::MessageType::kPing);
    return m_state == State::Ready;
}
}  // namespace stsync::desktop
