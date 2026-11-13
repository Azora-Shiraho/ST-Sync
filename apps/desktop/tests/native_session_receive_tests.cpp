// Actual TLS, NativeSession hello/framing/ACK/query and production share/receive
// stores. Only the unsupported Linux credential-storage boundary is wrapped.
#include <test_support.hpp>
#include "runtime/native_session.hpp"
#include "runtime/managed_live_source_hold.hpp"
#include "stsync/protocol/frame.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <deque>
#include <functional>
#include <stdexcept>

#define REQUIRE_SESSION(condition) do { if (!(condition)) throw std::runtime_error("Session check failed: " #condition); } while (false)

namespace {
using namespace stsync::desktop;
namespace p = stsync::protocol;
QMap<QString, NativeIdentity> identities;
int unexpected_remember_calls = 0;

bool await(const std::function<bool()>& predicate, int timeout_ms = 10000) {
    QElapsedTimer timer; timer.start();
    while (!predicate() && timer.elapsed() < timeout_ms) {
        QCoreApplication::processEvents(); QThread::msleep(1);
    }
    return predicate();
}
void pump(int milliseconds = 30) {
    QElapsedTimer timer; timer.start();
    while (timer.elapsed() < milliseconds) {
        QCoreApplication::processEvents(); QThread::msleep(1);
    }
}
QByteArray read_file(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
void write_file(const QString& path, const QByteArray& data) {
    REQUIRE_SESSION(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    REQUIRE_SESSION(file.open(QIODevice::WriteOnly));
    REQUIRE_SESSION(file.write(data) == data.size());
}
NativeIdentity fixture_identity(const char* prefix) {
    const QByteArray base = QByteArray("STSYNC_SESSION_") + prefix;
    NativeIdentity identity;
    identity.certificate = QSslCertificate(read_file(qEnvironmentVariable((base + "_CERT").constData())));
    identity.private_key = QSslKey(read_file(qEnvironmentVariable((base + "_KEY").constData())), QSsl::Rsa);
    REQUIRE_SESSION(!identity.certificate.isNull() && !identity.private_key.isNull());
    return identity;
}
struct WireFrame {
    p::FrameHeader header;
    QByteArray payload;
    bool dropped{false};
    p::JsonValue body() const {
        const auto decoded = p::decode_control(header.type, payload.toStdString());
        REQUIRE_SESSION(decoded.has_value());
        return *decoded;
    }
};

// Faults alter transport only, after the production serializer and before TLS.
// An acknowledged write is not evidence that the peer consumed that message.
class WireSocket final : public QSslSocket {
public:
    using QSslSocket::QSslSocket;
    std::vector<WireFrame> frames;
    bool drop_ack{false}, drop_result{false}, corrupt_chunk{false}, wrong_nonce{false};
    bool fragmented{false}, hold_chunk{false}, hold_end{false}, wrong_end_binding{false}, wrong_end_sequence{false};
    int wrong_chunk_sequence{0};
    QByteArray held;
    void release_held() {
        REQUIRE_SESSION(!held.isEmpty());
        const auto bytes = held; held.clear();
        REQUIRE_SESSION(QSslSocket::writeData(bytes.constData(), bytes.size()) == bytes.size());
    }
    std::function<void(const WireFrame&)> observe;
    std::function<void()> fragment_boundary;
    int fragments{0};
    int count(p::MessageType type) const {
        return static_cast<int>(std::count_if(frames.begin(), frames.end(), [type](const auto& frame) {
            return frame.header.type == type;
        }));
    }
    const WireFrame& last(p::MessageType type) const {
        for (auto it = frames.rbegin(); it != frames.rend(); ++it)
            if (it->header.type == type) return *it;
        throw std::runtime_error("Expected outgoing frame was not observed");
    }
protected:
    qint64 writeData(const char* input, qint64 length) override {
        QByteArray bytes(input, length);
        p::FrameHeader header;
        REQUIRE_SESSION(p::decode_header(reinterpret_cast<const std::uint8_t*>(bytes.constData()),
            static_cast<std::size_t>(bytes.size()), header) == p::FrameError::kOk);
        REQUIRE_SESSION(length == static_cast<qint64>(p::kHeaderSize + header.payload_length));
        WireFrame frame{header, bytes.mid(static_cast<qsizetype>(p::kHeaderSize)), false};
        REQUIRE_SESSION(p::validate_payload(header, reinterpret_cast<const std::uint8_t*>(frame.payload.constData()),
            static_cast<std::size_t>(frame.payload.size())) == p::FrameError::kOk);
        if (drop_ack && header.type == p::MessageType::kTaskStatus) {
            p::TaskStatusMessage status;
            REQUIRE_SESSION(p::from_json(frame.body(), status));
            frame.dropped = status.request != "query";
        }
        if (drop_result && header.type == p::MessageType::kTaskResult) frame.dropped = true;
        frames.push_back(frame);
        if (observe) observe(frames.back());
        if (frame.dropped) return length;
        if ((hold_chunk && header.type == p::MessageType::kFileChunk) ||
            (hold_end && header.type == p::MessageType::kFileEnd)) {
            REQUIRE_SESSION(held.isEmpty()); held = bytes; return length;
        }
        if (header.type == p::MessageType::kFileChunk &&
            ((wrong_chunk_sequence == 1 && header.sequence == 0) ||
             (wrong_chunk_sequence == 2 && header.sequence == 1))) {
            header.sequence = wrong_chunk_sequence == 1 ? 1 : 0;
            const auto encoded = p::encode_header(header);
            bytes.replace(qsizetype{0}, static_cast<qsizetype>(encoded.size()),
                reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
        }
        if (corrupt_chunk && header.type == p::MessageType::kFileChunk) {
            bytes[bytes.size() - 1] = static_cast<char>(bytes.back() ^ 1);
        }
        if (wrong_end_sequence && header.type == p::MessageType::kFileEnd) {
            ++header.sequence;
            const auto encoded = p::encode_header(header);
            bytes.replace(qsizetype{0}, static_cast<qsizetype>(encoded.size()),
                reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
        }
        if (wrong_end_binding && header.type == p::MessageType::kFileEnd) {
            p::FileReadMessage end;
            REQUIRE_SESSION(p::from_json(frame.body(), end, p::MessageType::kFileEnd));
            ++end.stream_id;
            const auto payload = p::encode_control(header.type, p::to_json(end, p::MessageType::kFileEnd));
            header.payload_length = payload.size();
            header.payload_crc32 = p::crc32(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
            const auto encoded = p::encode_header(header);
            bytes = QByteArray(reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
            bytes.append(payload.data(), static_cast<qsizetype>(payload.size()));
        }
        if (wrong_nonce && header.type == p::MessageType::kHelloAck) {
            p::HelloAckMessage ack;
            REQUIRE_SESSION(p::from_json(frame.body(), ack));
            ack.accepted_nonce = "wrong-synthetic-nonce";
            const auto payload = p::encode_control(header.type, p::to_json(ack));
            header.payload_length = payload.size();
            header.payload_crc32 = p::crc32(reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
            const auto encoded = p::encode_header(header);
            bytes = QByteArray(reinterpret_cast<const char*>(encoded.data()), static_cast<qsizetype>(encoded.size()));
            bytes.append(payload.data(), static_cast<qsizetype>(payload.size()));
        }
        if (!fragmented) {
            const auto written = QSslSocket::writeData(bytes.constData(), bytes.size());
            return written == bytes.size() ? length : -1;
        }
        // Preserve ordering across all frames while forcing separate TLS writes
        // inside both the 32-byte header and the payload.
        pending.push_back(bytes.left(7));
        pending.push_back(bytes.mid(7, 25));
        for (qsizetype offset = 32; offset < bytes.size(); offset += 8192)
            pending.push_back(bytes.mid(offset, 8192));
        if (!scheduled) { scheduled = true; QTimer::singleShot(0, this, [this] { flush_fragment(); }); }
        return length;
    }
private:
    std::deque<QByteArray> pending;
    bool scheduled{false};
    void flush_fragment() {
        if (fragment_boundary) fragment_boundary();
        if (pending.empty() || state() != ConnectedState) { scheduled = false; pending.clear(); return; }
        const auto bytes = pending.front(); pending.pop_front();
        REQUIRE_SESSION(QSslSocket::writeData(bytes.constData(), bytes.size()) == bytes.size());
        ++fragments;
        QTimer::singleShot(3, this, [this] { flush_fragment(); });
    }
};
}

// GNU linker wrapping applies only to this executable. Production desktop and
// its static library retain their original fail-closed credential functions.
extern "C" bool fixture_load_identity(const QString&, stsync::desktop::NativeIdentity*, QString*)
    asm("__wrap__ZN6stsync7desktop20load_native_identityERK7QStringPNS0_14NativeIdentityEPS1_");
extern "C" bool fixture_load_identity(const QString& path, stsync::desktop::NativeIdentity* identity, QString* error) {
    if (!identity || !identities.contains(path)) {
        if (error) *error = QStringLiteral("Synthetic identity not registered");
        return false;
    }
    *identity = identities.value(path);
    return true;
}
extern "C" bool fixture_remember_peer(const QString&, const QSslCertificate&, bool, bool, QString*)
    asm("__wrap__ZN6stsync7desktop20remember_native_peerERK7QStringRK15QSslCertificatebbPS1_");
extern "C" bool fixture_remember_peer(const QString&, const QSslCertificate&, bool, bool, QString* error) {
    ++unexpected_remember_calls;
    if (error) *error = QStringLiteral("This fixture permits remembered peers only");
    return false;
}

namespace stsync::desktop {
struct NativeSessionTestAccess {
    // Installs the actual production custody object, not a qualification token.
    // No runtime process is launched; these tests cover transfer admission only.
    static void hold(NativeSession& session, TavernRunner& runner, TaskController& tasks) {
        session.m_bootstrap_live_hold = std::make_unique<ManagedLiveSourceHold>(runner, tasks);
    }
    static bool scanning(const NativeSession& session) { return session.m_share_scan != nullptr; }

    static qsizetype buffered(const NativeSession& session) { return session.m_buffer.size(); }
    static NativeReceiveWorker::Snapshot worker(const NativeSession& session) {
        return session.m_receive_worker ? session.m_receive_worker->snapshot() : session.m_receive_snapshot;
    }
};
}

namespace {
class Pair final : public QTcpServer {
public:
    QString reader_identity, source_identity;
    NativeTaskStore& receive_tasks;
    NativeTaskStore& serve_tasks;
    NativeShareStore& shares;
    NativeShareSource source;
    WireSocket reader_socket;
    std::unique_ptr<NativeSession> reader;
    std::unique_ptr<WireSocket> source_socket;
    std::unique_ptr<NativeSession> provider;
    bool source_fragments{false}, source_bad_nonce{false};
    Pair(QString reader_path, QString source_path, NativeTaskStore& receives,
         NativeTaskStore& serves, NativeShareStore& share_store)
        : reader_identity(std::move(reader_path)), source_identity(std::move(source_path)),
          receive_tasks(receives), serve_tasks(serves), shares(share_store) {
        reader = std::make_unique<NativeSession>(reader_socket, reader_identity,
            native_fingerprint(identities.value(source_identity).certificate), true);
        reader->attach_task_store(&receive_tasks);
        reader->set_terminal_receipt(true);
    }
    ~Pair() override {
        reader.reset(); provider.reset();
    }
    void connect_pair(bool ready = true) {
        REQUIRE_SESSION(listen(QHostAddress::LocalHost, 0));
        reader_socket.connectToHostEncrypted("127.0.0.1", serverPort());
        REQUIRE_SESSION(await([&] {
            return reader->state() == NativeSession::State::Failed ||
                (provider && (provider->state() == NativeSession::State::Failed ||
                (reader->state() == NativeSession::State::Ready && provider->state() == NativeSession::State::Ready)));
        }));
        if (ready) {
            REQUIRE_SESSION(reader->state() == NativeSession::State::Ready);
            REQUIRE_SESSION(provider->state() == NativeSession::State::Ready);
            REQUIRE_SESSION(reader_socket.isEncrypted() && source_socket->isEncrypted());
            REQUIRE_SESSION(reader->peer_id() == identities.value(source_identity).device_id());
            REQUIRE_SESSION(provider->peer_id() == identities.value(reader_identity).device_id());
            REQUIRE_SESSION(reader_socket.count(p::MessageType::kHello) == 1);
            REQUIRE_SESSION(source_socket->count(p::MessageType::kHelloAck) == 1);
            REQUIRE_SESSION(reader_socket.count(p::MessageType::kPairConfirm) == 1);
            REQUIRE_SESSION(source_socket->count(p::MessageType::kPairConfirm) == 1);
            REQUIRE_SESSION(unexpected_remember_calls == 0);
        }
    }
    void manifest() {
        REQUIRE_SESSION(reader->request_manifest());
        REQUIRE_SESSION(await([&] { return reader->manifest_ready() || reader->state() == NativeSession::State::Failed; }));
        REQUIRE_SESSION(reader->manifest_ready() && reader->manifest().entries.size() == 1);
        REQUIRE_SESSION(reader_socket.count(p::MessageType::kManifestRequest) == 1);
        REQUIRE_SESSION(source_socket->count(p::MessageType::kManifestResponse) == 1);
    }
    void disconnect_pair() {
        reader_socket.abort();
        REQUIRE_SESSION(await([&] {
            return !reader->receive_worker_active() && provider && !provider->serving() &&
                !source_socket->isEncrypted();
        }));
    }
protected:
    void incomingConnection(qintptr descriptor) override {
        source_socket = std::make_unique<WireSocket>();
        source_socket->fragmented = source_fragments;
        source_socket->wrong_nonce = source_bad_nonce;
        REQUIRE_SESSION(source_socket->setSocketDescriptor(descriptor));
        provider = std::make_unique<NativeSession>(*source_socket, source_identity,
            native_fingerprint(identities.value(reader_identity).certificate), false);
        provider->attach_task_store(&serve_tasks);
        provider->attach_share(&shares, &source);
        source_socket->startServerEncryption();
    }
};

struct Fixture {
    QTemporaryDir temporary;
    QString reader_identity{temporary.path() + "/reader-identity"};
    QString source_identity{temporary.path() + "/source-identity"};
    NativeTaskStore receives{temporary.path() + "/receive-tasks"};
    NativeTaskStore serves{temporary.path() + "/serve-tasks"};
    NativeShareStore shares{temporary.path() + "/shares"};
    QByteArray content{192 * 1024 + 19, 's'};
    Fixture() {
        REQUIRE_SESSION(temporary.isValid());
        REQUIRE_SESSION(QDir().mkpath(temporary.path() + "/receive-space"));
        auto reader = fixture_identity("READER"), source = fixture_identity("SOURCE");
        REQUIRE_SESSION(reader.device_id() != source.device_id());
        reader.peers.insert(source.device_id(), {source.device_id(), native_fingerprint(source.certificate)});
        source.peers.insert(reader.device_id(), {reader.device_id(), native_fingerprint(reader.certificate)});
        identities.insert(reader_identity, reader); identities.insert(source_identity, source);
        for (qsizetype i = 0; i < content.size(); ++i) content[i] = static_cast<char>(i % 251);
        write_file(temporary.path() + "/source/cards/synthetic.bin", content);
        NativeShareMapping mapping; QString error;
        REQUIRE_SESSION(shares.grant(reader.device_id(), temporary.path() + "/source", &mapping, &error));
    }
    ~Fixture() { identities.remove(reader_identity); identities.remove(source_identity); }
    std::unique_ptr<Pair> pair() {
        return std::make_unique<Pair>(reader_identity, source_identity, receives, serves, shares);
    }
    NativeTaskRecord receive_record(const QString& id) const {
        NativeTaskStore reopened(temporary.path() + "/receive-tasks"); NativeTaskRecord record;
        REQUIRE_SESSION(reopened.find(id, &record)); return record;
    }
    NativeTaskRecord serve_record(const QString& id) const {
        NativeTaskStore reopened(temporary.path() + "/serve-tasks"); NativeTaskRecord record;
        REQUIRE_SESSION(reopened.find(id, &record)); return record;
    }
    QString request(Pair& pair) {
        REQUIRE_SESSION(pair.reader->receive_file(0, temporary.path() + "/receive-space"));
        REQUIRE_SESSION(await([&] { return pair.reader_socket.count(p::MessageType::kFileRequest) == 1; }));
        p::FileReadMessage request;
        REQUIRE_SESSION(p::from_json(pair.reader_socket.last(p::MessageType::kFileRequest).body(), request, p::MessageType::kFileRequest));
        REQUIRE_SESSION(request.stream_id == 1 && request.size_bytes == static_cast<std::uint64_t>(content.size()));
        return QString::fromStdString(request.envelope.task_id);
    }
    void completed(Pair& pair, const QString& id) {
        REQUIRE_SESSION(await([&] { return !pair.reader->file_busy() && !pair.provider->serving(); }));
        REQUIRE_SESSION(pair.reader->state() == NativeSession::State::Ready);
        REQUIRE_SESSION(pair.provider->state() == NativeSession::State::Ready);
        REQUIRE_SESSION(receive_record(id).state == "verified" && serve_record(id).state == "verified");
        REQUIRE_SESSION(read_file(pair.reader->received_path()) == content);
        REQUIRE_SESSION(pair.provider->serve_chunks_acked() == 4);
        REQUIRE_SESSION(pair.source_socket->count(p::MessageType::kFileChunk) == 4);
        REQUIRE_SESSION(pair.source_socket->count(p::MessageType::kFileEnd) == 1);
        REQUIRE_SESSION(pair.reader_socket.count(p::MessageType::kTaskResult) == 1);
    }
};
}

STSYNC_TEST(native_session_tls_fragmented_hello_manifest_chunks_and_write_ack) {
    Fixture fixture; auto pair = fixture.pair();
    pair->source_fragments = true;
    pair->reader_socket.fragmented = true;
    int partial_headers = 0, partial_payloads = 0, acknowledgements = 0;
    pair->connect_pair();
    pair->source_socket->fragment_boundary = [&] {
        const auto size = NativeSessionTestAccess::buffered(*pair->reader);
        if (size > 0 && size < 32) ++partial_headers;
        if (size >= 32) ++partial_payloads;
    };
    pair->manifest();
    pair->reader_socket.observe = [&](const WireFrame& frame) {
        if (frame.header.type != p::MessageType::kTaskStatus) return;
        p::TaskStatusMessage status; REQUIRE_SESSION(p::from_json(frame.body(), status));
        if (status.request == "query") return;
        const auto snapshot = NativeSessionTestAccess::worker(*pair->reader);
        REQUIRE_SESSION(snapshot.bytes == status.transferred_bytes);
        REQUIRE_SESSION(snapshot.written_chunks == static_cast<quint64>(++acknowledgements));
    };
    const auto id = fixture.request(*pair);
    fixture.completed(*pair, id);
    REQUIRE_SESSION(partial_headers > 0 && partial_payloads > 0 && acknowledgements == 4);
    REQUIRE_SESSION(pair->source_socket->fragments > 12);
}

STSYNC_TEST(native_session_tls_lost_chunk_ack_disconnect_and_explicit_zero_retry) {
    Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    pair->reader_socket.drop_ack = true;
    const auto id = fixture.request(*pair);
    REQUIRE_SESSION(await([&] { return pair->reader_socket.count(p::MessageType::kTaskStatus) == 1; }));
    pump();
    REQUIRE_SESSION(pair->provider->serve_chunks_acked() == 0);
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileChunk) == 1);
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileEnd) == 0);
    REQUIRE_SESSION(pair->reader->received_bytes() == 64 * 1024);
    pair->disconnect_pair();
    REQUIRE_SESSION(fixture.receive_record(id).state == "interrupted");
    REQUIRE_SESSION(fixture.receive_record(id).transferred_bytes == 64 * 1024);
    REQUIRE_SESSION(fixture.serve_record(id).state == "interrupted");
    REQUIRE_SESSION(pair->reader->received_path().isEmpty());
    pair.reset(); pair = fixture.pair(); pair->connect_pair();
    pump(); REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kFileRequest) == 0);
    REQUIRE_SESSION(!pair->reader->receive_file(0, fixture.temporary.path() + "/receive-space"));
    pair->manifest(); pump();
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kFileRequest) == 0);
    bool zero_pending = false;
    pair->reader_socket.observe = [&](const WireFrame& frame) {
        if (frame.header.type == p::MessageType::kFileRequest) {
            zero_pending = fixture.receive_record(id).state == "pending" && fixture.receive_record(id).transferred_bytes == 0;
        }
    };
    REQUIRE_SESSION(fixture.request(*pair) == id);
    fixture.completed(*pair, id);
    REQUIRE_SESSION(zero_pending);
    const auto first_chunk = std::find_if(pair->source_socket->frames.begin(), pair->source_socket->frames.end(),
        [](const auto& frame) { return frame.header.type == p::MessageType::kFileChunk; });
    REQUIRE_SESSION(first_chunk != pair->source_socket->frames.end());
    REQUIRE_SESSION(first_chunk->header.sequence == 0 && first_chunk->payload == fixture.content.left(64 * 1024));
    const auto& last_chunk = pair->source_socket->last(p::MessageType::kFileChunk);
    REQUIRE_SESSION(last_chunk.header.sequence == 3);
}

STSYNC_TEST(native_session_tls_lost_terminal_receipt_query_and_local_verified_reuse) {
    Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    pair->reader_socket.drop_result = true;
    const auto id = fixture.request(*pair);
    REQUIRE_SESSION(await([&] { return !pair->reader->file_busy() && pair->reader_socket.count(p::MessageType::kTaskResult) == 1; }));
    REQUIRE_SESSION(pair->reader_socket.last(p::MessageType::kTaskResult).dropped);
    REQUIRE_SESSION(pair->provider->serving());
    REQUIRE_SESSION(fixture.receive_record(id).state == "verified");
    REQUIRE_SESSION(fixture.serve_record(id).state == "pending");
    const auto path = pair->reader->received_path(); REQUIRE_SESSION(read_file(path) == fixture.content);
    pair->disconnect_pair();
    REQUIRE_SESSION(fixture.receive_record(id).state == "verified");
    REQUIRE_SESSION(fixture.serve_record(id).state == "interrupted");
    pair.reset(); pair = fixture.pair(); pair->connect_pair();
    QString error;
    REQUIRE_SESSION(pair->provider->query_tasks("synthetic-lost-result", {id}, "receive", &error));
    REQUIRE_SESSION(await([&] { return !pair->provider->query_pending(); }));
    REQUIRE_SESSION(pair->provider->query_error().isEmpty());
    const auto results = pair->provider->query_result();
    REQUIRE_SESSION(results.size() == 1 && results[0].task_id == id && results[0].state == "verified");
    REQUIRE_SESSION(results[0].transferred_bytes == static_cast<quint64>(fixture.content.size()));
    REQUIRE_SESSION(fixture.serve_record(id).state == "interrupted");
    pair->manifest();
    REQUIRE_SESSION(pair->reader->receive_file(0, fixture.temporary.path() + "/receive-space"));
    REQUIRE_SESSION(await([&] { return !pair->reader->file_busy(); }));
    REQUIRE_SESSION(pair->reader->received_path() == path && read_file(path) == fixture.content);
    REQUIRE_SESSION(pair->reader->receive_checked_bytes() == static_cast<quint64>(fixture.content.size()));
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kFileRequest) == 0);
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileChunk) == 0);
    REQUIRE_SESSION(fixture.receive_record(id).state == "verified");
}

STSYNC_TEST(native_session_tls_bad_nonce_rejects_before_manifest_or_tasks) {
    Fixture fixture; auto pair = fixture.pair(); pair->source_bad_nonce = true; pair->connect_pair(false);
    REQUIRE_SESSION(pair->reader->state() == NativeSession::State::Failed);
    REQUIRE_SESSION(pair->reader->error().contains(QStringLiteral("握手应答不符")));
    REQUIRE_SESSION(!pair->reader->request_manifest());
    REQUIRE_SESSION(fixture.receives.size() == 0 && fixture.serves.size() == 0);
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kFileRequest) == 0);
}

STSYNC_TEST(native_session_tls_bad_chunk_crc_interrupts_without_ack_or_verified) {
    Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    pair->source_socket->corrupt_chunk = true;
    const auto id = fixture.request(*pair);
    REQUIRE_SESSION(await([&] { return pair->reader->state() == NativeSession::State::Failed && !pair->reader->receive_worker_active(); }));
    REQUIRE_SESSION(pair->reader->error().contains(QStringLiteral("内容校验失败")));
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskStatus) == 0);
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskResult) == 0);
    REQUIRE_SESSION(fixture.receive_record(id).state == "interrupted");
    REQUIRE_SESSION(fixture.receive_record(id).transferred_bytes == 0);
    REQUIRE_SESSION(pair->reader->received_path().isEmpty());
}

namespace {
void check_wrong_sequence(int mode) {
    Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    pair->source_socket->wrong_chunk_sequence = mode;
    const auto id = fixture.request(*pair);
    REQUIRE_SESSION(await([&] { return pair->source_socket->count(p::MessageType::kFileChunk) == mode; }));
    // A malformed frame on the active stream must stop the transfer, not
    // silently wait for a reply or inactivity timeout. No timer is changed.
    const bool rejected = await([&] { return pair->reader->state() == NativeSession::State::Failed; }, 1000);
    std::cout << "  sequence_mode=" << mode << " rejected=" << rejected
        << " reader_ready=" << (pair->reader->state() == NativeSession::State::Ready)
        << " provider_ready=" << (pair->provider->state() == NativeSession::State::Ready)
        << " received_bytes=" << pair->reader->received_bytes()
        << " acknowledged_chunks=" << pair->provider->serve_chunks_acked() << '\n';
    REQUIRE_SESSION(rejected);
    REQUIRE_SESSION(await([&] { return !pair->reader->receive_worker_active() && !pair->provider->serving(); }));
    REQUIRE_SESSION(fixture.serve_record(id).state == "interrupted");
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskStatus) == mode - 1);
    REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskResult) == 0);
    REQUIRE_SESSION(fixture.receive_record(id).state == "interrupted");
    REQUIRE_SESSION(fixture.receive_record(id).transferred_bytes == static_cast<quint64>((mode - 1) * 64 * 1024));
    REQUIRE_SESSION(pair->reader->received_path().isEmpty());
}
}
STSYNC_TEST(native_session_tls_active_stream_sequence_gap_is_rejected) { check_wrong_sequence(1); }
STSYNC_TEST(native_session_tls_active_stream_sequence_duplicate_is_rejected) { check_wrong_sequence(2); }

STSYNC_TEST(native_session_tls_cancelled_stream_late_chunk_or_end_is_harmless) {
    for (const bool end : {false, true}) {
        Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
        pair->source_socket->hold_chunk = !end;
        pair->source_socket->hold_end = end;
        const auto id = fixture.request(*pair);
        REQUIRE_SESSION(await([&] { return !pair->source_socket->held.isEmpty(); }));
        REQUIRE_SESSION(pair->reader->cancel_transfer());
        REQUIRE_SESSION(await([&] { return !pair->reader->receive_worker_active() && !pair->provider->serving(); }));
        REQUIRE_SESSION(fixture.receive_record(id).state == "interrupted");
        REQUIRE_SESSION(fixture.serve_record(id).state == "failed");
        const int prior_acks = pair->reader_socket.count(p::MessageType::kTaskStatus);
        pair->source_socket->release_held(); pump();
        REQUIRE_SESSION(pair->reader->state() == NativeSession::State::Ready);
        REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskStatus) == prior_acks);
        REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskResult) == 0);
        REQUIRE_SESSION(pair->reader->received_path().isEmpty());
        REQUIRE_SESSION(pair->reader->ping());
        REQUIRE_SESSION(await([&] { return pair->reader->pong_count() == 1; }));
        REQUIRE_SESSION(fixture.receive_record(id).state == "interrupted");
    }
}

STSYNC_TEST(native_session_tls_missing_ack_uses_real_reply_timeout_without_false_success) {
    Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    pair->reader_socket.drop_ack = true;
    const auto id = fixture.request(*pair);
    REQUIRE_SESSION(await([&] { return pair->reader_socket.count(p::MessageType::kTaskStatus) == 1; }));
    QElapsedTimer timeout; timeout.start();
    // Use the production 15-second timer unchanged, not a manually fired slot.
    REQUIRE_SESSION(await([&] {
        return !pair->provider->serving() && !pair->reader->receive_worker_active();
    }, 20000));
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileChunk) == 1);
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileEnd) == 0);
    p::ErrorMessage error;
    REQUIRE_SESSION(p::from_json(pair->source_socket->last(p::MessageType::kError).body(), error));
    REQUIRE_SESSION(error.category == p::ErrorCategory::kTransferInterrupted);
    REQUIRE_SESSION(fixture.receive_record(id).state == "interrupted");
    REQUIRE_SESSION(fixture.serve_record(id).state == "interrupted");
    REQUIRE_SESSION(pair->reader->received_path().isEmpty());
    REQUIRE_SESSION(!pair->reader->transfer_error().isEmpty());
    REQUIRE_SESSION(pair->reader->state() == NativeSession::State::Ready);
    REQUIRE_SESSION(pair->provider->state() == NativeSession::State::Ready);
    std::cout << "  real_reply_timeout_ms=" << timeout.elapsed() << " receive=interrupted serve=interrupted\n";
    // The injected omission consumed a control sequence number. Reconnect before
    // further business; this does not model TCP packet loss inside a live TLS stream.
}

STSYNC_TEST(native_session_tls_file_end_control_sequence_or_stream_binding_is_rejected) {
    for (const bool binding : {false, true}) {
        Fixture fixture; auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
        pair->source_socket->wrong_end_sequence = !binding;
        pair->source_socket->wrong_end_binding = binding;
        const auto id = fixture.request(*pair);
        REQUIRE_SESSION(await([&] { return pair->reader->state() == NativeSession::State::Failed &&
            !pair->reader->receive_worker_active() && !pair->provider->serving(); }));
        REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileEnd) == 1);
        REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskStatus) == 4);
        REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kTaskResult) == 0);
        const auto record = fixture.receive_record(id);
        REQUIRE_SESSION(record.state == "interrupted" && record.transferred_bytes == static_cast<quint64>(fixture.content.size()));
        REQUIRE_SESSION(!QFile::exists(record.staged_content_path));
        REQUIRE_SESSION(fixture.serve_record(id).state == "interrupted");
        REQUIRE_SESSION(pair->reader->received_path().isEmpty());
    }
}


STSYNC_TEST(native_session_live_custody_rejects_local_receive_without_blocking_drain) {
    Fixture fixture;
    TavernRunner runner(RunStore(path_from_utf8((fixture.temporary.path() + "/runs").toStdString())));
    TaskController tasks;
    auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    NativeSessionTestAccess::hold(*pair->reader, runner, tasks);
    for (int attempt = 0; attempt != 2; ++attempt) {
        REQUIRE_SESSION(!pair->reader->can_read_files());
        REQUIRE_SESSION(!pair->reader->request_manifest());
        REQUIRE_SESSION(!pair->reader->receive_file(0, fixture.temporary.path() + "/receive-space"));
        REQUIRE_SESSION(!pair->reader->receive_worker_active());
        REQUIRE_SESSION(!pair->reader->file_busy());
        REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kFileRequest) == 0);
        REQUIRE_SESSION(pair->reader_socket.count(p::MessageType::kManifestRequest) == 1);
        pair->reader->cancel_bootstrap_live_hold();
    }
    pair->disconnect_pair();
}

STSYNC_TEST(native_session_live_custody_rejects_inbound_manifest_before_scan) {
    Fixture fixture;
    TavernRunner runner(RunStore(path_from_utf8((fixture.temporary.path() + "/runs").toStdString())));
    TaskController tasks;
    auto pair = fixture.pair(); pair->connect_pair();
    NativeSessionTestAccess::hold(*pair->provider, runner, tasks);
    REQUIRE_SESSION(pair->reader->request_manifest());
    REQUIRE_SESSION(await([&] { return !pair->reader->file_busy(); }));
    REQUIRE_SESSION(!pair->reader->manifest_ready());
    REQUIRE_SESSION(!NativeSessionTestAccess::scanning(*pair->provider));
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kManifestResponse) == 0);
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kError) == 1);
    REQUIRE_SESSION(pair->provider->state() == NativeSession::State::Ready);
    pair->disconnect_pair();
}

STSYNC_TEST(native_session_cancelled_live_custody_rejects_inbound_file_before_open) {
    Fixture fixture;
    TavernRunner runner(RunStore(path_from_utf8((fixture.temporary.path() + "/runs").toStdString())));
    TaskController tasks;
    auto pair = fixture.pair(); pair->connect_pair(); pair->manifest();
    NativeSessionTestAccess::hold(*pair->provider, runner, tasks);
    pair->provider->cancel_bootstrap_live_hold();
    const auto id = fixture.request(*pair);
    REQUIRE_SESSION(await([&] { return !pair->reader->file_busy(); }));
    REQUIRE_SESSION(!pair->provider->serving());
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileChunk) == 0);
    REQUIRE_SESSION(pair->source_socket->count(p::MessageType::kFileEnd) == 0);
    NativeTaskRecord record;
    REQUIRE_SESSION(!fixture.serves.find(id, &record));
    REQUIRE_SESSION(pair->reader->received_path().isEmpty());
    REQUIRE_SESSION(pair->provider->state() == NativeSession::State::Ready);
    pair->disconnect_pair();
}
