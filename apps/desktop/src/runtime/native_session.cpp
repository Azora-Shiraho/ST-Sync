#include "runtime/user_error.hpp"
#include "runtime/native_session.hpp"
#include "runtime/native_store_lock.hpp"
#include "runtime/managed_source_pause.hpp"
#include "runtime/owned_helper_process.hpp"
#include "runtime/managed_live_source_hold.hpp"
#include "engine/vss_intent_admission.hpp"
#include <QThread>
#include "runtime/verification_policy.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkProxy>
#include <QPointer>
#include <QSignalBlocker>
#include <QSysInfo>
#include <QUuid>
#include <algorithm>
#include <exception>
#include "stsync/protocol/frame.hpp"
#include "stsync/protocol/confirmation.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace p = stsync::protocol;
namespace {

constexpr std::size_t kChunkBytes = 64 * 1024;
constexpr std::size_t kManifestBatchEntries = 32;
constexpr std::uint64_t kProgressSaveBytes = 4ull * 1024 * 1024;
constexpr qint64 kProgressSaveMs = 1000;

quint64 now_utc_ns() {
    return static_cast<quint64>(QDateTime::currentMSecsSinceEpoch()) * 1000000ull;
}

QString from_std(const std::string& text) { return QString::fromStdString(text); }

std::string field_string(const p::JsonValue& body, const char* name) {
    const p::JsonValue* value = body.find(name);
    if (value == nullptr || !value->is_string()) return {};
    return std::string(value->as_string());
}

p::JsonValue bootstrap_error_binding(const p::JsonValue& original) {
    const auto* version=original.find("version");
    const bool v2=version&&version->is_int()&&version->as_int()==2;
    p::JsonObject binding{{"version", p::JsonValue::integer(v2?2:1)}, {"op", p::JsonValue::string("error")}};
    if(v2)binding.emplace_back("tree_policy",p::JsonValue::string(field_string(original,"tree_policy")));
    for (const auto* key : {"job_id", "mapping_id", "root_id", "snapshot_id"}) {
        binding.emplace_back(key, p::JsonValue::string(field_string(original, key)));
    }
    return p::JsonValue::object(std::move(binding));
}

bool reject_bootstrap_publication(QString* error, const QString& detail) {
    if (error) *error = detail;
    return false;
}

bool same_bootstrap_binding(const p::BootstrapMessage& left, const p::BootstrapMessage& right) {
    return left.version==right.version && left.tree_policy==right.tree_policy &&
        left.envelope.version == right.envelope.version &&
        left.envelope.session_id == right.envelope.session_id &&
        left.envelope.request_id == right.envelope.request_id &&
        left.envelope.task_id == right.envelope.task_id &&
        left.envelope.instance_id == right.envelope.instance_id &&
        left.job_id == right.job_id && left.mapping_id == right.mapping_id &&
        left.root_id == right.root_id;
}

p::ErrorCategory classify_share_error(const QString& error) {
    if (error.contains(QStringLiteral("上限")) || error.contains(QStringLiteral("过大"))) {
        return p::ErrorCategory::kQuotaExceeded;
    }
    if (error.contains(QStringLiteral("冲突")) || error.contains(QStringLiteral("不兼容")) ||
        error.contains(QStringLiteral("路径"))) {
        return p::ErrorCategory::kPathRejected;
    }
    if (error.contains(QStringLiteral("失效")) || error.contains(QStringLiteral("没有")) ||
        error.contains(QStringLiteral("授权"))) {
        return p::ErrorCategory::kAuthorizationDenied;
    }
    return p::ErrorCategory::kStorageUnavailable;
}

}  // namespace

struct NativeSession::SharePublication {
    std::unique_ptr<NativeShareAuthorization> share;
    std::unique_ptr<QLockFile> identity;
};

std::unique_ptr<QLockFile> NativeSession::authorize_pairing() const {
    auto authorization = lock_native_store(m_path, nullptr, 0);
    NativeIdentity identity;
    QString error;
    if (!authorization || !load_native_identity(m_path, &identity, &error) ||
        native_fingerprint(identity.certificate) != native_fingerprint(m_identity.certificate) ||
        !identity.peers.contains(peer_id()) ||
        identity.peers.value(peer_id()).certificate_sha256 != native_fingerprint(m_socket.peerCertificate()))
        return {};
    return authorization;
}

std::unique_ptr<NativeSession::SharePublication> NativeSession::authorize_share_publication(
    const NativeShareMapping& expected) const {
    if (m_state != State::Ready || !m_shares) return {};
    // While a live source job owns this connection, ordinary file publication
    // must not provide a fallback around the missing full-state qualification.
    if (m_bootstrap_live_hold && !m_bootstrap_live_hold->authorize_publication(nullptr)) return {};
    auto authorization = std::make_unique<SharePublication>();
    authorization->share = m_shares->authorize(peer_id(), nullptr);
    if (!authorization->share || !same_native_share_grant(authorization->share->mapping(), expected))
        return {};
    // All publication paths acquire share then identity. Keep both locks through
    // the bounded read and local socket enqueue, never across an ACK wait.
    authorization->identity = authorize_pairing();
    if (!authorization->identity) return {};
    return authorization;
}

bool NativeSession::serving_grant_authorized() const {
    return serving() && authorize_share_publication(m_serve->source_mapping) != nullptr;
}

void NativeSession::stop_unauthorized_serve() {
    if (!serving()) return;
    if (m_serve->bootstrap) {
        fail(QStringLiteral("初始化共享或配对授权已撤销、变化或无法核对，传输已停止。"));
        return;
    }
    QPointer<NativeSession> guard(this);
    send_error(m_envelope, p::ErrorCategory::kAuthorizationDenied,
        QStringLiteral("共享或配对授权已撤销、变化或无法核对，传输已停止。"));
    if (guard) finish_serve(QStringLiteral("interrupted"), QStringLiteral("共享或配对授权不可用"));
}

NativeSession::NativeSession(QSslSocket& socket, const QString& identity_path,
    const QString& expected_fingerprint, bool initiator, QObject* parent)
    : QObject(parent), m_socket(socket), m_path(identity_path), m_expected(expected_fingerprint),
      m_initiator(initiator) {
    m_authorization_timer.setInterval(100);
    QObject::connect(&m_authorization_timer, &QTimer::timeout, this, [this] {
        if (m_state != State::Ready) return;
        if (!authorize_pairing()) {
            fail(QStringLiteral("配对授权已撤销或无法核对，连接已停止。"));
            return;
        }
        if (serving() && !serving_grant_authorized()) stop_unauthorized_serve();
    });
    m_receive_timer.setInterval(100);
    QObject::connect(&m_receive_timer, &QTimer::timeout, this, [this] { poll_receive(); });
    if (!verification::network_allowed()) {
        fail(QStringLiteral("离线模式下无法建立设备连接。"));
        return;
    }
    // Native peer traffic uses local interfaces independently of download proxies.
    m_socket.setProxy(QNetworkProxy::NoProxy);
    if (!load_native_identity(m_path, &m_identity, &m_error) ||
        (!m_expected.isEmpty() && (m_expected.size() != 64 ||
        QByteArray::fromHex(m_expected.toLatin1()).toHex() != m_expected.toLatin1()))) {
        fail(QStringLiteral("设备凭证或指纹无效"));
        return;
    }
    m_socket.setLocalCertificate(m_identity.certificate);
    m_socket.setPrivateKey(m_identity.private_key);
    m_socket.setProtocol(QSsl::TlsV1_2OrLater);
    // Require a certificate from both ends. On Windows, Schannel maps
    // server-side QueryPeer to VerifyNone, which silently omits the client
    // certificate request and leaves the session without a peer identity.
    m_socket.setPeerVerifyMode(QSslSocket::VerifyPeer);
    m_socket.setReadBufferSize(static_cast<qint64>(p::kMaxFileChunkPayload + p::kHeaderSize));
    QObject::connect(&m_socket, &QSslSocket::sslErrors, this, [this](const QList<QSslError>& errors) {
        // Pinning replaces address-based trust, never certificate validity checks.
        if (!m_expected.isEmpty() && native_fingerprint(m_socket.peerCertificate()) != m_expected) {
            fail(QStringLiteral("设备证书指纹不符"));
            return;
        }
        for (const auto& error : errors) {
            // Native peers use self-signed device certificates. OS trust-chain
            // and TLS-purpose decisions do not establish their identity; first
            // contact is confirmed by the shared code, later contacts are pinned
            // to the saved certificate fingerprint. Keep cryptographic and time
            // validity errors fatal.
            const auto kind = error.error();
            const bool device_identity_trust_error =
                kind == QSslError::SelfSignedCertificate ||
                kind == QSslError::SelfSignedCertificateInChain ||
                kind == QSslError::CertificateUntrusted ||
                kind == QSslError::InvalidCaCertificate ||
                kind == QSslError::InvalidPurpose ||
                kind == QSslError::HostNameMismatch;
            if (!device_identity_trust_error) {
                fail(QStringLiteral("设备证书校验失败：%1").arg(error.errorString()));
                return;
            }
        }
        m_socket.ignoreSslErrors(errors);
    });
    QObject::connect(&m_socket, &QSslSocket::encrypted, this, [this] { encrypted(); });
    QObject::connect(&m_socket, &QSslSocket::readyRead, this, [this] { read(); });
    QObject::connect(&m_socket, &QSslSocket::disconnected, this, [this] { handle_disconnected(); });
    QObject::connect(&m_socket, &QSslSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (m_state != State::Closed && m_state != State::Failed)
            fail(QStringLiteral("连接中断：%1").arg(m_socket.errorString()));
    });
    m_scan_timer.setInterval(100);
    QObject::connect(&m_scan_timer, &QTimer::timeout, this, [this] { poll_shared_manifest(); });
    m_local_capture_timer.setInterval(100);
    QObject::connect(&m_local_capture_timer, &QTimer::timeout, this, [this] { poll_local_bootstrap_capture(); });
    m_bootstrap_timer.setInterval(100);
    QObject::connect(&m_bootstrap_timer, &QTimer::timeout, this, [this] { poll_bootstrap(); });
    m_timer.setSingleShot(true);
    QObject::connect(&m_timer, &QTimer::timeout, this, [this] { fail(QStringLiteral("连接等待超时")); });
    m_timer.start(static_cast<int>(p::kAckTimeoutMs));
    // §14.4/§14.7: chunk acknowledgement, terminal receipt and task query all use
    // the public fifteen second reply bound, independent of session inactivity.
    m_reply_timer.setSingleShot(true);
    QObject::connect(&m_reply_timer, &QTimer::timeout, this, [this] {
        QPointer<NativeSession> guard(this);
        if (m_serve != nullptr && (m_serve->awaiting_ack || m_serve->awaiting_result)) {
            send_error(m_envelope, p::ErrorCategory::kTransferInterrupted,
                       QStringLiteral("文件块确认等待超时。"));
            if (!guard) return;
            m_transfer_error = QStringLiteral("文件传输等待确认超时，请重试。");
            publish_event(QStringLiteral("文件中断：task=%1 等待确认超时").arg(serving_task_id()));
            if (guard) finish_serve(QStringLiteral("interrupted"), QStringLiteral("等待确认超时"));
        } else if (m_query_pending) {
            m_query_pending = false;
            m_query_error = QStringLiteral("任务查询等待应答超时。");
            publish_event(m_query_error);
        }
    });
}

NativeSession::~NativeSession() {
    reset_bootstrap_state();
    stop_receive();
    cancel_shared_manifest(QStringLiteral("会话已关闭"), false);
}

void NativeSession::attach_share(NativeShareStore* shares, NativeShareSource* source) {
    m_shares = shares;
    m_source = source;
}

void NativeSession::attach_task_store(NativeTaskStore* tasks) { m_tasks = tasks; }

void NativeSession::set_event_handler(std::function<void(const QString&)> handler) {
    m_event = std::move(handler);
}

void NativeSession::publish_event(const QString& text) {
    // A callback may delete the session; retain the callable through its return.
    const auto handler = m_event;
    if (handler) handler(text);
}

void NativeSession::fail(const QString& error) {
    if (m_state == State::Failed) return;
    m_error = error;
    m_state = State::Failed;
    QPointer<NativeSession> guard(this);
    stop_receive();
    cancel_shared_manifest(error, false);
    m_timer.stop();
    m_reply_timer.stop();
    m_authorization_timer.stop();
    reset_bootstrap_state();
    m_socket.abort();
    // A synchronous disconnect during queue_bytes was deliberately blocked.
    // abort() need not emit it again, so cleanup cannot depend on that signal.
    if (guard && serving()) finish_serve(QStringLiteral("interrupted"), error);
}

p::CapabilitySet NativeSession::advertised_capabilities() const {
    p::CapabilitySet capabilities;
    capabilities.add("protocol.native");
    capabilities.add("identity.compare.v1");
    // §14.1: the serve side is advertised once a share exists; a later grant or
    // revoke is published with capability_report.
    if (m_shares != nullptr && m_shares->any_active()) {
        capabilities.add("file.read.manifest");
        capabilities.add("file.read.content");
        capabilities.add(p::capability::kInstanceBootstrapScope);
        // This build-only gate permits the product acceptance path. Every
        // request still needs the authenticated managed writer and VSS seal.
#if defined(STSYNC_ISOLATED_CONTINUITY_CANDIDATE) || defined(STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED)
        capabilities.add(p::capability::kInstanceBootstrapV2);
#endif
    }
    if (m_tasks != nullptr) capabilities.add("task.query");
    if (m_paired_sync_ready && m_paired_sync_handler && m_paired_sync_ready())
        capabilities.add(p::capability::kPairedSyncApplyV1);
    if (m_paired_whole_ready && m_paired_whole_handler && m_paired_file_handler && m_paired_whole_ready())
        capabilities.add(p::capability::kPairedWhole);
    return capabilities;
}

void NativeSession::encrypted() {
    const auto certificate = m_socket.peerCertificate();
    const auto pin = native_fingerprint(certificate);
    const auto now = QDateTime::currentDateTimeUtc();
    if (certificate.isNull()) {
        fail(QStringLiteral("未收到对端设备证书"));
        return;
    }
    if (!m_expected.isEmpty() && pin != m_expected) {
        fail(QStringLiteral("设备证书指纹不符"));
        return;
    }
    if (certificate.effectiveDate() > now || certificate.expiryDate() <= now) {
        fail(QStringLiteral("设备证书尚未生效或已经过期"));
        return;
    }
    if (peer_id() == m_identity.device_id()) {
        fail(QStringLiteral("对端设备身份与本机相同"));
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
        const QString hostName = QSysInfo::machineHostName().trimmed();
        hello.device_name = (hostName.isEmpty() ? QStringLiteral("Windows 电脑") : hostName).toStdString();
        hello.platform = "windows";
        hello.app_version = "0.1.0";
        hello.nonce = m_nonce;
        hello.capabilities = advertised_capabilities();
        send(p::MessageType::kHello, p::to_json(hello));
    }
}

bool NativeSession::queue_bytes(const QByteArray& bytes, QString* error) {
    // write() may synchronously emit error/disconnected/bytesWritten. Do not let
    // those signals call application code while a publication permit is held.
    // A failed/closed transport is reported after the caller releases its locks.
    const QSignalBlocker blocker(&m_socket);
    const auto written = m_socket.write(bytes);
    if (written != bytes.size() || m_socket.state() != QAbstractSocket::ConnectedState ||
        !m_socket.isEncrypted()) {
        if (error) *error = QStringLiteral("发送失败或连接已断开");
        return false;
    }
    // A TLS backend may also make incoming data readable during write(). A
    // blocked readyRead is not replayed by Qt; drain it on the next event-loop
    // turn, after the publication permit and the caller's stream state update.
    if (m_socket.bytesAvailable() > 0)
        QMetaObject::invokeMethod(this, [this] { read(); }, Qt::QueuedConnection);
    return true;
}

bool NativeSession::queue_control(p::MessageType type, const p::JsonValue& body, QString* error) {
    if (!bootstrap_control_publication_allowed(type, body, error)) return false;
    if (m_state == State::Failed || !m_socket.isEncrypted()) {
        if (error) *error = QStringLiteral("当前连接状态无法发送消息");
        return false;
    }
    const auto payload = p::encode_control(type, body);
    // Binary file bursts share the same TLS socket send buffer; allow up to 8 MiB
    // of queued socket bytes before rejecting control frames for backpressure.
    constexpr qint64 kMaxSocketQueuedBytes = 8 * 1024 * 1024;
    if (payload.empty() || m_socket.bytesToWrite() > kMaxSocketQueuedBytes) {
        if (error) *error = QStringLiteral("发送队列已满，请稍后重试");
        return false;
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
    return queue_bytes(bytes, error);
}

void NativeSession::send(p::MessageType type, const p::JsonValue& body) {
    if (m_state == State::Failed || !m_socket.isEncrypted()) return;
    auto pairing = m_state == State::Ready ? authorize_pairing() : nullptr;
    if (m_state == State::Ready && !pairing) {
        fail(QStringLiteral("配对授权已撤销或无法核对，未发送控制消息。"));
        return;
    }
    QString error;
    const bool queued = queue_control(type, body, &error);
    pairing.reset();
    if (!queued) fail(error);
}

bool NativeSession::queue_binary(quint32 stream, quint32 sequence, const QByteArray& payload,
                                 QString* error) {
    if (!bootstrap_binary_publication_allowed(stream, error)) return false;
    if (m_state != State::Ready || !m_socket.isEncrypted() || payload.isEmpty() ||
        static_cast<std::size_t>(payload.size()) > p::kMaxFileChunkPayload) {
        if (error) *error = QStringLiteral("当前连接状态无法发送文件");
        return false;
    }
    p::FrameHeader header;
    header.type = p::MessageType::kFileChunk;
    header.flags = static_cast<std::uint16_t>(p::MessageFlag::kBinaryPayload);
    header.stream_id = stream;
    header.sequence = sequence;
    header.payload_length = static_cast<std::uint64_t>(payload.size());
    header.payload_crc32 = p::crc32(reinterpret_cast<const std::uint8_t*>(payload.constData()),
                                   static_cast<std::size_t>(payload.size()));
    const auto encoded = p::encode_header(header);
    QByteArray bytes(reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
    bytes.append(payload);
    if (m_socket.bytesToWrite() + bytes.size() > static_cast<qint64>(p::kMaxInflightBytes)) {
        if (error) *error = QStringLiteral("文件发送队列已满，请稍后重试");
        return false;
    }
    if (!queue_bytes(bytes, error)) return false;
    return true;
}

bool NativeSession::send_share_control(p::MessageType type, const p::JsonValue& body,
                                       const NativeShareMapping& expected) {
    const bool is_bootstrap = type != p::MessageType::kError && body.find("bootstrap") != nullptr;
    auto publication = is_bootstrap && !same_native_share_grant(expected, m_bootstrap_mapping)
        ? nullptr : authorize_share_publication(expected);
    if (!publication) {
        p::ErrorMessage denied;
        denied.envelope = m_envelope;
        p::from_json(body, denied.envelope);
        denied.category = p::ErrorCategory::kAuthorizationDenied;
        denied.detail = "共享或配对授权无法核对，未发布内容。";
        auto object = p::to_json(denied).as_object();
        if (const auto* bootstrap = body.find("bootstrap"))
            object.emplace_back("bootstrap", bootstrap_error_binding(*bootstrap));
        send(p::MessageType::kError, p::JsonValue::object(std::move(object)));
        return false;
    }
    QString error;
    const bool queued = queue_control(type, body, &error);
    publication.reset();
    if (!queued) fail(error);
    return queued;
}

void NativeSession::send_error(const p::ControlEnvelope& envelope, p::ErrorCategory category,
                               const QString& detail) {
    p::ErrorMessage message;
    message.envelope = envelope;
    message.category = category;
    message.detail = detail.toStdString();
    if (m_bootstrap_pending || (serving() && m_serve->bootstrap)) {
        const auto binding = serving() && m_serve->bootstrap ? m_serve->bootstrap_request : m_bootstrap_prepare;
        message.envelope.task_id = binding.job_id;
        auto object = p::to_json(message).as_object();
        const auto encoded = p::bootstrap_to_json(binding);
        if (const auto* value = encoded.find("bootstrap")) object.emplace_back("bootstrap", bootstrap_error_binding(*value));
        send(p::MessageType::kError, p::JsonValue::object(std::move(object)));
    } else send(p::MessageType::kError, p::to_json(message));
}

void NativeSession::send_envelope(p::MessageType type) { send(type, p::to_json(m_envelope, type)); }

void NativeSession::read() {
    if (m_state == State::Failed || !m_socket.isEncrypted()) return;
    if (m_state == State::Ready && !authorize_pairing()) {
        fail(QStringLiteral("配对授权已撤销或无法核对，未处理后续消息。"));
        return;
    }
    const auto capacity = static_cast<qsizetype>(p::kMaxFileChunkPayload + p::kHeaderSize);
    m_buffer += m_socket.read(capacity - m_buffer.size());
    while (m_buffer.size() >= static_cast<qsizetype>(p::kHeaderSize)) {
        p::FrameHeader header;
        if (p::decode_header(reinterpret_cast<const std::uint8_t*>(m_buffer.constData()),
                static_cast<std::size_t>(m_buffer.size()), header) != p::FrameError::kOk) {
            fail(QStringLiteral("收到无效的消息头")); return;
        }
        const bool binary = header.type == p::MessageType::kFileChunk;
        if (binary) {
            if (m_state != State::Ready || header.payload_length == 0 ||
                header.payload_length > p::kMaxFileChunkPayload ||
                header.flags != static_cast<std::uint16_t>(p::MessageFlag::kBinaryPayload)) {
                fail(QStringLiteral("文件传输流无效")); return;
            }
        } else if (header.payload_length > p::kMaxControlPayload || header.stream_id != 0 ||
                   header.sequence != m_received ||
                   header.flags != static_cast<std::uint16_t>(p::MessageFlag::kControlJson)) {
            fail(QStringLiteral("控制消息流无效")); return;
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
            fail(QStringLiteral("消息内容校验失败")); return;
        }
        if (binary) {
            m_buffer.remove(0, size);
            // A chunk for a cancelled or finished receive stream is consumed
            // without failing the session: cancel races with one queued chunk.
            if (!m_receiving || header.stream_id != m_stream) {
                continue;
            }
            if (header.sequence != m_chunk_sequence) {
                fail(QStringLiteral("文件块序号不符，请重新接收。")); return;
            }
            if (m_chunk_sequence != m_receive_acked_chunks) {
                fail(QStringLiteral("接收方尚未确认上一块，请重新接收。")); return;
            }
            ++m_chunk_sequence;
            if (!m_receive_requested || m_receive_finishing || !m_receive_worker ||
                !m_receive_worker->append(payload)) {
                fail(QStringLiteral("接收块顺序或队列状态无效，请重新接收。")); return;
            }
            // ACK is emitted by poll_receive only after the worker wrote and
            // hashed this chunk, never on enqueue.
            m_timer.start(static_cast<int>(p::kInactivityTimeoutMs));
            continue;
        }
        const auto body = p::decode_control(header.type, payload.toStdString());
        p::ControlEnvelope envelope;
        if (!body || !p::from_json(*body, envelope) || !p::is_compatible(envelope.version) ||
            envelope.session_id.empty() || envelope.request_id.empty()) {
            fail(QStringLiteral("收到无效的控制消息")); return;
        }
        m_buffer.remove(0, size);
        ++m_received;
        QPointer<NativeSession> guard(this);
        receive(header.type, *body);
        if (!guard || m_state == State::Failed) return;
        m_timer.start(static_cast<int>(m_state == State::Connecting ? p::kAckTimeoutMs : p::kInactivityTimeoutMs));
    }
    // Schedule another bounded read if a coalesced TLS record still holds data.
    if (m_socket.bytesAvailable() > 0)
        QTimer::singleShot(0, this, [this] { read(); });
}

void NativeSession::receive(p::MessageType type, const p::JsonValue& body) {
    QPointer<NativeSession> guard(this);
    if (!m_hello) {
        if (!m_initiator && type == p::MessageType::kHello) {
            p::HelloMessage hello;
            if (!p::from_json(body, hello) || hello.device_id != peer_id().toStdString() ||
                hello.nonce.empty() || !hello.capabilities.has("protocol.native")) {
                fail(QStringLiteral("设备身份与加密证书不符")); return;
            }
            m_envelope = hello.envelope;
            m_nonce = hello.nonce;
            m_compare = hello.capabilities.has("identity.compare.v1");
            m_remote_capabilities = hello.capabilities;
            p::HelloAckMessage ack;
            ack.envelope = m_envelope;
            ack.device_id = m_identity.device_id().toStdString();
            const QString hostName = QSysInfo::machineHostName().trimmed();
            ack.device_name = (hostName.isEmpty() ? QStringLiteral("Windows 电脑") : hostName).toStdString();
            ack.app_version = "0.1.0";
            ack.platform = "windows";
            ack.accepted_nonce = hello.nonce;
            ack.pairing_required = !m_local_confirmed;
            ack.capabilities = advertised_capabilities();
            send(p::MessageType::kHelloAck, p::to_json(ack));
            if (!guard || m_state == State::Failed || m_state == State::Closed) return;
        } else if (m_initiator && type == p::MessageType::kHelloAck) {
            p::HelloAckMessage ack;
            if (!p::from_json(body, ack) || ack.device_id != peer_id().toStdString() ||
                ack.accepted_nonce != m_nonce || ack.envelope.session_id != m_envelope.session_id ||
                ack.envelope.request_id != m_envelope.request_id ||
                !ack.capabilities.has("protocol.native") ||
                !ack.required_capabilities.unknown_names().empty()) {
                fail(QStringLiteral("连接握手应答不符")); return;
            }
            for (const auto& required : ack.required_capabilities.names)
                if (required != "protocol.native" && required != "identity.compare.v1") {
                    fail(QStringLiteral("对方设备不支持所需的同步能力，请更新应用")); return;
                }
            m_compare = ack.capabilities.has("identity.compare.v1");
            m_remote_capabilities = ack.capabilities;
        } else { fail(QStringLiteral("连接尚未完成握手")); return; }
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
        fail(QStringLiteral("对方设备身份不符")); return;
    }
    // A cancelled stream can still have its final control frame in flight.
    // Match the retired task and stream, not just the current receive state.
    if (type == p::MessageType::kFileEnd && m_retired_receive_stream != 0 &&
        field_string(body, "task_id") == m_retired_receive_task.toStdString()) {
        const auto* stream = body.find("stream_id");
        if (stream && stream->as_int(-1) == static_cast<std::int64_t>(m_retired_receive_stream)) return;
    }
    if (body.find("paired_file")) {
        p::PairedFileMessage message;
        if (!p::paired_file_from_json(body,type,message)) {
            send_error(envelope,p::ErrorCategory::kInvalidFrame,QStringLiteral("同步文件消息无效"));return;
        }
        if (!can_paired_whole() || !authorize_pairing()) {
            send_error(envelope,p::ErrorCategory::kAuthorizationDenied,QStringLiteral("同步授权不可用"));return;
        }
        const auto handler=m_paired_file_handler;
        handler(message);return;
    }
    if (body.find("paired_whole")) {
        p::PairedWholeMessage message;
        if (!p::paired_whole_from_json(body,type,message)) {
            send_error(envelope,p::ErrorCategory::kInvalidFrame,QStringLiteral("同步消息无效"));
            return;
        }
        if (!can_paired_whole() || !authorize_pairing()) {
            send_error(envelope,p::ErrorCategory::kAuthorizationDenied,QStringLiteral("同步授权不可用"));
            return;
        }
        const auto handler=m_paired_whole_handler;
        handler(message);
        return;
    }
    if (m_state == State::Ready && field_string(body, "op") == "request_sync") {
        if (!authorize_pairing()) return;
        if (m_remote_sync_request_handler) {
            const auto handler = m_remote_sync_request_handler;
            handler(peer_id());
        }
        return;
    }
    if (body.find("attached_extras")) {
        if (m_state != State::Ready || !authorize_pairing()) return;
        const QJsonDocument doc = QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(body)));
        const QJsonObject payload = doc.object().value(QStringLiteral("attached_extras")).toObject();
        if (payload.value(QStringLiteral("op")).toString() == QLatin1String("request_sync")) {
            if (m_remote_sync_request_handler) {
                const auto handler = m_remote_sync_request_handler;
                handler(peer_id());
            }
            return;
        }
        if (m_attached_extras_handler && !payload.isEmpty()) {
            const auto handler = m_attached_extras_handler;
            handler(payload);
        }
        return;
    }
    if (body.find("paired_sync")) {
        if (m_state != State::Ready || body.find("bootstrap")) {
            fail(QStringLiteral("同步消息状态无效。"));
            return;
        }
        p::PairedSyncMessage message;
        if (!p::paired_sync_from_json(body, type, message)) {
            send_error(envelope, p::ErrorCategory::kInvalidFrame, QStringLiteral("同步消息无效。"));
            return;
        }
        if (!can_paired_sync() || !authorize_pairing()) {
            send_error(envelope, p::ErrorCategory::kAuthorizationDenied, QStringLiteral("同步授权不可用。"));
            return;
        }
        const auto handler = m_paired_sync_handler;
        handler(message);
        return;  // callbacks may close the session
    }
    if (body.find("bootstrap") != nullptr && m_state == State::Ready) { serve_bootstrap(type, body); return; }
    if (serving() && m_serve->bootstrap && (type == p::MessageType::kTaskStatus || type == p::MessageType::kTaskResult || type == p::MessageType::kTaskCancel)) {
        send_error(envelope, p::ErrorCategory::kInvalidFrame, QStringLiteral("初始化确认必须包含快照绑定。")); return;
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
    } else if (type == p::MessageType::kCapabilityReport && m_state == State::Ready) {
        p::CapabilityReportMessage report;
        if (!p::from_json(body, report) ||
            !report.required_capabilities.unknown_names().empty()) {
            fail(QStringLiteral("对方设备能力信息无效")); return;
        }
        const bool revised = m_remote_capability_revision != report.revision;
        m_remote_capabilities = report.capabilities;
        m_remote_capability_revision = report.revision;
        if (revised || !can_read_files()) {
            // A new receive must not reuse a manifest from an older grant,
            // including when the capability names themselves are unchanged.
            m_manifest_ready = false;
            m_manifest_busy = false;
            if (m_receiving) {
                m_transfer_error = QStringLiteral("对端共享设置已变化，请重新读取清单。");
                stop_receive();
            }
        }
        publish_event(QStringLiteral("对端能力已刷新：%1")
            .arg(static_cast<int>(m_remote_capabilities.names.size())));
    } else if (type == p::MessageType::kManifestResponse && m_state == State::Ready && m_manifest_busy) {
        p::ManifestBatchMessage batch;
        // A negotiated daily sync must never interpret omitted/malformed fields
        // as an empty, first or last page. Preserve legacy reader compatibility.
        const auto* sequence = body.find("sequence");
        const auto* more = body.find("more");
        const auto* entries = body.find("entries");
        if (can_paired_sync() &&
            (!sequence || p::json_int64(sequence, -1) < 0 || !more || !more->is_bool() ||
             !entries || !entries->is_array() ||
             std::any_of(entries->as_array().begin(), entries->as_array().end(), [](const p::JsonValue& item) {
                 const auto* present = item.find("present");
                 const auto* size = item.find("size_bytes");
                 return (present && (!present->is_bool() || !present->as_bool())) ||
                        !size || p::json_int64(size, -1) < 0;
             }))) {
            fail(QStringLiteral("同步清单不完整。"));
            return;
        }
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
    } else if (type == p::MessageType::kManifestRequest && m_state == State::Ready) {
        serve_manifest(envelope, body);
    } else if (type == p::MessageType::kFileRequest && m_state == State::Ready) {
        serve_file(envelope, body);
    } else if (type == p::MessageType::kTaskStatus && m_state == State::Ready) {
        p::TaskStatusMessage status;
        if (!p::from_json(body, status)) { fail(QStringLiteral("任务状态消息无效")); return; }
        if (status.request == "query") {
            answer_query(envelope, status);
        } else {
            handle_ack(status);
        }
    } else if (type == p::MessageType::kTaskResult && m_state == State::Ready) {
        p::TaskResultMessage result;
        if (!p::from_json(body, result)) { fail(QStringLiteral("任务结果消息无效")); return; }
        if (!result.query_id.empty() && m_query_pending &&
            from_std(result.query_id) == m_query_id) {
            m_query_pending = false;
            m_reply_timer.stop();
            m_query_result.clear();
            for (const p::TaskQueryRecord& item : result.tasks) {
                NativeTaskRecord record;
                record.task_id = from_std(item.task_id);
                record.peer = peer_id();
                record.direction = from_std(item.direction);
                record.mapping_id = from_std(item.mapping_id);
                record.root_id = from_std(item.root_id);
                record.path = from_std(item.path);
                record.digest = from_std(item.digest);
                record.state = from_std(item.state);
                record.size_bytes = item.size_bytes;
                record.transferred_bytes = item.transferred_bytes;
                record.generation = item.generation;
                record.updated_utc = item.updated_utc;
                m_query_result.push_back(record);
            }
            publish_event(QStringLiteral("任务查询应答：query_id=%1 tasks=%2")
                .arg(m_query_id).arg(m_query_result.size()));
        } else if (serving()) {
            handle_result(result);
        } else {
            fail(QStringLiteral("当前连接状态不支持此操作"));
        }
    } else if (type == p::MessageType::kTaskCancel && m_state == State::Ready) {
        const std::string task_id = field_string(body, "task_id");
        if (serving() && from_std(task_id) == serving_task_id()) {
            QPointer<NativeSession> cancellationGuard(this);
            publish_event(QStringLiteral("文件中断：task=%1 接收方已取消").arg(serving_task_id()));
            if (cancellationGuard) finish_serve(QStringLiteral("failed"), QStringLiteral("接收方已取消"));
        } else {
            send_error(envelope, p::ErrorCategory::kTaskNotFound,
                       QStringLiteral("没有匹配的进行中任务。"));
        }
    } else if (type == p::MessageType::kFileEnd && m_state == State::Ready && m_receiving) {
        const auto field = [&](const char* name) { const auto* v = body.find(name); return v ? std::string(v->as_string()) : std::string{}; };
        const auto* stream = body.find("stream_id");
        const bool matches = field("task_id") == m_receive_snapshot.id.toStdString() &&
            field("mapping_id") == m_manifest.mapping_id &&
            field("root_id") == m_root_id.toStdString() &&
            field("path") == m_receiving_entry.path &&
            field("digest") == "sha256:" + m_receiving_entry.digest &&
            field("size_bytes") == std::to_string(m_receiving_entry.size_bytes) &&
            stream != nullptr && stream->as_int(-1) == static_cast<std::int64_t>(m_stream);
        if (!matches || !m_receive_requested || m_receive_finishing || !m_receive_worker ||
            !m_receive_worker->finish()) {
            if (m_terminal_receipt)
                send_error(m_envelope, p::ErrorCategory::kContentMismatch,
                           QStringLiteral("接收内容未通过校验，请重新接收。"));
            if (guard) fail(QStringLiteral("接收结果未通过校验，请重新接收。"));
            return;
        }
        m_receive_finishing = true;
    } else if (type == p::MessageType::kError && m_state == State::Ready &&
               (serving() || m_manifest_busy || m_receiving || m_query_pending || m_share_scan)) {
        p::ErrorMessage error;
        if (!p::from_json(body, error)) { fail(QStringLiteral("文件操作返回无效错误")); return; }
        const QString detail = QStringLiteral("对端返回错误：%1")
            .arg(QString::fromStdString(p::to_string(error.category)));
        if (m_share_scan) cancel_shared_manifest(detail, false);
        if (serving()) {
            m_transfer_error = detail;
            finish_serve(QStringLiteral("failed"), detail);
            if (!guard) return;
        }
        if (m_manifest_busy || m_receiving) {
            m_transfer_error = QStringLiteral("无法读取手机共享内容。请在手机上允许访问，并重新读取清单。");
            m_manifest_busy = false; m_manifest_ready = false; stop_receive();
        }
        if (m_query_pending) {
            m_query_pending = false;
            m_reply_timer.stop();
            m_query_error = detail;
            publish_event(m_query_error);
        }
    } else if (type == p::MessageType::kSessionClose) {
        m_state = State::Closed;
        stop_receive();
        m_socket.disconnectFromHost();
    } else { fail(QStringLiteral("当前连接状态不支持此操作")); }
}

void NativeSession::confirm_pairing(bool accepted) {
    QPointer<NativeSession> guard(this);
    if (m_state != State::AwaitingConfirmation) return;
    if (!accepted) { fail(QStringLiteral("本机拒绝配对")); return; }
    if (m_expected.isEmpty() && !m_local_confirmed && confirmation_code().isEmpty()) {
        fail(QStringLiteral("连接确认信息不完整")); return;
    }
    if (!m_local_confirmed) {
        m_local_confirmed = true;
        send_pair_confirmation();
    }
    if (guard) complete_pairing();
}

void NativeSession::complete_pairing() {
    if (m_state != State::AwaitingConfirmation || !m_local_confirmed || !m_remote_confirmed) return;
    QString error;
    // Reconnecting a remembered peer is a read-only trust check. Re-saving a
    // captured peer here could resurrect a revoke committed during the handshake.
    if (m_identity.peers.contains(peer_id())) {
        if (!authorize_pairing()) {
            fail(QStringLiteral("原有配对已撤销或无法核对，请重新确认配对。"));
            return;
        }
    } else if (!remember_native_peer(m_path, m_socket.peerCertificate(), true, true, &error)) {
        fail(error); return;
    }
    m_state = State::Ready;
    m_authorization_timer.start();
    m_timer.start(static_cast<int>(p::kInactivityTimeoutMs));
}

void NativeSession::send_pair_confirmation() {
    if (!m_local_confirmed || m_confirm_sent) return;
    m_confirm_sent = true;
    send_envelope(p::MessageType::kPairConfirm);
}

bool NativeSession::ping() {
    if (m_state != State::Ready) return false;
    QPointer<NativeSession> guard(this);
    send_envelope(p::MessageType::kPing);
    return guard && m_state == State::Ready;
}

QString NativeSession::confirmation_code() const {
    if (!m_hello || !m_compare) return {};
    const auto local = native_fingerprint(m_identity.certificate).toStdString();
    const auto remote = native_fingerprint(m_socket.peerCertificate()).toStdString();
    return QString::fromStdString(p::confirmation_code(m_initiator ? local : remote,
        m_initiator ? remote : local, m_envelope.session_id, m_envelope.request_id, m_nonce));
}

bool NativeSession::request_manifest() {
    if (m_state != State::Ready || m_bootstrap_live_hold || file_busy() || !m_remote_capabilities.has("file.read.manifest")) return false;
    m_manifest = {}; m_manifest_seen.clear(); m_root_id.clear(); m_manifest_sequence = 0; m_manifest_bytes = 0;
    m_manifest_ready = false; m_manifest_busy = true; m_transfer_error.clear(); m_received_path.clear();
    m_receive_snapshot = {};
    QPointer<NativeSession> guard(this);
    send_envelope(p::MessageType::kManifestRequest);
    return guard && m_state == State::Ready;
}

bool NativeSession::receive_file(std::size_t index, const QString& data_space) {
    if (m_state != State::Ready || m_bootstrap_live_hold || file_busy() || !m_manifest_ready || index >= m_manifest.entries.size() ||
        !can_read_files() || m_stream >= 4096) return false;
    m_transfer_error.clear(); m_received_path.clear(); m_receive_snapshot = {};
    m_receiving_entry = m_manifest.entries[index];
    m_receive_request = {data_space, peer_id(), from_std(m_manifest.mapping_id), m_root_id,
                         m_receiving_entry, ++m_receive_generation};
    m_receive_snapshot.total_bytes = m_receiving_entry.size_bytes;
    m_receive_capability_revision = m_remote_capability_revision;
    m_receiving = true; m_receive_requested = false; m_receive_finishing = false;
    m_receive_cancelling = false; m_receive_acked_chunks = 0;
    // Mark busy before scheduling. The immutable binding is checked again before
    // any file_request, ACK, verified receipt or result becomes visible.
    try {
        m_receive_worker = std::make_unique<NativeReceiveWorker>(m_receive_request, [this] {
            // The destructor joins this worker before QObject teardown, so the
            // receiver is alive throughout this nonblocking queued invocation.
            QMetaObject::invokeMethod(this, [this] { poll_receive(); }, Qt::QueuedConnection);
        });
    } catch (const std::exception&) {
        m_receiving = false;
        m_transfer_error = QStringLiteral("无法启动接收后台任务，请稍后重试。");
        return false;
    }
    m_receive_timer.start();
    return true;
}

std::optional<NativeTaskRecord> NativeSession::verified_receive_record() const {
    NativeTaskRecord record;
    if (m_received_path.isEmpty() || !m_transfer_error.isEmpty() || !m_tasks ||
        !m_tasks->find(m_receive_snapshot.id, &record) || record.direction != QStringLiteral("receive") ||
        record.state != QStringLiteral("verified") || record.peer != peer_id() ||
        record.staged_content_path != m_received_path || record.size_bytes != record.transferred_bytes)
        return std::nullopt;
    return record;
}

bool NativeSession::receive_binding_current() const {
    return m_state == State::Ready && can_read_files() && m_manifest_ready &&
        !m_receive_cancelling && m_receive_request.generation == m_receive_generation &&
        m_receive_capability_revision == m_remote_capability_revision &&
        m_receive_request.peer == peer_id() && m_receive_request.mapping == from_std(m_manifest.mapping_id) &&
        m_receive_request.root == m_root_id;
}

void NativeSession::stop_receive() {
    if (!m_receive_worker || m_receive_cancelling) return;
    ++m_receive_generation;
    if (m_receive_requested) {
        m_retired_receive_stream = m_stream;
        m_retired_receive_task = m_receive_snapshot.id;
    }
    m_receive_cancelling = true;
    m_receiving = false;
    m_received_path.clear();
    m_receive_worker->cancel();
    // Keep the worker and its per-task lock until the background thread drains.
    m_receive_timer.start();
}

void NativeSession::poll_receive() {
    if (!m_receive_worker) { m_receive_timer.stop(); return; }
    m_receive_snapshot = m_receive_worker->snapshot();
    const auto snapshot = m_receive_snapshot;
    if (!receive_binding_current()) {
        stop_receive();
        if (snapshot.drained) {
            if (m_receive_requested)
                upsert_receive_record(snapshot.id, QStringLiteral("interrupted"), snapshot.bytes, snapshot.path);
            m_receive_worker.reset(); m_receive_timer.stop();
            m_receiving = false;
        }
        return;
    }
    using Phase = NativeReceiveWorker::Phase;
    if (snapshot.phase == Phase::Failed || snapshot.phase == Phase::Cancelled) {
        if (!snapshot.drained) return;
        m_transfer_error = snapshot.error.isEmpty() ? QStringLiteral("接收已取消。") : snapshot.error;
        const bool had_request = m_receive_requested;
        // Persist the terminal receive fact before releasing the drained worker.
        // fail() cannot recover its task identity after the worker is reset.
        if (had_request)
            upsert_receive_record(snapshot.id, snapshot.phase == Phase::Cancelled
                ? QStringLiteral("interrupted") : QStringLiteral("failed"), snapshot.bytes, snapshot.path);
        m_receiving = false;
        m_receive_worker.reset(); m_receive_timer.stop();
        if (had_request) fail(m_transfer_error);
        return;
    }
    if (snapshot.phase == Phase::Complete) {
        if (!snapshot.drained) return;
        upsert_receive_record(snapshot.id, QStringLiteral("verified"), snapshot.bytes, snapshot.path);
        const bool terminal_receipt = m_terminal_receipt && m_receive_requested;
        m_receiving = false;
        m_receive_worker.reset(); m_receive_timer.stop();
        if (!m_transfer_error.isEmpty()) return;
        m_received_path = snapshot.path;
        if (terminal_receipt) {
            p::TaskResultMessage receipt;
            receipt.envelope = m_envelope; receipt.envelope.task_id = snapshot.id.toStdString();
            receipt.mapping_id = m_manifest.mapping_id;
            receipt.state = p::TaskState::kCompleted; receipt.generation = 0;
            receipt.outcome = "verified"; receipt.digest = "sha256:" + m_receiving_entry.digest;
            receipt.size_bytes = m_receiving_entry.size_bytes;
            receipt.transferred_bytes = snapshot.bytes;
            send(p::MessageType::kTaskResult, p::to_json(receipt));
        }
        return;
    }
    if (snapshot.phase != Phase::Ready) return;
    if (!m_receive_requested) {
        upsert_receive_record(snapshot.id, QStringLiteral("pending"), 0, snapshot.path);
        if (!m_transfer_error.isEmpty()) { stop_receive(); return; }
        auto envelope = m_envelope; envelope.task_id = snapshot.id.toStdString();
        auto object = p::to_json(envelope, p::MessageType::kFileRequest).as_object();
        object.emplace_back("mapping_id", p::JsonValue::string(m_manifest.mapping_id));
        object.emplace_back("root_id", p::JsonValue::string(m_root_id.toStdString()));
        object.emplace_back("path", p::JsonValue::string(m_receiving_entry.path));
        object.emplace_back("digest", p::JsonValue::string("sha256:" + m_receiving_entry.digest));
        object.emplace_back("size_bytes", p::JsonValue::string(std::to_string(m_receiving_entry.size_bytes)));
        object.emplace_back("stream_id", p::JsonValue::integer(++m_stream));
        m_chunk_sequence = 0; m_receive_requested = true;
        send(p::MessageType::kFileRequest, p::JsonValue::object(std::move(object)));
    } else if (snapshot.written_chunks > m_receive_acked_chunks) {
        m_receive_acked_chunks = snapshot.written_chunks;
        p::TaskStatusMessage acknowledgement;
        acknowledgement.envelope = m_envelope; acknowledgement.envelope.task_id = snapshot.id.toStdString();
        acknowledgement.mapping_id = m_manifest.mapping_id;
        acknowledgement.state = p::TaskState::kPreTransfer;
        acknowledgement.transferred_bytes = snapshot.bytes;
        acknowledgement.total_bytes = m_receiving_entry.size_bytes;
        acknowledgement.progress_percent = m_receiving_entry.size_bytes == 0 ? 100 :
            static_cast<std::uint8_t>(snapshot.bytes * 100 / m_receiving_entry.size_bytes);
        QPointer<NativeSession> guard(this);
        send(p::MessageType::kTaskStatus, p::to_json(acknowledgement));
        if (!guard || m_state != State::Ready) return;
        m_timer.start(static_cast<int>(p::kInactivityTimeoutMs));
    }
}

bool NativeSession::cancel_transfer() {
    if (m_share_scan) {
        cancel_shared_manifest(QStringLiteral("共享扫描已由本机取消。"));
        return true;
    }
    if (m_state != State::Ready || !m_receiving || !m_receive_worker) return false;
    const QString task_id = m_receive_snapshot.id;
    const bool requested = m_receive_requested;
    QPointer<NativeSession> guard(this);
    stop_receive();
    if (requested) {
        auto envelope = m_envelope; envelope.task_id = task_id.toStdString();
        auto object = p::to_json(envelope, p::MessageType::kTaskCancel).as_object();
        object.emplace_back("mapping_id", p::JsonValue::string(m_manifest.mapping_id));
        send(p::MessageType::kTaskCancel, p::JsonValue::object(std::move(object)));
    }
    if (!guard) return true;
    publish_event(QStringLiteral("接收中断：task=%1 正在安全取消").arg(task_id));
    return true;
}

bool NativeSession::report_capabilities() {
    QPointer<NativeSession> guard(this);
    if (m_share_scan && !shared_scan_authorized())
        cancel_shared_manifest(QStringLiteral("共享授权已撤销，扫描结果已丢弃。"), true, p::ErrorCategory::kAuthorizationDenied);
    if (!guard || m_state != State::Ready) return false;
    if (serving() && !serving_grant_authorized()) stop_unauthorized_serve();
    if (!guard || m_state != State::Ready) return false;
    p::CapabilityReportMessage report;
    report.envelope = m_envelope;
    report.revision = ++m_capability_revision;
    report.capabilities = advertised_capabilities();
    send(p::MessageType::kCapabilityReport, p::to_json(report));
    return guard && m_state == State::Ready;
}

bool NativeSession::peer_can(std::string_view capability) const {
    return m_state == State::Ready && m_remote_capabilities.has(capability);
}

void NativeSession::set_paired_sync_endpoint(std::function<bool()> ready, PairedSyncHandler handler) {
    m_paired_sync_ready = std::move(ready);
    m_paired_sync_handler = std::move(handler);
    if (m_state == State::Ready) report_capabilities();
}

bool NativeSession::can_paired_sync() const {
    return m_state == State::Ready && !m_bootstrap_live_hold && !m_bootstrap_pending &&
        !m_local_capture && !m_local_capture_waiting && m_paired_sync_ready &&
        m_paired_sync_handler && m_paired_sync_ready() &&
        p::operation_available(m_remote_capabilities, p::capability::kPairedSyncApplyV1);
}

bool NativeSession::send_paired_sync(p::PairedSyncMessage message) {
    if (!can_paired_sync()) return false;
    message.envelope = m_envelope;
    message.envelope.task_id = message.binding.operation_id;
    auto body = p::paired_sync_to_json(message);
    if (body.is_null()) return false;
    const auto type = message.op == p::PairedSyncOp::kReceipt
        ? p::MessageType::kTaskResult : p::MessageType::kTaskStatus;
    QPointer<NativeSession> guard(this);
    send(type, body);
    return guard && m_state == State::Ready;
}

void NativeSession::set_paired_whole_endpoint(std::function<bool()> ready, PairedWholeHandler handler) {
    m_paired_whole_ready=std::move(ready);
    m_paired_whole_handler=std::move(handler);
    if (m_state==State::Ready) report_capabilities();
}

bool NativeSession::can_paired_whole() const {
    return m_state==State::Ready && m_local_confirmed && !m_bootstrap_live_hold &&
        !m_bootstrap_pending && !m_local_capture && !m_local_capture_waiting && m_paired_whole_ready &&
        m_paired_whole_handler && m_paired_file_handler && m_paired_whole_ready() &&
        p::operation_available(m_remote_capabilities,p::capability::kPairedWhole);
}

bool NativeSession::send_attached_extras(const QJsonObject& payload) {
    if (m_state != State::Ready || !m_local_confirmed || !authorize_pairing()) return false;
    QJsonObject outer;
    outer.insert(QStringLiteral("request_id"), QString::fromStdString(m_envelope.request_id));
    outer.insert(QStringLiteral("task_id"), payload.value(QStringLiteral("id")).toString());
    outer.insert(QStringLiteral("attached_extras"), payload);
    const std::string raw = QJsonDocument(outer).toJson(QJsonDocument::Compact).toStdString();
    const auto parsed = p::parse_json(raw);
    if (!parsed) return false;
    QPointer<NativeSession> guard(this);
    send(p::MessageType::kTaskStatus, *parsed);
    return guard && m_state == State::Ready;
}

bool NativeSession::send_paired_whole(p::PairedWholeMessage message) {
    if (!can_paired_whole() || !authorize_pairing()) return false;
    message.envelope=m_envelope;
    message.envelope.task_id=message.id;
    const auto body=p::paired_whole_to_json(message);
    if (body.is_null()) return false;
    QPointer<NativeSession> guard(this);
    send(p::paired_whole_response(message.op)?p::MessageType::kTaskResult:p::MessageType::kTaskStatus,body);
    return guard && m_state==State::Ready;
}

bool NativeSession::send_paired_file(p::PairedFileMessage message) {
    if (!can_paired_whole() || !authorize_pairing()) return false;
    message.envelope=m_envelope;
    message.envelope.task_id=message.id;
    const auto body=p::paired_file_to_json(message);
    if (body.is_null()) return false;
    QPointer<NativeSession> guard(this);
    send(p::paired_file_response(message.op)?p::MessageType::kTaskResult:p::MessageType::kTaskStatus,body);
    return guard && m_state==State::Ready;
}

bool NativeSession::serving() const { return m_serve != nullptr && m_serve->active; }

QString NativeSession::serving_task_id() const {
    return m_serve != nullptr ? m_serve->task_id : QString{};
}

bool NativeSession::share_mapping(NativeShareMapping* mapping) const {
    return m_shares != nullptr && m_shares->mapping(peer_id(), mapping);
}

void NativeSession::upsert_receive_record(const QString& task_id, const QString& state,
                                          quint64 transferred,
                                          const QString& staged_content_path) {
    if (m_tasks == nullptr || task_id.isEmpty()) return;
    NativeTaskRecord record;
    record.task_id = task_id;
    record.peer = m_receive_request.peer;
    record.direction = QStringLiteral("receive");
    record.mapping_id = m_receive_request.mapping;
    record.root_id = m_receive_request.root;
    record.path = from_std(m_receiving_entry.path);
    record.digest = QStringLiteral("sha256:") + from_std(m_receiving_entry.digest);
    record.staged_content_path = staged_content_path;
    record.state = state;
    record.size_bytes = m_receiving_entry.size_bytes;
    record.transferred_bytes = transferred;
    record.generation = 0;
    record.updated_utc = now_utc_ns();
    QString error;
    if (!m_tasks->upsert(record, &error)) m_transfer_error = error;
}

bool NativeSession::begin_bootstrap_live_hold(TavernRunner& runner, TaskController& tasks,
    std::shared_ptr<const NativeShareStore> grants, const QString& job, const QString& user,
    QString* error, std::uint32_t timeout_ms) {
    if (error) *error = QStringLiteral("暂时无法安全暂停源酒馆，本次未开始捕获。");
    if (QThread::currentThread() != thread() || m_state != State::Ready || !m_local_confirmed || peer_id().isEmpty() || file_busy() ||
        m_bootstrap_live_hold || m_bootstrap_pause || !grants || grants.get() != m_shares) return false;
    // Locally selected task-store sibling, never a peer-supplied path. This is
    // only a conservative admission check; records never authorize deletion.
    if (!m_tasks) return false;
    const auto parent = QFileInfo(QFileInfo(m_tasks->record_path()).absolutePath()).canonicalFilePath();
    if (parent.isEmpty()) return false;
    const auto directory = QDir(parent).filePath(QStringLiteral("snapshot-intents"));
    {
        const auto permit = grants->authorize(peer_id(), nullptr);
        if (!permit) return false;
        const auto source = QFileInfo(permit->mapping().root_path).canonicalFilePath();
        if (source.isEmpty()) return false;
#ifdef _WIN32
        constexpr auto sensitivity = Qt::CaseInsensitive;
#else
        constexpr auto sensitivity = Qt::CaseSensitive;
#endif
        const auto prefix = source.endsWith(QLatin1Char('/')) ? source : source + QLatin1Char('/');
        if (directory.compare(source, sensitivity) == 0 || directory.startsWith(prefix, sensitivity)) {
            if (error) *error = QStringLiteral("快照恢复记录位置不能位于共享源目录内。");
            return false;
        }
    } // The runner independently rechecks the same current grant before live IPC.
    std::string recovery_error;
#ifdef _WIN32
    const std::filesystem::path recovery_path(directory.toStdWString());
#else
    const std::filesystem::path recovery_path(directory.toUtf8().constData());
#endif
    auto recovery = detail::VssIntentAdmission::acquire(recovery_path, recovery_error);
    if (!recovery) {
        if (error) *error = QStringLiteral("快照恢复记录未完成、被占用或无法安全读取。本次未开始捕获，源酒馆未暂停。");
        return false;
    }
    auto hold = std::make_unique<ManagedLiveSourceHold>(runner, tasks, nullptr, std::move(recovery));
    if (!hold->begin(job, user, std::move(grants), peer_id(), timeout_ms)) return false;
    m_bootstrap_live_hold = std::move(hold);
    if (error) error->clear();
    return true;
}
bool NativeSession::start_local_bootstrap_capture(TavernRunner& runner, TaskController& tasks,
    std::shared_ptr<const NativeShareStore> grants, const QString& requested_user,
    const p::BootstrapMessage& requested_prepare, QString* error) {
    // UAC may dispatch nested events: never retain references to caller state.
    const auto user=requested_user;
    const auto prepare=requested_prepare;
    std::string reason;
    NativeShareMapping mapping; NativeIdentity identity; QString detail;
    const std::set<std::string> categories(prepare.categories.begin(),prepare.categories.end());
    if (QThread::currentThread()!=thread() || m_local_capture || m_state!=State::Ready ||
        !m_local_confirmed || !p::validate_bootstrap(prepare,&reason) ||
        prepare.op!="prepare" || prepare.version!=2 || prepare.tree_policy!=p::kBootstrapTreePolicyV2 ||
        !prepare.source_relative.empty() || prepare.categories.size()!=4 ||
        categories!=std::set<std::string>{"source","user_data","plugins","other"} ||
        !grants || grants.get()!=m_shares || !share_mapping(&mapping) ||
        mapping.mapping_id.toStdString()!=prepare.mapping_id || mapping.root_id.toStdString()!=prepare.root_id ||
        !load_native_identity(m_path,&identity,&detail) || !identity.peers.contains(peer_id()) ||
        identity.peers.value(peer_id()).certificate_sha256!=native_fingerprint(m_socket.peerCertificate())) {
        if(error)*error=QStringLiteral("本地完整树作业参数、配对或当前授权无效。");
        return false;
    }
    std::string permissionError;
    std::shared_ptr<PreparedOwnedHelper> preparedHelper;
    if(!OwnedHelperProcess::capture_permissions_available(permissionError)) {
        if(permissionError!="snapshot-permission-required") {
            if(error)*error=QStringLiteral("无法确认 Windows 快照权限，本次尚未暂停页面。错误：")+QString::fromStdString(permissionError);
            return false;
        }
        // UAC must finish before begin_bootstrap_live_hold starts its fixed
        // save/freeze deadline. Do not elevate the GUI or renew a source hold.
        const QPointer<NativeSession> guard(this);
        const QPointer<TavernRunner> runner_guard(&runner);
        const QPointer<TaskController> tasks_guard(&tasks);
        const auto source_spec=runner.spec();
        const auto source_status=runner.status();
        const auto preparation=++m_capture_preparation_generation;
        m_bootstrap_prepare=prepare;
        m_local_capture_completed=false;
        m_local_capture_detail.clear();
        m_local_capture=true;
        preparedHelper=OwnedHelperProcess::prepare_elevated_capture(permissionError);
        if(!guard)return false;
        if(preparation!=m_capture_preparation_generation)return false;
        const bool still_requested=m_local_capture;
        m_local_capture=false;
        NativeShareMapping after;
        NativeIdentity after_identity;
        if(!preparedHelper || !still_requested || !runner_guard || !tasks_guard ||
           tasks_guard->busy() || !source_spec || !runner_guard->spec() ||
           runner_guard->spec()->instance_id!=source_spec->instance_id ||
           runner_guard->spec()->instance_directory!=source_spec->instance_directory ||
           runner_guard->spec()->data_directory!=source_spec->data_directory ||
           runner_guard->spec()->verified_candidate!=source_spec->verified_candidate ||
           !runner_guard->status().process_managed ||
           runner_guard->status().generation!=source_status.generation ||
           runner_guard->status().intent_version!=source_status.intent_version ||
           m_state!=State::Ready || !m_local_confirmed ||
           !share_mapping(&after) || !same_native_share_grant(mapping,after) ||
           !load_native_identity(m_path,&after_identity,&detail) || !after_identity.peers.contains(peer_id()) ||
           after_identity.peers.value(peer_id()).certificate_sha256!=native_fingerprint(m_socket.peerCertificate())) {
            if(error)*error=permissionError=="snapshot-elevation-cancelled"
                ? QStringLiteral("已取消快照辅助程序提权，源酒馆未暂停。")
                : QStringLiteral("快照辅助程序未就绪或授权已改变，源酒馆未暂停。错误：")+QString::fromStdString(permissionError);
            return false;
        }
    }
    if(!begin_bootstrap_live_hold(runner,tasks,std::move(grants),from_std(prepare.job_id),user,error))return false;
    m_prepared_capture_helper=std::move(preparedHelper);
    m_local_capture=true;m_local_capture_waiting=true;m_local_capture_completed=false;
    m_local_capture_detail.clear();m_bootstrap_prepare=prepare;m_bootstrap_mapping=mapping;
    m_local_capture_timer.start();
    return true;
}
bool NativeSession::start_stopped_bootstrap_capture(const p::BootstrapMessage& prepare,
    const QString& source, std::function<bool()> stopped, QString* error) {
#if defined(STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED)
    NativeShareMapping mapping;
    if (!stopped || !stopped()) return reject_bootstrap_publication(error, QStringLiteral("desktop_not_stopped"));
    if (!m_remote_bootstrap_request || p::bootstrap_to_json(*m_remote_bootstrap_request) != p::bootstrap_to_json(prepare) ||
        m_state != State::Ready || file_busy() || !share_mapping(&mapping) ||
        mapping.root_path != QFileInfo(source).canonicalFilePath() || prepare.version != 2 ||
        !p::bootstrap_negotiated(advertised_capabilities(), m_remote_capabilities, 2))
        return reject_bootstrap_publication(error, QStringLiteral("初始化请求或目录授权已失效"));
    if (!m_bootstrap) m_bootstrap = std::make_unique<NativeBootstrapSource>(QDir(QFileInfo(m_path).absolutePath()).filePath("bootstrap-index"));
    const auto encoded = p::bootstrap_to_json(prepare);
    const auto body = QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(*encoded.find("bootstrap")))).object();
    if (!m_bootstrap->start_stopped_directory(mapping, body, std::move(stopped), error)) return false;
    m_remote_bootstrap_request.reset();
    m_bootstrap_prepare = prepare; m_bootstrap_mapping = mapping; m_bootstrap_ready = {};
    m_stopped_capture = true; m_bootstrap_pending = true; m_bootstrap_timer.start();
    return true;
#else
    Q_UNUSED(prepare); Q_UNUSED(source); Q_UNUSED(stopped);
    return reject_bootstrap_publication(error, QStringLiteral("停服初始化未启用"));
#endif
}
void NativeSession::cancel_stopped_bootstrap(const QString& job) {
    if (!bootstrap_request_pending(job) && (!m_stopped_capture || from_std(m_bootstrap_prepare.job_id) != job)) return;
    const auto binding = m_remote_bootstrap_request ? *m_remote_bootstrap_request : m_bootstrap_prepare;
    p::ErrorMessage error; error.envelope = binding.envelope;
    error.category = p::ErrorCategory::kAuthorizationDenied; error.detail = "cancelled";
    send(p::MessageType::kError, p::bootstrap_error_to_json(error, binding));
    cancel_bootstrap(QStringLiteral("初始化已取消"));
}

bool NativeSession::start_authorized_bootstrap_capture(TavernRunner& runner,TaskController& tasks,
    std::shared_ptr<const NativeShareStore> grants,const QString& user,
    const p::BootstrapMessage& prepare,QString* error) {
    if(!m_remote_bootstrap_request ||
       p::bootstrap_to_json(*m_remote_bootstrap_request)!=p::bootstrap_to_json(prepare) ||
       !p::bootstrap_negotiated(advertised_capabilities(),m_remote_capabilities,prepare.version))
        return reject_bootstrap_publication(error,QStringLiteral("手机请求已取消、改变或尚未通过正式验收。"));
    if(!start_local_bootstrap_capture(runner,tasks,std::move(grants),user,prepare,error))return false;
    m_remote_capture=true;m_remote_bootstrap_request.reset();
    return true;
}
void NativeSession::cancel_local_bootstrap_capture(const QString& job_id) {
    if(QThread::currentThread()!=thread() || !m_local_capture ||
       job_id!=from_std(m_bootstrap_prepare.job_id))return;
    m_local_capture_detail=QStringLiteral("本地作业所有者已取消捕获，未发布。");
    reset_bootstrap_state();
}
void NativeSession::poll_local_bootstrap_capture() {
    const auto failCapture=[this](const QString& detail) {
        const bool remote=m_remote_capture;const auto binding=m_bootstrap_prepare;
        m_local_capture_detail=detail;reset_bootstrap_state();
        if(remote) {p::ErrorMessage error;error.envelope=binding.envelope;
            error.category=p::ErrorCategory::kAuthorizationDenied;error.detail=logged_user_error(detail).toStdString();
            send(p::MessageType::kError,p::bootstrap_error_to_json(error,binding));}
    };
    if(!m_local_capture_waiting){m_local_capture_timer.stop();return;}
    NativeShareMapping mapping; NativeIdentity identity; QString error;
    if(m_state!=State::Ready || !m_bootstrap_live_hold || !share_mapping(&mapping) ||
       !same_native_share_grant(mapping,m_bootstrap_mapping) ||
       !load_native_identity(m_path,&identity,&error) || !identity.peers.contains(peer_id()) ||
       identity.peers.value(peer_id()).certificate_sha256!=native_fingerprint(m_socket.peerCertificate()) ||
       m_bootstrap_live_hold->phase()==ManagedLiveSourceHold::Phase::Invalidated ||
       m_bootstrap_live_hold->phase()==ManagedLiveSourceHold::Phase::Released) {
        const auto detail=m_bootstrap_live_hold ? m_bootstrap_live_hold->failure_detail() : QString{};
        failCapture(detail.isEmpty() ? QStringLiteral("本地捕获持有已取消、超时或授权失效。") : detail);return;
    }
    // The holder owns and monitors the original deadline. Never reacquire or
    // renew it while waiting for the managed writer observation.
    if(!m_bootstrap_live_hold->observed())return;
    m_local_capture_timer.stop();m_local_capture_waiting=false;
    const auto request=m_bootstrap_prepare;
    if(!prepare_bootstrap(mapping,request,&error)) {
        failCapture(error);return;
    }
}
bool NativeSession::recheck_bootstrap_live_hold() {
    return m_bootstrap_live_hold && m_bootstrap_live_hold->recheck();
}
void NativeSession::cancel_bootstrap_live_hold() {
    // Invalidated owner remains attached until the connection closes: there is
    // no fallback from failed live qualification to the legacy stopped path.
    if (m_bootstrap_live_hold) m_bootstrap_live_hold->cancel();
}

void NativeSession::attach_bootstrap_pause(ManagedSourcePause* pause) {
    if (m_bootstrap_pause == pause) return;
    if (m_bootstrap_live_hold) { cancel_bootstrap_live_hold(); return; }
    m_bootstrap_pause = pause;
    cancel_bootstrap(QStringLiteral("初始化停止租约已换绑"));
}

void NativeSession::reset_bootstrap_state() {
    const bool stopped = m_stopped_capture;
    m_stopped_capture = false;
    m_bootstrap_verified_files = 0;
    m_bootstrap_verified_bytes = 0;
    m_bootstrap_speed_window_ms = 0;
    m_bootstrap_speed_window_bytes = 0;
    m_bootstrap_speed_bps = 0.0;
    m_bootstrap_last_progress_ms = 0;
    m_bootstrap_auth_verified_ms = 0;
    if (stopped && m_stopped_observer) {
        const QString reason = !m_local_capture_detail.isEmpty()
                                   ? m_local_capture_detail
                                   : (!m_error.isEmpty() ? m_error
                                                         : QStringLiteral("初始化已取消或连接已断开"));
        m_stopped_observer(QStringLiteral("failed"), false, reason, 0);
    }
    ++m_capture_preparation_generation;
    m_prepared_capture_helper.reset();
    m_local_capture_timer.stop();
    m_remote_bootstrap_request.reset();
    if(m_local_capture) {
        // Queue after state invalidation; a handler may delete this session.
        const auto handler=m_local_capture_handler;
        const auto completed=m_local_capture_completed;
        const auto detail=m_local_capture_detail.isEmpty()
            ? QStringLiteral("本地捕获已取消，未发布。") : m_local_capture_detail;
        m_local_capture=false;m_local_capture_waiting=false;m_local_capture_completed=false;
        m_local_capture_detail.clear();
        if(handler&&!m_remote_capture)QTimer::singleShot(0,this,[handler,completed,detail]{handler(completed,detail);});
    }
    m_remote_capture=false;
    cancel_bootstrap_live_hold();
    // No event callbacks: revoke the old context before any error/terminal event
    // can delete this session or synchronously establish a replacement job.
    if (m_bootstrap) {
        m_bootstrap->cancel();
        QString ignored;
        if(!m_bootstrap->discard_current_private_index(&ignored) && m_bootstrap->busy()) {
            // Do not block the owner event loop while its worker drains. Bind
            // the deferred cleanup to this exact instance and snapshot only.
            const auto source=m_bootstrap.get(); const auto snapshot=source->snapshot();
            auto* cleanup=new QTimer(this);cleanup->setInterval(100);
            QObject::connect(cleanup,&QTimer::timeout,this,[this,source,snapshot,cleanup] {
                if(!m_bootstrap || m_bootstrap.get()!=source || source->snapshot()!=snapshot) {cleanup->deleteLater();return;}
                if(source->busy()) return;
                QString detail;source->discard_current_private_index(&detail);
                cleanup->deleteLater();
            });
            cleanup->start();
        }
    }
    m_bootstrap_timer.stop();
    m_bootstrap_pending = false;
    m_bootstrap_prepare = {};
    m_bootstrap_ready = {};
    m_bootstrap_mapping = {};
}

void NativeSession::cancel_bootstrap(const QString& detail) {
    reset_bootstrap_state();
    if (serving() && m_serve->bootstrap)
        finish_serve(QStringLiteral("interrupted"), detail);
}

void NativeSession::handle_disconnected() {
    m_authorization_timer.stop();
    m_timer.stop();
    m_reply_timer.stop();
    if (m_error.isEmpty()) {
        const QString sockErr = m_socket.errorString().trimmed();
        QString extra = QStringLiteral("socketError=%1, pendingTx=%2 B")
                            .arg(static_cast<int>(m_socket.error()))
                            .arg(m_socket.bytesToWrite());
        if (serving() && m_serve->bootstrap) {
            extra += QStringLiteral(", sent=%1, acked=%2, total=%3")
                         .arg(m_serve->sent)
                         .arg(m_serve->acked)
                         .arg(m_serve->size);
        }
        m_error = sockErr.isEmpty()
                      ? QStringLiteral("连接已断开（对端关闭连接；%1）").arg(extra)
                      : QStringLiteral("连接已断开（%1；%2）").arg(sockErr, extra);
    }
    reset_bootstrap_state();
    cancel_shared_manifest(QStringLiteral("连接已断开"), false);
    stop_receive();
    if (m_state != State::Failed) m_state = State::Closed;
    if (serving()) finish_serve(QStringLiteral("interrupted"), QStringLiteral("连接已断开"));
}

bool NativeSession::bootstrap_context_matches(QString* error) const {
    if (m_bootstrap_live_hold && !m_bootstrap_live_hold->authorize_publication(error)) return false;
    const auto& prepare = m_bootstrap_prepare;
    const auto& ready = m_bootstrap_ready;
    if (m_state != State::Ready || m_bootstrap_pending || !m_bootstrap || (!m_bootstrap_pause&&!m_bootstrap_live_hold&&!m_stopped_capture) ||
        !m_bootstrap_mapping.active || m_bootstrap_mapping.peer.isEmpty() ||
        m_bootstrap_mapping.peer != peer_id() || m_bootstrap_mapping.root_path.isEmpty() ||
        m_bootstrap_mapping.grant_token.isEmpty() || m_bootstrap_mapping.authorized_ns <= 0 ||
        (prepare.op != "prepare" && prepare.op != "resume") || !p::validate_bootstrap(prepare) ||
        ready.op != "ready" || !p::validate_bootstrap(ready) ||
        prepare.envelope.version != m_envelope.version ||
        prepare.envelope.session_id != m_envelope.session_id ||
        prepare.envelope.request_id != m_envelope.request_id ||
        !same_bootstrap_binding(prepare, ready) ||
        prepare.mapping_id != m_bootstrap_mapping.mapping_id.toStdString() ||
        prepare.root_id != m_bootstrap_mapping.root_id.toStdString() ||
        (prepare.op == "resume" && prepare.snapshot_id != ready.snapshot_id) ||
        ready.scope_digest != p::bootstrap_scope_digest(prepare) || ready.total_bytes > prepare.max_bytes) {
        return reject_bootstrap_publication(error, QStringLiteral("初始化发布上下文、授权范围或预算不匹配。"));
    }
    return true;
}

bool NativeSession::bootstrap_binary_publication_allowed(quint32 stream, QString* error) const {
    // An unowned/wrong stream must not turn bootstrap bytes into ordinary share
    // traffic. The surrounding caller retains its share and identity permits.
    if (!serving() || !stream || stream != m_serve->stream)
        return reject_bootstrap_publication(error, QStringLiteral("文件块没有匹配的活动流。"));
    if (!m_serve->bootstrap) return true;
    if (!bootstrap_context_matches(error)) return false;
    const auto& request = m_serve->bootstrap_request;
    if (request.op != "file_request" || !p::validate_bootstrap(request) ||
        !same_bootstrap_binding(request, m_bootstrap_ready) ||
        request.snapshot_id != m_bootstrap_ready.snapshot_id || request.stream_id != stream ||
        !same_native_share_grant(m_serve->source_mapping, m_bootstrap_mapping) ||
        request.job_id != m_serve->task_id.toStdString() ||
        request.mapping_id != m_serve->mapping_id.toStdString() ||
        request.root_id != m_serve->root_id.toStdString() ||
        request.entry.entry_id >= (m_bootstrap_ready.version==2?m_bootstrap_ready.total_entries:m_bootstrap_ready.total_files) ||
        request.entry.path != m_serve->path.toStdString() || request.entry.size_bytes != m_serve->size ||
        request.entry.digest != "sha256:" + m_serve->digest_hex.toStdString() ||
        m_serve->sent > m_serve->size || m_serve->size > m_bootstrap_prepare.max_file_bytes ||
        m_serve->size > m_bootstrap_ready.total_bytes ||
        std::find(m_bootstrap_prepare.categories.begin(), m_bootstrap_prepare.categories.end(),
                  request.entry.category) == m_bootstrap_prepare.categories.end()) {
        return reject_bootstrap_publication(error, QStringLiteral("初始化文件、活动流或源授权不匹配。"));
    }
    return bootstrap_publication_allowed(m_bootstrap_mapping, m_bootstrap_prepare, error);
}

bool NativeSession::bootstrap_control_publication_allowed(p::MessageType type,
    const p::JsonValue& body, QString* error) const {
    // encode_control does not bind the body's kind to the frame type. Exempt
    // only the canonical diagnostic projection, never arbitrary error-framed
    // content. Malformed requests may still need an incomplete job binding.
    if (type == p::MessageType::kError) {
        p::ErrorMessage diagnostic;
        if (!p::from_json(body, diagnostic))
            return reject_bootstrap_publication(error, QStringLiteral("错误消息类型或诊断字段不匹配。"));
        auto projection = p::to_json(diagnostic).as_object();
        if (const auto* binding = body.find("bootstrap"))
            projection.emplace_back("bootstrap", bootstrap_error_binding(*binding));
        if (body != p::JsonValue::object(std::move(projection)))
            return reject_bootstrap_publication(error, QStringLiteral("错误消息包含非规范诊断字段。"));
        return true;
    }
    if (!body.find("bootstrap")) {
        if (type == p::MessageType::kFileEnd && serving() && m_serve->bootstrap)
            return reject_bootstrap_publication(error, QStringLiteral("初始化文件结束消息缺少快照绑定。"));
        return true;
    }
    if (type == p::MessageType::kTaskStatus && m_bootstrap_pending) {
        if (const auto* b = body.find("bootstrap"); b && field_string(*b, "op") == "progress") {
            return true;
        }
    }
    p::BootstrapMessage message;
    if (!p::bootstrap_from_json(body, type, message))
        return reject_bootstrap_publication(error, QStringLiteral("初始化发布消息类型或操作不匹配。"));
    // The codec accepts extension fields. Cancellation is exempt only when its
    // complete payload equals the canonical, content-free cancel projection.
    if (message.op == "cancel") {
        if (body != p::bootstrap_to_json(message))
            return reject_bootstrap_publication(error, QStringLiteral("初始化取消消息包含非规范字段。"));
        return true;
    }
    if (message.op != "ready" && message.op != "page" && message.op != "file_end" && message.op != "complete") {
        return reject_bootstrap_publication(error, QStringLiteral("初始化发布消息类型或操作不匹配。"));
    }
    if (!bootstrap_context_matches(error)) return false;
    if (!same_bootstrap_binding(message, m_bootstrap_ready) ||
        message.snapshot_id != m_bootstrap_ready.snapshot_id)
        return reject_bootstrap_publication(error, QStringLiteral("初始化发布消息与当前作业或快照不匹配。"));
    if (message.op == "file_end") {
        if (!serving() || !m_serve->bootstrap || message.entry != m_serve->bootstrap_request.entry ||
            message.stream_id != m_serve->stream || m_serve->sent != m_serve->size || !m_serve->hash_done)
            return reject_bootstrap_publication(error, QStringLiteral("初始化文件结束消息与活动流不匹配。"));
        return bootstrap_binary_publication_allowed(message.stream_id, error);
    }
    if (message.op == "page") {
        const auto indexed_entries=m_bootstrap_ready.version==2 ? m_bootstrap_ready.total_entries : m_bootstrap_ready.total_files;
        if (!indexed_entries || message.sequence > (indexed_entries - 1) / p::kBootstrapPageEntries)
            return reject_bootstrap_publication(error, QStringLiteral("初始化发布页超出当前索引范围。"));
        const auto offset = message.sequence * p::kBootstrapPageEntries;
        const auto count = std::min<std::uint64_t>(p::kBootstrapPageEntries, indexed_entries - offset);
        if (message.entries.size() != count || message.more != (offset + count < indexed_entries))
            return reject_bootstrap_publication(error, QStringLiteral("初始化发布页与当前索引范围不匹配。"));
        std::uint64_t bytes = 0;
        for (std::size_t i = 0; i < message.entries.size(); ++i) {
            const auto& entry = message.entries[i];
            if (entry.entry_id != offset + i || entry.size_bytes > m_bootstrap_prepare.max_file_bytes ||
                entry.size_bytes > m_bootstrap_ready.total_bytes - bytes ||
                std::find(m_bootstrap_prepare.categories.begin(), m_bootstrap_prepare.categories.end(),
                          entry.category) == m_bootstrap_prepare.categories.end())
                return reject_bootstrap_publication(error, QStringLiteral("初始化发布条目与范围或预算不匹配。"));
            bytes += entry.size_bytes;
        }
    } else if (serving() || message.scope_digest != m_bootstrap_ready.scope_digest ||
        message.index_digest != m_bootstrap_ready.index_digest ||
        message.total_files != m_bootstrap_ready.total_files || message.total_bytes != m_bootstrap_ready.total_bytes ||
        message.total_entries != m_bootstrap_ready.total_entries || message.total_directories != m_bootstrap_ready.total_directories ||
        message.browser_state != m_bootstrap_ready.browser_state) {
        return reject_bootstrap_publication(error, QStringLiteral("初始化发布汇总与当前快照不匹配。"));
    }
    // Serialization of ready/page/file_end/complete omits the original scope
    // and budgets. Never substitute an outgoing message for prepare/resume.
    return bootstrap_publication_allowed(m_bootstrap_mapping, m_bootstrap_prepare, error);
}

bool NativeSession::bootstrap_publication_allowed(const NativeShareMapping& mapping,
    const p::BootstrapMessage& request, QString* error) const {
    // Notice: callers such as send_share_control() already hold the exclusive
    // lock on NativeShareStore's file. Calling advertised_capabilities() here
    // would re-enter m_shares->any_active() -> lock_native_store() and fail on
    // Windows non-reentrant file locks! Compute local capability without
    // re-locking the store when `mapping.active` is already verified.
    p::CapabilitySet localCaps;
    if (mapping.active && m_shares != nullptr) {
#if defined(STSYNC_ISOLATED_CONTINUITY_CANDIDATE) || defined(STSYNC_BOOTSTRAP_V2_STOPPED_ENABLED)
        localCaps.add(p::capability::kInstanceBootstrapV2);
#endif
    } else {
        localCaps = advertised_capabilities();
    }
    if (!p::bootstrap_negotiated(localCaps, m_remote_capabilities, request.version))
        return reject_bootstrap_publication(error, QStringLiteral("当前连接不支持此版本的初始化传输，请检查双方版本。"));
    if (m_stopped_capture) return m_bootstrap && same_native_share_grant(mapping, m_bootstrap_mapping) && same_bootstrap_binding(request, m_bootstrap_prepare);
    if (m_bootstrap_live_hold) {
        if(!m_bootstrap)return reject_bootstrap_publication(error,QStringLiteral("尚无完整捕获副本。"));
        const auto encoded=p::bootstrap_to_json(request);
        const auto prepare=QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(*encoded.find("bootstrap")))).object();
        return m_bootstrap->authorize_captured_publication(*m_bootstrap_live_hold,mapping,prepare,error);
    }
    if (!m_bootstrap || !m_bootstrap_pause) {
        if (error) *error = QStringLiteral("没有绑定受控停止租约，未发布初始化快照。");
        return false;
    }
    const auto encoded = p::bootstrap_to_json(request);
    const auto prepare = QJsonDocument::fromJson(QByteArray::fromStdString(
        p::write_canonical(*encoded.find("bootstrap")))).object();
    return m_bootstrap->authorize_publication(*m_bootstrap_pause, mapping, prepare, error);
}

bool NativeSession::prepare_bootstrap(const NativeShareMapping& mapping,
    const p::BootstrapMessage& request, QString* error) {
    if (m_bootstrap_live_hold) {
        if(request.op!="prepare"||request.version!=2||m_bootstrap_pending||!m_tasks||
           (m_bootstrap&&m_bootstrap->busy()))return reject_bootstrap_publication(error,QStringLiteral("完整树捕获尚未就绪或仍在执行。"));
        const auto encoded=p::bootstrap_to_json(request);
        const auto prepare=QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(*encoded.find("bootstrap")))).object();
        const auto parent=QFileInfo(QFileInfo(m_tasks->record_path()).absolutePath()).canonicalFilePath();
        if(parent.isEmpty())return reject_bootstrap_publication(error,QStringLiteral("快照恢复位置无效。"));
        if(!m_bootstrap)m_bootstrap=std::make_unique<NativeBootstrapSource>(QDir(QFileInfo(m_path).absolutePath()).filePath("bootstrap-index"));
        // Do not reset/cancel the very holder whose custody is being handed to
        // this owned child. Staging is private; every publication stays gated.
        if(!m_bootstrap->start_captured(*m_bootstrap_live_hold,mapping,prepare,QDir(parent).filePath("snapshot-intents"),error,
                std::move(m_prepared_capture_helper)))return false;
        m_bootstrap_prepare=request;m_bootstrap_ready={};m_bootstrap_mapping=mapping;
        m_bootstrap_pending=true;m_bootstrap_timer.start();poll_bootstrap();return true;
    }
    reset_bootstrap_state();
    if (!m_bootstrap_pause) {
        if (error) *error = QStringLiteral("没有绑定受控停止租约，未开始初始化。");
        return false;
    }
    if (!m_bootstrap) m_bootstrap = std::make_unique<NativeBootstrapSource>(QDir(QFileInfo(m_path).absolutePath()).filePath("bootstrap-index"));
    const auto encoded = p::bootstrap_to_json(request);
    const auto prepare = QJsonDocument::fromJson(QByteArray::fromStdString(
        p::write_canonical(*encoded.find("bootstrap")))).object();
    const bool permitted = request.op == "prepare"
        ? m_bootstrap->start(*m_bootstrap_pause, mapping, prepare, error)
        : bootstrap_publication_allowed(mapping, request, error);
    if (!permitted) return false;
    m_bootstrap_prepare = request; m_bootstrap_mapping = mapping;
    m_bootstrap_pending = true; m_bootstrap_timer.start(); poll_bootstrap();
    return true;
}

void NativeSession::poll_bootstrap() {
    if (!m_bootstrap_pending) { m_bootstrap_timer.stop(); return; }
    if (!m_bootstrap) { reset_bootstrap_state(); return; }
    const auto reject = [this](p::ErrorCategory category, const QString& detail) {
        m_local_capture_detail = detail;
        if(m_local_capture&&!m_remote_capture) {
            m_local_capture_detail=detail;
            reset_bootstrap_state();return;
        }
        const auto binding = m_bootstrap_prepare;
        p::ErrorMessage message;
        message.envelope = binding.envelope;
        message.category = category; message.detail = detail.toStdString();
        const auto body = p::bootstrap_error_to_json(message, binding);
        reset_bootstrap_state();
        send(p::MessageType::kError, body);
    };
    NativeShareMapping mapping; QString error; QJsonObject page; NativeIdentity current_identity;
    const auto snapshot = m_bootstrap_prepare.snapshot_id.empty() ? m_bootstrap->snapshot() : from_std(m_bootstrap_prepare.snapshot_id);
    if (m_bootstrap->busy()) {
        if (m_stopped_capture && m_stopped_observer &&
            m_bootstrap->page(m_bootstrap_mapping, snapshot, 0, &page, &error)) {
            const quint64 scannedBytes = page["scanned_bytes"].toString().toULongLong();
            QString sizeText;
            if (scannedBytes >= 1024ULL * 1024ULL * 1024ULL) {
                sizeText = QStringLiteral("%1 GB").arg(static_cast<double>(scannedBytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
            } else if (scannedBytes >= 1024ULL * 1024ULL) {
                sizeText = QStringLiteral("%1 MB").arg(static_cast<double>(scannedBytes) / (1024.0 * 1024.0), 0, 'f', 1);
            } else if (scannedBytes >= 1024ULL) {
                sizeText = QStringLiteral("%1 KB").arg(static_cast<double>(scannedBytes) / 1024.0, 0, 'f', 1);
            } else {
                sizeText = QStringLiteral("%1 B").arg(scannedBytes);
            }
            const QString scannedEntries = page["scanned_entries"].toString();
            const bool noEntriesYet = scannedEntries.isEmpty() || scannedEntries == QStringLiteral("0");
            const QString captureText = (noEntriesYet && scannedBytes == 0)
                ? QStringLiteral("正在扫描酒馆目录…")
                : noEntriesYet
                    ? QStringLiteral("正在打包酒馆资料：%1").arg(sizeText)
                    : QStringLiteral("正在准备资料：已扫描 %1 项，%2").arg(scannedEntries, sizeText);
            m_stopped_observer(QStringLiteral("capturing"), true, captureText, -1);

            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (m_state == State::Ready && m_socket.isEncrypted() &&
                (m_bootstrap_last_progress_ms == 0 || (now - m_bootstrap_last_progress_ms) >= 300)) {
                m_bootstrap_last_progress_ms = now;
                auto prog = m_bootstrap_prepare;
                prog.op = "progress";
                prog.snapshot_id = snapshot.toStdString();
                prog.transferred_bytes = scannedBytes;
                QString ignored;
                queue_control(p::MessageType::kTaskStatus, p::bootstrap_to_json(prog), &ignored);
            }
        }
        return;
    }
    if (m_state != State::Ready || !share_mapping(&mapping) ||
        !same_native_share_grant(mapping, m_bootstrap_mapping) ||
        !load_native_identity(m_path, &current_identity, &error) || !current_identity.peers.contains(peer_id()) ||
        current_identity.peers.value(peer_id()).certificate_sha256 != native_fingerprint(m_socket.peerCertificate()) ||
        !m_bootstrap->page(mapping, snapshot, 0, &page, &error)) {
        reject(p::ErrorCategory::kStaleGeneration,
               error.isEmpty() ? QStringLiteral("初始化授权已失效。") : error);
        return;
    }
    if (page["state"] == "scanning") return;
    if (page["job_id"].toString().toStdString() != m_bootstrap_prepare.job_id ||
        page["scope_digest"].toString().toStdString() != p::bootstrap_scope_digest(m_bootstrap_prepare) ||
        page["total_bytes"].toString().toULongLong() > m_bootstrap_prepare.max_bytes) {
        reject(p::ErrorCategory::kStaleGeneration, QStringLiteral("初始化恢复范围或预算不符。"));
        return;
    }
    if(m_bootstrap_prepare.version==2 &&
       (page["version"].toInt()!=2 || page["tree_policy"].toString().toStdString()!=m_bootstrap_prepare.tree_policy)) {
        reject(p::ErrorCategory::kStaleGeneration,QStringLiteral("初始化完整树版本或策略不符。"));return;
    }
    if(m_local_capture)m_local_capture_completed=true;
    if (m_bootstrap_live_hold) {
        const auto encoded=p::bootstrap_to_json(m_bootstrap_prepare);
        const auto prepare=QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(*encoded.find("bootstrap")))).object();
        const auto seal=m_bootstrap->poll_captured_seal(*m_bootstrap_live_hold,mapping,prepare,&error);
        if(seal==NativeBootstrapSource::SealStatus::Pending)return;
        if(seal==NativeBootstrapSource::SealStatus::Rejected) {
            reject(p::ErrorCategory::kAuthorizationDenied,error);return;
        }
    }
    if (!bootstrap_publication_allowed(mapping, m_bootstrap_prepare, &error)) {
        reject(p::ErrorCategory::kAuthorizationDenied,
               error.isEmpty() ? QStringLiteral("来源稳定性与应用资料保存一致性尚未验证，未发布初始化快照。") : error);
        return;
    }
    m_bootstrap_timer.stop();
    m_bootstrap_pending = false;
    m_bootstrap_ready = m_bootstrap_prepare; m_bootstrap_ready.op = "ready";
    m_bootstrap_ready.snapshot_id = snapshot.toStdString();
    m_bootstrap_ready.scope_digest = page["scope_digest"].toString().toStdString();
    m_bootstrap_ready.index_digest = page["index_digest"].toString().toStdString();
    if(m_bootstrap_prepare.version==2) {
        if(page["version"].toInt()!=2||page["tree_policy"].toString().toStdString()!=m_bootstrap_prepare.tree_policy) { reject(p::ErrorCategory::kStaleGeneration,QStringLiteral("初始化完整树版本或策略不符。"));return; }
        m_bootstrap_ready.total_entries=page["total_entries"].toString().toULongLong();
        m_bootstrap_ready.total_directories=page["total_directories"].toString().toULongLong();
    }
    if(m_bootstrap_live_hold && !page.contains("browser_state")) {
        reject(p::ErrorCategory::kStaleGeneration,QStringLiteral("完整捕获缺少已认证浏览器状态绑定。"));return;
    }
    if(page.contains("browser_state")) {
        const auto bytes=QJsonDocument(page["browser_state"].toObject()).toJson(QJsonDocument::Compact);
        const auto parsed=p::parse_json(std::string_view(bytes.constData(),static_cast<std::size_t>(bytes.size())));
        if(!parsed||parsed->is_null()||!p::validate_bootstrap_browser_state(*parsed,m_bootstrap_ready.job_id)) {
            reject(p::ErrorCategory::kStaleGeneration,QStringLiteral("浏览器状态来源绑定无效。"));return;
        }
        m_bootstrap_ready.browser_state=*parsed;
    }
    m_bootstrap_ready.total_files = page["total_files"].toString().toULongLong();
    m_bootstrap_ready.total_bytes = page["total_bytes"].toString().toULongLong();
    if(m_local_capture&&!m_remote_capture) {
        m_local_capture_detail=QStringLiteral("私有捕获完成；本地作业未发布，也未向对端发送快照。");
        reset_bootstrap_state();return;
    }
    if (send_share_control(p::MessageType::kTaskResult, p::bootstrap_to_json(m_bootstrap_ready), mapping) && m_stopped_capture && m_stopped_observer) {
        m_bootstrap_verified_files = 0;
        m_bootstrap_verified_bytes = 0;
        m_bootstrap_speed_window_ms = QDateTime::currentMSecsSinceEpoch();
        m_bootstrap_speed_window_bytes = 0;
        m_bootstrap_speed_bps = 0.0;
        m_bootstrap_last_progress_ms = 0;
        m_stopped_observer(QStringLiteral("transferring"), true,
            QStringLiteral("正在同步目录索引…"), 0);
    }
}

void NativeSession::notify_bootstrap_transfer_progress(quint64 delta_bytes, bool force) {
    if (!m_stopped_capture || !m_stopped_observer) {
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_bootstrap_speed_window_ms == 0) {
        m_bootstrap_speed_window_ms = now;
    }
    m_bootstrap_speed_window_bytes += delta_bytes;
    const qint64 window_ms = now - m_bootstrap_speed_window_ms;
    if (window_ms >= 350) {
        const double instant_bps =
            static_cast<double>(m_bootstrap_speed_window_bytes) * 1000.0 / static_cast<double>(window_ms);
        m_bootstrap_speed_bps =
            m_bootstrap_speed_bps > 0.0 ? (instant_bps * 0.65 + m_bootstrap_speed_bps * 0.35) : instant_bps;
        m_bootstrap_speed_window_ms = now;
        m_bootstrap_speed_window_bytes = 0;
    }
    if (!force && m_bootstrap_last_progress_ms != 0 && (now - m_bootstrap_last_progress_ms) < 150) {
        return;
    }
    m_bootstrap_last_progress_ms = now;

    auto format_bytes = [](quint64 bytes) -> QString {
        if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
            return QStringLiteral("%1 GB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
        }
        if (bytes >= 1024ULL * 1024ULL) {
            return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
        }
        if (bytes >= 1024ULL) {
            return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 1);
        }
        return QStringLiteral("%1 B").arg(bytes);
    };
    auto format_speed = [](double bps) -> QString {
        if (bps >= 1024.0 * 1024.0) {
            return QStringLiteral("%1 MB/s").arg(bps / (1024.0 * 1024.0), 0, 'f', 1);
        }
        if (bps >= 1024.0) {
            return QStringLiteral("%1 KB/s").arg(bps / 1024.0, 0, 'f', 0);
        }
        return QStringLiteral("%1 B/s").arg(static_cast<qint64>(bps));
    };

    const quint64 in_flight = (serving() && m_serve->bootstrap) ? m_serve->acked : 0;
    const quint64 transferred = std::min(m_bootstrap_ready.total_bytes, m_bootstrap_verified_bytes + in_flight);
    int pct = 0;
    if (m_bootstrap_ready.total_bytes > 0) {
        pct = static_cast<int>(std::clamp<quint64>(
            (transferred * 100ULL) / m_bootstrap_ready.total_bytes, 0ULL, 100ULL));
        if (m_bootstrap_verified_files < m_bootstrap_ready.total_files && pct >= 100) {
            pct = 99;
        }
    } else if (m_bootstrap_ready.total_files > 0) {
        pct = static_cast<int>(std::clamp<quint64>(
            (m_bootstrap_verified_files * 100ULL) / m_bootstrap_ready.total_files, 0ULL, 100ULL));
    }
    QString text = m_bootstrap_ready.total_files <= 1
        ? QStringLiteral("正在传输：%1 / %2").arg(format_bytes(transferred), format_bytes(m_bootstrap_ready.total_bytes))
        : QStringLiteral("已传输 %1 / %2 项  %3 / %4")
              .arg(m_bootstrap_verified_files)
              .arg(m_bootstrap_ready.total_files)
              .arg(format_bytes(transferred), format_bytes(m_bootstrap_ready.total_bytes));
    if (m_bootstrap_speed_bps >= 1.0) {
        text += QStringLiteral("  %1").arg(format_speed(m_bootstrap_speed_bps));
    }
    m_stopped_observer(QStringLiteral("transferring"), true, text, pct);
}

void NativeSession::serve_bootstrap(p::MessageType type, const p::JsonValue& body) {
    p::BootstrapMessage request; std::string detail;
    p::ControlEnvelope envelope; p::from_json(body, envelope);
    const auto reject = [&](p::ErrorCategory category, const QString& text) {
        p::ErrorMessage error; error.envelope = envelope; error.category = category; error.detail = logged_user_error(text).toStdString();
        auto object = p::to_json(error).as_object(); object.emplace_back("bootstrap", bootstrap_error_binding(*body.find("bootstrap")));
        send(p::MessageType::kError, p::JsonValue::object(std::move(object)));
    };
    if (!p::bootstrap_from_json(body, type, request, &detail)) { reject(p::ErrorCategory::kInvalidFrame, from_std(detail)); return; }
    if (!p::bootstrap_negotiated(advertised_capabilities(), m_remote_capabilities,request.version)) { reject(p::ErrorCategory::kUnsupportedCapability, QStringLiteral("初始化传输尚未通过联合验收。")); return; }
    NativeShareMapping mapping;
    const qint64 auth_now = QDateTime::currentMSecsSinceEpoch();
    const bool fast_transfer_op =
        (request.op == "file_request" || request.op == "file_ack" || request.op == "file_verified" ||
         request.op == "page_request") &&
        m_bootstrap && !m_bootstrap_ready.snapshot_id.empty() &&
        m_bootstrap_mapping.active &&
        m_bootstrap_mapping.mapping_id.toStdString() == request.mapping_id &&
        m_bootstrap_mapping.root_id.toStdString() == request.root_id &&
        m_bootstrap_auth_verified_ms != 0 && (auth_now - m_bootstrap_auth_verified_ms) < 500;
    if (fast_transfer_op) {
        mapping = m_bootstrap_mapping;
    } else {
        NativeIdentity current_identity; QString identity_error;
        if (!load_native_identity(m_path, &current_identity, &identity_error) || !current_identity.peers.contains(peer_id()) ||
            current_identity.peers.value(peer_id()).certificate_sha256 != native_fingerprint(m_socket.peerCertificate()) ||
            !share_mapping(&mapping) || mapping.mapping_id.toStdString() != request.mapping_id || mapping.root_id.toStdString() != request.root_id) { reject(p::ErrorCategory::kAuthorizationDenied, QStringLiteral("初始化授权范围不符。")); return; }
        m_bootstrap_auth_verified_ms = auth_now;
    }
    if(m_remote_bootstrap_request) {
        if(request.op=="cancel" && same_bootstrap_binding(request,*m_remote_bootstrap_request)) {
            reset_bootstrap_state();return;
        }
        reject(p::ErrorCategory::kServiceBusy,QStringLiteral("等待本机确认当前完整接续请求。"));return;
    }
    if(request.op=="prepare" && request.version==2 && !m_bootstrap_live_hold && m_remote_bootstrap_handler) {
        if(file_busy()||m_bootstrap_pause) {reject(p::ErrorCategory::kServiceBusy,QStringLiteral("当前实例或传输仍在使用中。"));return;}
        m_remote_bootstrap_request=request;
        // Never enter a modal application prompt from the socket decoder stack.
        QTimer::singleShot(0,this,[this,request] {
            if(!m_remote_bootstrap_request || p::bootstrap_to_json(*m_remote_bootstrap_request)!=p::bootstrap_to_json(request))return;
            const auto handler=m_remote_bootstrap_handler;
            QPointer<NativeSession> alive(this);QString reason;
            const bool started=handler&&handler(request,&reason);
            if(!alive)return;
            if(started)return; // Local approval may be asynchronous.
            if(!m_remote_bootstrap_request)return; // disconnected/cancelled during prompt
            m_remote_bootstrap_request.reset();
            p::ErrorMessage error;error.envelope=request.envelope;error.category=p::ErrorCategory::kAuthorizationDenied;
            error.detail=logged_user_error(reason.isEmpty()?QStringLiteral("本机未授权此完整接续请求。"):reason).toStdString();
            send(p::MessageType::kError,p::bootstrap_error_to_json(error,request));
        });return;
    }
    if (request.op == "prepare" || request.op == "resume") {
        if (serving() || m_receiving || m_manifest_busy || m_bootstrap_pending || m_share_scan) { reject(p::ErrorCategory::kServiceBusy, QStringLiteral("初始化任务仍在进行。")); return; }
        QString error;
        if (!prepare_bootstrap(mapping, request, &error)) reject(p::ErrorCategory::kAuthorizationDenied, error);
        return;
    }
    if (!same_native_share_grant(mapping, m_bootstrap_mapping)) {
        reset_bootstrap_state();
        reject(p::ErrorCategory::kAuthorizationDenied, QStringLiteral("初始化源授权代次已变化。"));
        return;
    }
    if (request.op == "cancel" && m_bootstrap_pending && m_bootstrap &&
        same_bootstrap_binding(request, m_bootstrap_prepare) && request.snapshot_id.empty()) {
        cancel_bootstrap(QStringLiteral("初始化已取消"));
        return;
    }
    if (!m_bootstrap || m_bootstrap_ready.snapshot_id.empty() || !same_bootstrap_binding(request, m_bootstrap_ready) || request.snapshot_id != m_bootstrap_ready.snapshot_id) { reject(p::ErrorCategory::kStaleGeneration, QStringLiteral("初始化快照不匹配。")); return; }
    if (request.op == "cancel") {
        cancel_bootstrap(QStringLiteral("初始化已取消"));
        return;
    }
    const auto total_entries=m_bootstrap_ready.version==2?m_bootstrap_ready.total_entries:m_bootstrap_ready.total_files;
    if (request.op == "file_ack" || request.op == "file_verified") {
        if (!serving() || !m_serve->bootstrap || request.entry != m_serve->bootstrap_request.entry || request.stream_id != m_serve->stream || request.transferred_bytes > m_serve->sent) { reject(p::ErrorCategory::kContentMismatch, QStringLiteral("初始化流确认不符。")); return; }
        if (request.op == "file_ack") {
            m_reply_timer.start(static_cast<int>(p::kAckTimeoutMs));
            if (request.transferred_bytes > m_serve->acked) {
                const quint64 delta = request.transferred_bytes - m_serve->acked;
                m_serve->acked = request.transferred_bytes;
                notify_bootstrap_transfer_progress(delta, false);
            }
            if (m_serve->awaiting_ack) {
                m_serve->awaiting_ack = false;
                continue_serve();
            }
            return;
        }
        if (request.op == "file_verified" && m_serve->awaiting_result && request.transferred_bytes == m_serve->size) {
            const quint64 done_size = m_serve->size;
            const quint64 tail_delta = done_size > m_serve->acked ? (done_size - m_serve->acked) : 0;
            finish_serve(QStringLiteral("verified"), QStringLiteral("初始化文件已校验"));
            ++m_bootstrap_verified_files;
            m_bootstrap_verified_bytes += done_size;
            notify_bootstrap_transfer_progress(tail_delta, m_bootstrap_verified_files == m_bootstrap_ready.total_files);
            return;
        }
        reject(p::ErrorCategory::kInvalidFrame, QStringLiteral("初始化流确认顺序不符。")); return;
    }
    if (request.op == "file_request") {
        if (serving() || m_receiving) { reject(p::ErrorCategory::kServiceBusy, QStringLiteral("已有活动文件流。")); return; }
        if (request.entry.size_bytes > m_bootstrap_prepare.max_file_bytes) { reject(p::ErrorCategory::kContentMismatch, QStringLiteral("初始化文件与持久索引不符。")); return; }
        const auto expected = QJsonDocument::fromJson(QByteArray::fromStdString(p::write_canonical(p::bootstrap_entry_json(request.entry,request.version)))).object();
        ManifestEntry entry;
        QString error;
        auto serve = std::make_unique<ServeFile>();
        if (!m_bootstrap->open_snapshot_for_request(mapping, from_std(request.snapshot_id), request.entry.entry_id, expected, &serve->file, &entry, &error)) {
            const auto cat = error == QStringLiteral("初始化文件与持久索引不符。") ? p::ErrorCategory::kContentMismatch
                           : error.contains(QStringLiteral("内容")) ? p::ErrorCategory::kStorageUnavailable
                                                                   : p::ErrorCategory::kStaleGeneration;
            reject(cat, error);
            return;
        }
        serve->bootstrap = true; serve->bootstrap_request = request; serve->source_mapping = mapping;
        serve->task_id = from_std(request.job_id); serve->mapping_id = mapping.mapping_id; serve->root_id = mapping.root_id;
        serve->path = from_std(entry.path); serve->digest_hex = from_std(entry.digest); serve->size = entry.size_bytes; serve->stream = request.stream_id;
        serve->bootstrap_mtime = static_cast<quint64>(QFileInfo(serve->file).lastModified().toMSecsSinceEpoch()) * 1000000;
        m_serve = std::move(serve); continue_serve(); return;
    }
    if (request.op == "page_request") {
        if (total_entries == 0 || request.sequence > (total_entries - 1) / 32) { reject(p::ErrorCategory::kInvalidFrame, QStringLiteral("初始化页序号无效。")); return; }
        QJsonObject page; QString error;
        if (!m_bootstrap->page(mapping, from_std(request.snapshot_id), request.sequence * 32, &page, &error)) { reject(p::ErrorCategory::kStaleGeneration, error); return; }
        auto reply = request; reply.op = "page"; reply.more = page["more"].toBool();
        for (const auto& value : page["entries"].toArray()) {
            const auto item = value.toObject(); p::BootstrapEntry entry;
            if(request.version==2)entry.kind=item["kind"].toString().toStdString();
            entry.entry_id = item["entry_id"].toString().toULongLong(); entry.path = item["path"].toString().toStdString();
            entry.category = item["category"].toString().toStdString(); entry.object_id = item["object_id"].toString().toStdString();
            entry.size_bytes = item["size_bytes"].toString().toULongLong(); entry.digest = item["digest"].toString().toStdString(); reply.entries.push_back(entry);
        }
        if (send_share_control(p::MessageType::kManifestResponse, p::bootstrap_to_json(reply), mapping) &&
            m_stopped_capture && m_stopped_observer) {
            const quint64 indexed = std::min(total_entries, (request.sequence + 1) * 32);
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (!reply.more || m_bootstrap_last_progress_ms == 0 || (now - m_bootstrap_last_progress_ms) >= 150) {
                m_bootstrap_last_progress_ms = now;
                m_stopped_observer(QStringLiteral("transferring"), true,
                    QStringLiteral("正在同步目录索引：%1 / %2 项").arg(indexed).arg(total_entries), 0);
            }
        }
        return;
    }
    if (request.op == "finish" && !serving() && request.scope_digest == m_bootstrap_ready.scope_digest && request.index_digest == m_bootstrap_ready.index_digest && request.total_files == m_bootstrap_ready.total_files && request.total_bytes == m_bootstrap_ready.total_bytes &&
        (request.version!=2||(request.total_entries==m_bootstrap_ready.total_entries&&request.total_directories==m_bootstrap_ready.total_directories&&request.browser_state==m_bootstrap_ready.browser_state))) {
        QJsonObject page; QString error;
        if (!m_bootstrap->page(mapping, from_std(request.snapshot_id), 0, &page, &error)) { reject(p::ErrorCategory::kStaleGeneration, error); return; }
        auto reply = m_bootstrap_ready; reply.op = "complete";
        if (send_share_control(p::MessageType::kTaskResult, p::bootstrap_to_json(reply), mapping)) {
            const bool stopped = m_stopped_capture; m_stopped_capture = false;
            if (stopped && m_stopped_observer) m_stopped_observer(QStringLiteral("complete"), true, {}, 100);
            reset_bootstrap_state();
        }
        return;
    }
    reject(p::ErrorCategory::kInvalidFrame, QStringLiteral("初始化操作状态不符。"));
}

void NativeSession::serve_manifest(const p::ControlEnvelope& envelope, const p::JsonValue& body) {
    if (const auto* scope = body.find("bootstrap_scope")) {
        const auto* version = scope->find("version");
        const auto nonce = field_string(*scope, "nonce");
        if (!scope->is_object() || scope->as_object().size() != 3 || !version ||
            p::write_canonical(*version) != "1" || field_string(*scope, "op") != "query" ||
            nonce.empty() || nonce.size() > 128 ||
            !std::all_of(nonce.begin(), nonce.end(), [](unsigned char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '-';
            }) || !peer_can(p::capability::kInstanceBootstrapScope)) {
            send_error(envelope, p::ErrorCategory::kInvalidFrame, QStringLiteral("完整实例范围查询无效。"));
            return;
        }
        NativeShareMapping mapping;
        if (!share_mapping(&mapping) || !mapping.active) {
            send_error(envelope, p::ErrorCategory::kAuthorizationDenied, QStringLiteral("当前电脑尚未授权实例目录。"));
            return;
        }
        const QString folderName = QFileInfo(mapping.root_path).fileName();
        const std::string displayLabel =
            folderName.isEmpty() ? std::string("电脑酒馆") : folderName.toStdString();
        auto response = p::to_json(envelope, p::MessageType::kManifestResponse).as_object();
        response.emplace_back("bootstrap_scope", p::JsonValue::object({
            {"version", p::JsonValue::integer(1)},
            {"op", p::JsonValue::string("scope")},
            {"nonce", p::JsonValue::string(nonce)},
            {"mapping_id", p::JsonValue::string(mapping.mapping_id.toStdString())},
            {"root_id", p::JsonValue::string(mapping.root_id.toStdString())},
            {"label", p::JsonValue::string(displayLabel)}
        }));
        // No scan and no empty-list claim. This does not authorize capture.
        send_share_control(p::MessageType::kManifestResponse, p::JsonValue::object(std::move(response)), mapping);
        return;
    }
    if (m_bootstrap_live_hold || serving() || m_bootstrap_pending || m_share_scan) {
        send_error(envelope, p::ErrorCategory::kServiceBusy,
                   QStringLiteral("文件传输进行中，请稍后重新读取清单。"));
        return;
    }
    NativeShareMapping mapping;
    if (m_shares == nullptr || m_source == nullptr || !share_mapping(&mapping)) {
        send_error(envelope, p::ErrorCategory::kAuthorizationDenied,
                   QStringLiteral("当前设备没有可用的共享范围。"));
        return;
    }
    const std::string requested_mapping = field_string(body, "mapping_id");
    const std::string requested_root = field_string(body, "root_id");
    if ((!requested_mapping.empty() &&
         from_std(requested_mapping) != mapping.mapping_id) ||
        (!requested_root.empty() && from_std(requested_root) != mapping.root_id)) {
        send_error(envelope, p::ErrorCategory::kStaleGeneration,
                   QStringLiteral("共享范围已变化，请重新读取清单。"));
        return;
    }
    ++m_scan_generation;
    m_scan_mapping = mapping;
    m_scan_envelope = envelope;
    if (!shared_scan_authorized()) {
        send_error(envelope, p::ErrorCategory::kAuthorizationDenied,
                   QStringLiteral("共享授权或配对身份已失效。"));
        return;
    }
    m_shared_manifest_ready = false;
    m_shared_manifest = {};
    m_shared_batches = 0;
    m_shared_entries = 0;
    m_scan_offset = m_scan_reported = 0;
    m_scan_publishing = false;
    m_share_scan = std::make_unique<NativeShareScan>();
    QString error;
    if (!m_share_scan->start(mapping, &error)) {
        m_share_scan.reset();
        send_error(envelope, p::ErrorCategory::kServiceBusy, error);
        return;
    }
    m_scan_timer.setInterval(100);
    m_scan_timer.start();
    publish_event(QStringLiteral("共享清单：正在后台扫描目录并核对内容，可取消。"));
}

bool NativeSession::shared_scan_authorized() const {
    return authorize_share_publication(m_scan_mapping) != nullptr;
}

void NativeSession::cancel_shared_manifest(const QString& reason, bool notify, p::ErrorCategory category) {
    if (!m_share_scan) return;
    ++m_scan_generation;
    m_share_scan->cancel();
    m_share_scan.reset();
    m_scan_timer.stop();
    m_scan_publishing = false;
    m_shared_manifest_ready = false;
    m_shared_manifest = {};
    if (notify && m_state == State::Ready) {
        QPointer<NativeSession> guard(this);
        send_error(m_scan_envelope, category, reason);
        if (guard) publish_event(reason);
    }
}

void NativeSession::poll_shared_manifest() {
    if (!m_share_scan) { m_scan_timer.stop(); return; }
    QPointer<NativeSession> guard(this);
    const auto generation = m_scan_generation;
    // Socket, grant store, pairing identity and publication stay on this thread.
    // A late result never bypasses a revoke/regrant or a disconnected session.
    if (!shared_scan_authorized()) {
        cancel_shared_manifest(QStringLiteral("共享授权已变化，扫描结果已丢弃。"), true, p::ErrorCategory::kAuthorizationDenied);
        return;
    }
    if (!m_scan_publishing) {
        const auto visited = m_share_scan->visited();
        if (visited != m_scan_reported) {
            m_scan_reported = visited;
            publish_event(QStringLiteral("共享清单：已核对 %1 个文件。").arg(static_cast<qulonglong>(visited)));
            if (!guard || !m_share_scan || generation != m_scan_generation) return;
        }
        if (!m_share_scan->done()) return;
        QString error;
        if (!m_share_scan->take_result(&m_shared_manifest, &error)) {
            cancel_shared_manifest(error, true, classify_share_error(error));
            return;
        }
        m_shared_mapping_id = m_scan_mapping.mapping_id;
        m_shared_root_id = m_scan_mapping.root_id;
        m_shared_entries = static_cast<quint64>(m_shared_manifest.entries.size());
        m_scan_publishing = true;
        // One bounded batch per event-loop turn, without delaying every batch
        // by the background polling interval.
        m_scan_timer.setInterval(0);
        publish_event(QStringLiteral("共享清单：核对完成，正在分批发送。"));
        if (!guard || !m_share_scan || generation != m_scan_generation) return;
    }
    // Event observers can revoke/regrant or cancel/restart synchronously.
    if (!shared_scan_authorized()) {
        cancel_shared_manifest(QStringLiteral("共享授权已变化，未继续发送清单。"), true,
                               p::ErrorCategory::kAuthorizationDenied);
        return;
    }
    p::ManifestBatchMessage batch;
    batch.envelope = m_scan_envelope;
    batch.mapping_id = m_scan_mapping.mapping_id.toStdString();
    batch.root_id = m_scan_mapping.root_id.toStdString();
    batch.sequence = static_cast<std::uint64_t>(m_shared_batches);
    const auto end = std::min(m_scan_offset + kManifestBatchEntries, m_shared_manifest.entries.size());
    for (std::size_t index = m_scan_offset; index < end; ++index) {
        const auto& entry = m_shared_manifest.entries[index];
        p::ManifestEntry item;
        item.path = entry.path; item.present = true; item.size_bytes = entry.size_bytes;
        item.digest = "sha256:" + entry.digest; item.mtime_ns = entry.mtime_ns;
        batch.entries.push_back(std::move(item));
    }
    batch.more = end < m_shared_manifest.entries.size();
    auto publication = authorize_share_publication(m_scan_mapping);
    if (!publication) {
        cancel_shared_manifest(QStringLiteral("共享授权无法核对，未继续发送清单。"), true,
                               p::ErrorCategory::kAuthorizationDenied);
        return;
    }
    QString queue_error;
    const bool queued = queue_control(p::MessageType::kManifestResponse, p::to_json(batch), &queue_error);
    publication.reset();
    if (!queued) { fail(queue_error); return; }
    if (!guard || m_state != State::Ready || !m_share_scan || generation != m_scan_generation) return;
    ++m_shared_batches;
    m_scan_offset = end;
    if (!batch.more) {
        m_scan_timer.stop();
        m_share_scan.reset();
        m_scan_publishing = false;
        m_shared_manifest_ready = true;
        publish_event(QStringLiteral("清单应答：batches=%1 entries=%2")
            .arg(m_shared_batches).arg(m_shared_entries));
    }
}

void NativeSession::serve_file(const p::ControlEnvelope& envelope, const p::JsonValue& body) {
    // Reject before parsing/opening a source or creating a task. Publication
    // denial alone is too late to exclude competing source/receive work.
    if (m_bootstrap_live_hold) {
        send_error(envelope, p::ErrorCategory::kServiceBusy,
                   QStringLiteral("当前连接已绑定活宿主任务，普通文件传输不可进入。"));
        return;
    }
    if (m_share_scan) {
        send_error(envelope, p::ErrorCategory::kServiceBusy, QStringLiteral("共享清单仍在核对或发送，请稍候。"));
        return;
    }
    p::FileReadMessage request;
    if (!p::from_json(body, request, p::MessageType::kFileRequest)) {
        send_error(envelope, p::ErrorCategory::kInvalidFrame,
                   QStringLiteral("文件请求字段无效。"));
        return;
    }
    if (serving()) {
        send_error(envelope, p::ErrorCategory::kServiceBusy,
                   QStringLiteral("同一方向已有文件在传输，请稍后重试。"));
        return;
    }
    NativeShareMapping mapping;
    if (m_shares == nullptr || m_source == nullptr || !share_mapping(&mapping)) {
        send_error(envelope, p::ErrorCategory::kAuthorizationDenied,
                   QStringLiteral("当前设备没有可用的共享范围。"));
        return;
    }
    if (from_std(request.mapping_id) != mapping.mapping_id ||
        from_std(request.root_id) != mapping.root_id) {
        send_error(envelope, p::ErrorCategory::kStaleGeneration,
                   QStringLiteral("共享范围已变化，请重新读取清单。"));
        return;
    }
    if (!m_shared_manifest_ready || m_shared_mapping_id != mapping.mapping_id ||
        m_shared_root_id != mapping.root_id || !same_native_share_grant(mapping, m_scan_mapping)) {
        send_error(envelope, p::ErrorCategory::kStaleGeneration,
                   QStringLiteral("请先读取共享清单再请求文件。"));
        return;
    }
    const ManifestEntry* entry = m_shared_manifest.find(request.path);
    if (entry == nullptr) {
        send_error(envelope, p::ErrorCategory::kPathRejected,
                   QStringLiteral("文件不在共享清单中。"));
        return;
    }
    if (entry->size_bytes != request.size_bytes ||
        "sha256:" + entry->digest != request.digest) {
        send_error(envelope, p::ErrorCategory::kStaleGeneration,
                   QStringLiteral("共享文件已变化，请重新读取清单。"));
        return;
    }
    auto serve = std::make_unique<ServeFile>();
    serve->source_mapping = mapping;
    serve->task_id = from_std(request.envelope.task_id);
    serve->mapping_id = mapping.mapping_id;
    serve->root_id = mapping.root_id;
    serve->path = from_std(entry->path);
    serve->digest_hex = from_std(entry->digest);
    serve->size = entry->size_bytes;
    serve->generation = 0;
    serve->stream = request.stream_id;
    serve->last_save_ms = QDateTime::currentMSecsSinceEpoch();
    QString error;
    if (!NativeShareSource::open(mapping, serve->path, *entry, &serve->file, &error)) {
        send_error(envelope, p::ErrorCategory::kStorageUnavailable, error);
        return;
    }
    m_serve = std::move(serve);
    if (!save_serve_record(QStringLiteral("pending"))) {
        const QString message = m_transfer_error;
        QPointer<NativeSession> guard(this);
        send_error(envelope, p::ErrorCategory::kStorageUnavailable, message);
        if (guard) m_serve.reset();
        return;
    }
    m_authorization_timer.start();
    QPointer<NativeSession> guard(this);
    publish_event(QStringLiteral("文件请求：task=%1 path=%2 size=%3 stream=%4")
        .arg(m_serve->task_id, m_serve->path).arg(m_serve->size).arg(m_serve->stream));
    if (guard) continue_serve();
}

bool NativeSession::save_serve_record(const QString& state) {
    if (m_tasks == nullptr || m_serve == nullptr || m_serve->bootstrap) return true;
    NativeTaskRecord record;
    record.task_id = m_serve->task_id;
    // The request's authenticated binding survives socket teardown. Do not
    // derive receipt identity from a potentially disconnected socket.
    record.peer = m_serve->source_mapping.peer;
    record.direction = QStringLiteral("serve");
    record.mapping_id = m_serve->mapping_id;
    record.root_id = m_serve->root_id;
    record.path = m_serve->path;
    record.digest = QStringLiteral("sha256:") + m_serve->digest_hex;
    record.state = state;
    record.size_bytes = m_serve->size;
    record.transferred_bytes = state == QStringLiteral("verified") ? m_serve->size : m_serve->sent;
    record.generation = m_serve->generation;
    record.updated_utc = now_utc_ns();
    QString error;
    if (!m_tasks->upsert(record, &error)) {
        m_transfer_error = error;
        return false;
    }
    m_serve->saved_sent = m_serve->sent;
    m_serve->last_save_ms = QDateTime::currentMSecsSinceEpoch();
    return true;
}

void NativeSession::continue_serve() {
    if (!serving()) return;
    m_authorization_timer.start();
    const qint64 now_ms = QDateTime::currentMSecsSinceEpoch();
    const bool reuse_bootstrap_auth =
        m_serve->bootstrap && m_bootstrap_auth_verified_ms != 0 && (now_ms - m_bootstrap_auth_verified_ms) < 500;
    std::unique_ptr<SharePublication> publication;
    if (!reuse_bootstrap_auth) {
        publication = authorize_share_publication(m_serve->source_mapping);
        if (!publication) { stop_unauthorized_serve(); return; }
        if (m_serve->bootstrap) m_bootstrap_auth_verified_ms = now_ms;
    }
    QPointer<NativeSession> guard(this);
    QString publication_error;
    if (m_serve->bootstrap && !bootstrap_binary_publication_allowed(m_serve->stream, &publication_error)) {
        publication.reset();
        fail(publication_error);
        return;
    }
    if (m_serve->bootstrap && m_serve->sent == 0 && (
        static_cast<quint64>(m_serve->file.size()) != m_serve->size ||
        static_cast<quint64>(QFileInfo(m_serve->file).lastModified().toMSecsSinceEpoch()) * 1000000 != m_serve->bootstrap_mtime)) {
        publication.reset();
        fail(QStringLiteral("初始化私有快照内容变化。"));
        return;
    }
    if (m_serve->bootstrap) {
        publication.reset();
        constexpr int kMaxBurstChunks = 16;  // 1 MiB burst per event-loop turn
        constexpr qint64 kBackpressureBytes = 2 * 1024 * 1024;
        int burst = 0;
        while (m_serve->sent < m_serve->size && burst < kMaxBurstChunks) {
            const quint64 amount = std::min<quint64>(m_serve->size - m_serve->sent, kChunkBytes);
            QByteArray data;
            QString error;
            if (!NativeShareSource::read(&m_serve->file, m_serve->sent, amount, &data, &error)) {
                send_error(m_envelope, p::ErrorCategory::kStorageUnavailable, error);
                if (guard) finish_serve(QStringLiteral("interrupted"), error);
                return;
            }
            m_serve->hash.update(data.constData(), static_cast<std::size_t>(data.size()));
            const bool queued = queue_binary(m_serve->stream, m_serve->sequence, data, &error);
            if (queued) ++m_serve->sequence;
            if (!queued) fail(error);
            if (!guard || !serving()) return;
            if (m_state == State::Failed) { finish_serve(QStringLiteral("failed"), m_error); return; }
            m_serve->sent += static_cast<quint64>(data.size());
            ++burst;
            if (m_socket.bytesToWrite() >= kBackpressureBytes) {
                break;
            }
        }
        if (m_serve->sent < m_serve->size) {
            m_reply_timer.start(static_cast<int>(p::kAckTimeoutMs));
            if (m_socket.bytesToWrite() >= kBackpressureBytes) {
                m_serve->awaiting_ack = true;
            } else {
                QTimer::singleShot(0, this, [this] {
                    if (serving() && m_serve->bootstrap && !m_serve->awaiting_ack && !m_serve->awaiting_result) {
                        continue_serve();
                    }
                });
            }
            return;
        }
    } else if (m_serve->sent < m_serve->size) {
        const quint64 amount = std::min<quint64>(m_serve->size - m_serve->sent, kChunkBytes);
        QByteArray data;
        QString error;
        if (!NativeShareSource::read(&m_serve->file, m_serve->sent, amount, &data, &error)) {
            publication.reset();
            send_error(m_envelope, p::ErrorCategory::kStorageUnavailable, error);
            if (guard) finish_serve(QStringLiteral("interrupted"), error);
            return;
        }
        m_serve->hash.update(data.constData(), static_cast<std::size_t>(data.size()));
        const bool queued = queue_binary(m_serve->stream, m_serve->sequence, data, &error);
        if (queued) ++m_serve->sequence;
        publication.reset();
        if (!queued) fail(error);
        if (!guard || !serving()) return;
        if (m_state == State::Failed) { finish_serve(QStringLiteral("failed"), m_error); return; }
        m_serve->sent += static_cast<quint64>(data.size());
        m_serve->awaiting_ack = true;
        m_reply_timer.start(static_cast<int>(p::kAckTimeoutMs));
        return;
    }
    if (!m_serve->hash_done) {
        m_serve->hash_done = true;
        const std::string hex = core::to_lower_hex(m_serve->hash.finish());
        if (hex != m_serve->digest_hex.toStdString()) {
            publication.reset();
            send_error(m_envelope, p::ErrorCategory::kContentMismatch,
                       QStringLiteral("共享文件内容已变化，请重新读取清单。"));
            if (guard) finish_serve(QStringLiteral("failed"), QStringLiteral("共享文件内容已变化"));
            return;
        }
    }
    p::FileReadMessage end;
    end.envelope = m_envelope;
    end.envelope.task_id = m_serve->task_id.toStdString();
    end.mapping_id = m_serve->mapping_id.toStdString();
    end.root_id = m_serve->root_id.toStdString();
    end.path = m_serve->path.toStdString();
    end.digest = "sha256:" + m_serve->digest_hex.toStdString();
    end.size_bytes = m_serve->size;
    end.stream_id = m_serve->stream;
    QString queue_error;
    bool queued = false;
    if (m_serve->bootstrap) {
        auto message = m_serve->bootstrap_request; message.op = "file_end";
        queued = queue_control(p::MessageType::kFileEnd, p::bootstrap_to_json(message), &queue_error);
    } else queued = queue_control(p::MessageType::kFileEnd, p::to_json(end, p::MessageType::kFileEnd), &queue_error);
    publication.reset();
    if (!queued) fail(queue_error);
    if (!guard || !serving()) return;
    if (m_state == State::Failed) { finish_serve(QStringLiteral("failed"), m_error); return; }
    m_serve->awaiting_ack = false;
    m_serve->awaiting_result = true;
    m_reply_timer.start(static_cast<int>(p::kAckTimeoutMs));
}

void NativeSession::handle_ack(const p::TaskStatusMessage& message) {
    if (!serving()) { fail(QStringLiteral("当前连接状态不支持此操作")); return; }
    if (!m_serve->awaiting_ack) { fail(QStringLiteral("文件块确认状态不符")); return; }
    if (from_std(message.envelope.task_id) != m_serve->task_id ||
        from_std(message.mapping_id) != m_serve->mapping_id ||
        message.state != p::TaskState::kPreTransfer ||
        message.transferred_bytes != m_serve->sent || message.total_bytes != m_serve->size ||
        message.generation != 0) {
        fail(QStringLiteral("文件块确认不符")); return;
    }
    m_serve->awaiting_ack = false;
    ++m_serve_chunks_acked;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_serve->sent - m_serve->saved_sent >= kProgressSaveBytes ||
        now - m_serve->last_save_ms >= kProgressSaveMs) {
        if (!save_serve_record(QStringLiteral("pending"))) {
            const QString error = m_transfer_error;
            QPointer<NativeSession> guard(this);
            send_error(m_envelope, p::ErrorCategory::kStorageUnavailable, error);
            if (guard) finish_serve(QStringLiteral("interrupted"), error);
            return;
        }
    }
    QPointer<NativeSession> guard(this);
    publish_event(QStringLiteral("块确认：task=%1 transferred=%2/%3")
        .arg(m_serve->task_id).arg(m_serve->sent).arg(m_serve->size));
    if (guard) continue_serve();
}

void NativeSession::handle_result(const p::TaskResultMessage& message) {
    if (!serving_grant_authorized()) { stop_unauthorized_serve(); return; }
    if (!m_serve->awaiting_result) { fail(QStringLiteral("文件结束确认状态不符")); return; }
    if (from_std(message.envelope.task_id) != m_serve->task_id ||
        from_std(message.mapping_id) != m_serve->mapping_id) {
        fail(QStringLiteral("文件结束确认不符")); return;
    }
    if (message.outcome != "verified" || message.state != p::TaskState::kCompleted ||
        message.size_bytes != m_serve->size || message.transferred_bytes != m_serve->size ||
        message.digest != "sha256:" + m_serve->digest_hex.toStdString()) {
        QPointer<NativeSession> guard(this);
        send_error(m_envelope, p::ErrorCategory::kContentMismatch,
                   QStringLiteral("接收内容未通过校验，请重新接收。"));
        if (guard) finish_serve(QStringLiteral("failed"), QStringLiteral("对端校验未通过"));
        return;
    }
    finish_serve(QStringLiteral("verified"), QStringLiteral("内容已校验"));
}

void NativeSession::finish_serve(const QString& state, const QString& detail) {
    if (m_serve == nullptr) return;
    if (m_serve->bootstrap && state != QStringLiteral("verified")) reset_bootstrap_state();
    m_reply_timer.stop();
    if (m_state != State::Ready) m_authorization_timer.stop();
    if (m_serve->file.isOpen()) m_serve->file.close();
    const QString task_id = m_serve->task_id;
    const QString path = m_serve->path;
    m_serve->active = false;
    const bool saved = save_serve_record(state);
    m_serve.reset();
    if (!saved) {
        const QString storage_error = m_transfer_error;
        m_transfer_error = state == QStringLiteral("verified")
            ? QStringLiteral("对端已报告校验通过，但本机终态回执未保存，请修复存储后重新核对。%1").arg(storage_error)
            : QStringLiteral("本机终态回执未保存，请修复存储后重新核对。%1").arg(storage_error);
        // Do not invent a durable terminal state or retract bytes already
        // verified by the peer. The previous persisted receipt remains intact.
        publish_event(QStringLiteral("文件未完成：task=%1 path=%2 %3").arg(task_id, path, m_transfer_error));
        return;
    }
    publish_event(QStringLiteral("%1：task=%2 path=%3 %4")
        .arg(state == QStringLiteral("verified") ? QStringLiteral("文件完成")
                                                 : QStringLiteral("文件未完成"),
             task_id, path, detail));
}

void NativeSession::answer_query(const p::ControlEnvelope& envelope,
                                 const p::TaskStatusMessage& request) {
    if (m_tasks == nullptr || !m_tasks->usable()) {
        send_error(envelope, p::ErrorCategory::kUnsupportedCapability,
                   QStringLiteral("本机任务查询不可用。"));
        return;
    }
    QStringList task_ids;
    for (const std::string& id : request.task_ids) task_ids.push_back(from_std(id));
    const QString direction = from_std(request.direction);
    QString query_error;
    QVector<NativeTaskRecord> records = m_tasks->query(peer_id(), task_ids, direction, 64, &query_error);
    if (!query_error.isEmpty()) {
        send_error(envelope, p::ErrorCategory::kStorageUnavailable, query_error);
        return;
    }
    p::TaskResultMessage response;
    response.envelope = envelope;
    response.state = p::TaskState::kCompleted;
    response.generation = 0;
    response.query_id = request.query_id;
    for (const NativeTaskRecord& record : records) {
        p::TaskQueryRecord item;
        item.task_id = record.task_id.toStdString();
        item.direction = record.direction.toStdString();
        item.mapping_id = record.mapping_id.toStdString();
        item.root_id = record.root_id.toStdString();
        item.path = record.path.toStdString();
        item.digest = record.digest.toStdString();
        item.state = record.state.toStdString();
        item.size_bytes = record.size_bytes;
        item.transferred_bytes = record.transferred_bytes;
        item.generation = record.generation;
        item.updated_utc = record.updated_utc;
        response.tasks.push_back(std::move(item));
    }
    QPointer<NativeSession> guard(this);
    send(p::MessageType::kTaskResult, p::to_json(response));
    if (!guard || m_state != State::Ready) return;
    publish_event(QStringLiteral("任务查询应答：query_id=%1 tasks=%2")
        .arg(from_std(request.query_id)).arg(response.tasks.size()));
}

bool NativeSession::query_tasks(const QString& query_id, const QStringList& task_ids,
                                const QString& direction, QString* error) {
    const auto fail_query = [error](const QString& message) {
        if (error != nullptr) *error = message;
        return false;
    };
    if (m_state != State::Ready) return fail_query(QStringLiteral("会话尚未就绪。"));
    if (m_tasks == nullptr || !m_tasks->usable())
        return fail_query(QStringLiteral("本机任务记录不可用。"));
    if (!m_remote_capabilities.has("task.query"))
        return fail_query(QStringLiteral("对方未声明任务查询能力。"));
    if (serving()) return fail_query(QStringLiteral("文件传输进行中，请完成后再查询。"));
    if (m_query_pending) return fail_query(QStringLiteral("已有任务查询等待应答。"));
    if (query_id.isEmpty() || query_id.size() > 128)
        return fail_query(QStringLiteral("查询标识无效。"));
    if (task_ids.size() > 64)
        return fail_query(QStringLiteral("一次最多查询六十四项任务。"));
    if (!direction.isEmpty() && direction != QStringLiteral("receive") &&
        direction != QStringLiteral("serve")) {
        return fail_query(QStringLiteral("任务方向无效。"));
    }
    p::TaskStatusMessage request;
    request.envelope = m_envelope;
    request.request = "query";
    request.query_id = query_id.toStdString();
    request.direction = direction.toStdString();
    for (const QString& id : task_ids) {
        if (id.isEmpty() || id.size() > 128) return fail_query(QStringLiteral("任务标识无效。"));
        request.task_ids.push_back(id.toStdString());
    }
    m_query_id = query_id;
    m_query_pending = true;
    m_query_result.clear();
    m_query_error.clear();
    QPointer<NativeSession> guard(this);
    send(p::MessageType::kTaskStatus, p::to_json(request));
    if (!guard) return fail_query(QStringLiteral("会话已关闭。"));
    if (m_state != State::Ready) {
        m_query_pending = false;
        return fail_query(m_error);
    }
    m_reply_timer.start(static_cast<int>(p::kAckTimeoutMs));
    return true;
}

}  // namespace stsync::desktop



