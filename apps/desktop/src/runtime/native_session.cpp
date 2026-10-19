#include "runtime/native_session.hpp"

#include <QDateTime>
#include <QNetworkProxy>
#include <QUuid>
#include "stsync/protocol/frame.hpp"
#include "stsync/protocol/confirmation.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;

NativeSession::NativeSession(QSslSocket& socket, const QString& identity_path,
    const QString& expected_fingerprint, bool initiator, QObject* parent)
    : QObject(parent), m_socket(socket), m_path(identity_path), m_expected(expected_fingerprint),
      m_initiator(initiator) {
    // Native peer traffic uses local interfaces independently of download proxies.
    m_socket.setProxy(QNetworkProxy::NoProxy);
    if (!load_native_identity(m_path, &m_identity, &m_error) ||
        (!m_expected.isEmpty() && (m_expected.size() != 64 ||
        QByteArray::fromHex(m_expected.toLatin1()).toHex() != m_expected.toLatin1()))) {
        fail(QStringLiteral("原生身份或待核对指纹无效"));
        return;
    }
    m_socket.setLocalCertificate(m_identity.certificate);
    m_socket.setPrivateKey(m_identity.private_key);
    m_socket.setProtocol(QSsl::TlsV1_2OrLater);
    m_socket.setPeerVerifyMode(initiator ? QSslSocket::VerifyPeer : QSslSocket::QueryPeer);
    m_socket.setReadBufferSize(static_cast<qint64>(p::kMaxFileChunkPayload + p::kHeaderSize));
    QObject::connect(&m_socket, &QSslSocket::sslErrors, this, [this](const QList<QSslError>& errors) {
        // Pinning replaces address-based trust, never certificate validity checks.
        if (!m_expected.isEmpty() && native_fingerprint(m_socket.peerCertificate()) != m_expected) {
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
    const auto pin = native_fingerprint(certificate);
    if (certificate.isNull() || (!m_expected.isEmpty() && pin != m_expected) ||
        certificate.effectiveDate() > QDateTime::currentDateTimeUtc() ||
        certificate.expiryDate() <= QDateTime::currentDateTimeUtc() || peer_id() == m_identity.device_id()) {
        fail(QStringLiteral("设备身份或证书有效期无效"));
        return;
    }
    if (m_identity.peers.contains(peer_id())) {
        if (m_identity.peers.value(peer_id()).certificate_sha256 != pin) {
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
        hello.capabilities.add("identity.compare.v1");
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
    const auto capacity = static_cast<qsizetype>(p::kMaxFileChunkPayload + p::kHeaderSize);
    m_buffer += m_socket.read(capacity - m_buffer.size());
    while (m_buffer.size() >= static_cast<qsizetype>(p::kHeaderSize)) {
        p::FrameHeader header;
        if (p::decode_header(reinterpret_cast<const std::uint8_t*>(m_buffer.constData()),
                static_cast<std::size_t>(m_buffer.size()), header) != p::FrameError::kOk) {
            fail(QStringLiteral("原生控制帧头无效")); return;
        }
        const bool binary = header.type == p::MessageType::kFileChunk;
        if (binary ? (m_state != State::Ready || !m_receiving || header.stream_id != m_stream ||
                header.sequence != m_chunk_sequence || header.payload_length == 0 ||
                header.payload_length > p::kMaxFileChunkPayload ||
                header.flags != static_cast<std::uint16_t>(p::MessageFlag::kBinaryPayload)) :
            (header.payload_length > p::kMaxControlPayload || header.stream_id != 0 ||
                header.sequence != m_received || header.flags != static_cast<std::uint16_t>(p::MessageFlag::kControlJson))) {
            fail(QStringLiteral("原生文件或控制流无效")); return;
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
        if (binary) {
            m_buffer.remove(0, size); ++m_chunk_sequence;
            if (!m_receive->append(payload, &m_transfer_error)) { fail(m_transfer_error); return; }
            p::TaskStatusMessage acknowledgement;
            acknowledgement.envelope = m_envelope;
            acknowledgement.envelope.task_id = m_receive->id().toStdString();
            acknowledgement.mapping_id = m_manifest.mapping_id;
            acknowledgement.state = p::TaskState::kPreTransfer;
            acknowledgement.transferred_bytes = m_receive->bytes();
            acknowledgement.total_bytes = m_receiving_entry.size_bytes;
            acknowledgement.progress_percent = static_cast<std::uint8_t>(
                acknowledgement.transferred_bytes * 100 / acknowledgement.total_bytes);
            send(p::MessageType::kTaskStatus, p::to_json(acknowledgement));
            m_timer.start(static_cast<int>(p::kInactivityTimeoutMs));
            continue;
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
            m_nonce = hello.nonce;
            m_compare = hello.capabilities.has("identity.compare.v1");
            m_remote_capabilities = hello.capabilities;
            p::HelloAckMessage ack;
            ack.envelope = m_envelope;
            ack.device_id = m_identity.device_id().toStdString();
            ack.device_name = "ST-Sync";
            ack.app_version = "0.1.0";
            ack.platform = "windows";
            ack.accepted_nonce = hello.nonce;
            ack.pairing_required = !m_local_confirmed;
            ack.capabilities.add("protocol.native");
            ack.capabilities.add("identity.compare.v1");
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
                if (required != "protocol.native" && required != "identity.compare.v1") {
                    fail(QStringLiteral("原生必需能力不可用")); return;
                }
            m_compare = ack.capabilities.has("identity.compare.v1");
            m_remote_capabilities = ack.capabilities;
        } else { fail(QStringLiteral("原生会话需要先完成握手")); return; }
        if (m_expected.isEmpty() && !m_local_confirmed && !m_compare) {
            fail(QStringLiteral("对方版本不支持连接确认，请更新对方应用")); return;
        }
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
    } else if (type == p::MessageType::kManifestResponse && m_state == State::Ready && m_manifest_busy) {
        p::ManifestBatchMessage batch;
        if (!p::from_json(body, batch) || batch.sequence != m_manifest_sequence++ ||
            batch.mapping_id.empty() || batch.mapping_id.size() > 128 || batch.root_id.empty() || batch.root_id.size() > 128 ||
            (!m_manifest.mapping_id.empty() && (batch.mapping_id != m_manifest.mapping_id ||
            QString::fromStdString(batch.root_id) != m_root_id))) {
            fail(QStringLiteral("共享范围已变化，请重新读取清单。")); return;
        }
        m_manifest.mapping_id = batch.mapping_id; m_root_id = QString::fromStdString(batch.root_id);
        for (const auto& item : batch.entries) {
            const auto path = core::normalize_relative_path(item.path, core::PathRules::windows());
            const auto digest = item.digest.starts_with("sha256:") ? item.digest.substr(7) : std::string{};
            if (!item.present || !path.ok() || path.path.value != item.path || item.path.find('\\') != std::string::npos ||
                core::is_excluded(item.path, core::default_exclusion_rules()) ||
                !core::ContentDigest::from_hex(digest).valid() || item.size_bytes > 8ULL * 1024 * 1024 * 1024 ||
                m_manifest.entries.size() >= 4096 || !m_manifest_seen.insert(core::fold_for_comparison(item.path, core::PathRules::windows())).second) {
                fail(QStringLiteral("共享清单包含不兼容内容，请调整共享范围。")); return;
            }
            m_manifest_bytes += item.size_bytes;
            if (m_manifest_bytes > 64ULL * 1024 * 1024 * 1024) { fail(QStringLiteral("共享内容过大，请缩小范围。")); return; }
            m_manifest.entries.push_back({item.path, item.size_bytes, digest, item.mtime_ns});
        }
        if (!batch.more) { m_manifest_busy = false; m_manifest_ready = true; }
    } else if (type == p::MessageType::kFileEnd && m_state == State::Ready && m_receiving) {
        const auto field = [&](const char* name) { const auto* v = body.find(name); return v ? std::string(v->as_string()) : std::string{}; };
        const auto* stream = body.find("stream_id");
        if (field("task_id") != m_receive->id().toStdString() || field("mapping_id") != m_manifest.mapping_id ||
            field("root_id") != m_root_id.toStdString() || field("path") != m_receiving_entry.path ||
            field("digest") != "sha256:" + m_receiving_entry.digest || field("size_bytes") != std::to_string(m_receiving_entry.size_bytes) ||
            !stream || stream->as_int(-1) != m_stream || !m_receive->finish(&m_transfer_error)) {
            fail(QStringLiteral("接收结果未通过校验，请重新接收。")); return;
        }
        m_receiving = false;
    } else if (type == p::MessageType::kError && m_state == State::Ready && file_busy()) {
        p::ErrorMessage error;
        if (!p::from_json(body, error)) { fail(QStringLiteral("文件操作返回无效错误")); return; }
        m_transfer_error = QStringLiteral("无法读取手机共享内容。请在手机上允许访问，并重新读取清单。");
        m_manifest_busy = false; m_manifest_ready = false; m_receiving = false; m_receive.reset();
    } else if (type == p::MessageType::kSessionClose) {
        m_state = State::Closed;
        m_socket.disconnectFromHost();
    } else { fail(QStringLiteral("原生会话状态或操作能力不符")); }
}

void NativeSession::confirm_pairing(bool accepted) {
    if (m_state != State::AwaitingConfirmation) return;
    if (!accepted) { fail(QStringLiteral("本机拒绝配对")); return; }
    if (m_expected.isEmpty() && !m_local_confirmed && confirmation_code().isEmpty()) {
        fail(QStringLiteral("连接确认信息不完整")); return;
    }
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

QString NativeSession::confirmation_code() const {
    if (!m_hello || !m_compare) return {};
    const auto local = native_fingerprint(m_identity.certificate).toStdString();
    const auto remote = native_fingerprint(m_socket.peerCertificate()).toStdString();
    return QString::fromStdString(p::confirmation_code(m_initiator ? local : remote,
        m_initiator ? remote : local, m_envelope.session_id, m_envelope.request_id, m_nonce));
}

bool NativeSession::request_manifest() {
    if (m_state != State::Ready || file_busy() || !m_remote_capabilities.has("file.read.manifest")) return false;
    m_manifest = {}; m_manifest_seen.clear(); m_root_id.clear(); m_manifest_sequence = 0; m_manifest_bytes = 0;
    m_manifest_ready = false; m_manifest_busy = true; m_transfer_error.clear(); m_receive.reset();
    send_envelope(p::MessageType::kManifestRequest); return m_state == State::Ready;
}

bool NativeSession::receive_file(std::size_t index, const QString& data_space) {
    if (m_state != State::Ready || file_busy() || !m_manifest_ready || index >= m_manifest.entries.size() ||
        !m_remote_capabilities.has("file.read.content") || m_stream >= 4096) return false;
    m_transfer_error.clear(); m_receive = std::make_unique<NativeReceive>();
    m_receiving_entry = m_manifest.entries[index];
    if (!m_receive->begin(data_space, peer_id(), QString::fromStdString(m_manifest.mapping_id), m_root_id,
        m_receiving_entry, &m_transfer_error)) { m_receive.reset(); return false; }
    if (m_receive->complete()) return true;
    auto envelope = m_envelope; envelope.task_id = m_receive->id().toStdString();
    auto object = p::to_json(envelope, p::MessageType::kFileRequest).as_object();
    object.emplace_back("mapping_id", p::JsonValue::string(m_manifest.mapping_id));
    object.emplace_back("root_id", p::JsonValue::string(m_root_id.toStdString()));
    object.emplace_back("path", p::JsonValue::string(m_receiving_entry.path));
    object.emplace_back("digest", p::JsonValue::string("sha256:" + m_receiving_entry.digest));
    object.emplace_back("size_bytes", p::JsonValue::string(std::to_string(m_receiving_entry.size_bytes)));
    object.emplace_back("stream_id", p::JsonValue::integer(++m_stream));
    m_chunk_sequence = 0; m_receiving = true;
    send(p::MessageType::kFileRequest, p::JsonValue::object(std::move(object)));
    return m_state == State::Ready;
}
}  // namespace stsync::desktop
