#include <test_support.hpp>
#include "bootstrap_test_access.hpp"
#include "runtime/managed_source_pause.hpp"
#include "runtime/native_session.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <functional>
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
#include <QTcpServer>
#include <QSslConfiguration>
#endif

namespace stsync::desktop {
struct BootstrapSourceBridgeTestAccess {
    static protocol::CapabilitySet capabilities(const NativeSession& session) { return session.advertised_capabilities(); }
    static void use_private_copy(NativeSession& session, std::unique_ptr<NativeBootstrapSource> source) {
        session.m_bootstrap = std::move(source);
    }
    static bool publication_allowed(const NativeSession& session, const NativeShareMapping& mapping,
                                    const protocol::BootstrapMessage& request, QString* error) {
        return session.bootstrap_publication_allowed(mapping, request, error);
    }
    static bool prepare(NativeSession& session, const NativeShareMapping& mapping,
                        const protocol::BootstrapMessage& request, QString* error) {
        return session.prepare_bootstrap(mapping, request, error);
    }
    static void receive_request(NativeSession& session, const protocol::BootstrapMessage& request) {
        session.m_state = NativeSession::State::Ready;
        session.m_hello = true; session.m_envelope = request.envelope;
        session.m_remote_capabilities.add(protocol::kBootstrapCapability);
        session.receive(protocol::MessageType::kTaskSubmit, protocol::bootstrap_to_json(request));
    }
    static void poll_stale_pending(NativeSession& session, const protocol::BootstrapMessage& request) {
        session.m_bootstrap_pending = true;
        session.m_bootstrap_prepare = request;
        session.m_bootstrap_ready = request;
        session.m_bootstrap_ready.snapshot_id = "stale-ready";
        session.m_bootstrap_timer.start();
        session.poll_bootstrap();
    }
    // These methods seed otherwise unreachable states, then call the production
    // queue/cleanup methods. They never grant a source publication permit or TLS.
    static void seed(NativeSession& session, const NativeShareMapping& mapping,
                     const protocol::BootstrapMessage& prepare,
                     const protocol::BootstrapMessage& ready) {
        session.m_state = NativeSession::State::Ready;
        session.m_envelope = prepare.envelope;
        session.m_bootstrap_mapping = mapping;
        session.m_bootstrap_prepare = prepare;
        session.m_bootstrap_ready = ready;
        session.m_bootstrap_pending = false;
        session.m_bootstrap_timer.stop();
        session.m_serve.reset();
    }
    static void stream(NativeSession& session, const NativeShareMapping& mapping,
                       const protocol::BootstrapMessage& request, bool bootstrap = true) {
        session.m_serve = std::make_unique<NativeSession::ServeFile>();
        auto& serve = *session.m_serve;
        serve.bootstrap = bootstrap; serve.bootstrap_request = request;
        serve.source_mapping = mapping; serve.task_id = QString::fromStdString(request.job_id);
        serve.mapping_id = mapping.mapping_id; serve.root_id = mapping.root_id;
        serve.path = QString::fromStdString(request.entry.path);
        serve.digest_hex = QString::fromStdString(request.entry.digest.substr(7));
        serve.size = request.entry.size_bytes; serve.stream = request.stream_id;
        serve.sent = serve.size; serve.hash_done = true;
    }
    static bool control(NativeSession& session, protocol::MessageType type,
                        const protocol::JsonValue& body, QString* error) {
        return session.queue_control(type, body, error);
    }
    static bool binary(NativeSession& session, quint32 stream, QString* error) {
        return session.queue_binary(stream, 0, QByteArray("fixture-chunk"), error);
    }
    static quint32 sequence(const NativeSession& session) { return session.m_sent; }
    static void reset(NativeSession& session) { session.reset_bootstrap_state(); }
    static void cancel(NativeSession& session) { session.cancel_bootstrap(QStringLiteral("fixture cancel")); }
    static void disconnected(NativeSession& session) { session.handle_disconnected(); }
    static void fail(NativeSession& session) { session.fail(QStringLiteral("fixture failure")); }
    static bool cleared(const NativeSession& session) {
        return idle_without_ready(session) && session.m_bootstrap_prepare.job_id.empty() &&
            session.m_bootstrap_ready.job_id.empty() && session.m_bootstrap_mapping.peer.isEmpty() &&
            session.m_bootstrap_mapping.mapping_id.isEmpty() && session.m_bootstrap_mapping.root_id.isEmpty() &&
            session.m_bootstrap_mapping.root_path.isEmpty() && session.m_bootstrap_mapping.grant_token.isEmpty() &&
            session.m_bootstrap_mapping.authorized_ns == 0 && !session.m_bootstrap_mapping.active;
    }
    static void mutate_context(NativeSession& session, int variant) {
        switch (variant) {
        case 0: session.m_bootstrap_prepare.job_id = "other"; break;
        case 1: session.m_bootstrap_prepare.mapping_id = "other"; break;
        case 2: session.m_bootstrap_prepare.root_id = "other"; break;
        case 3: session.m_bootstrap_prepare.envelope.session_id = "other"; break;
        case 4: session.m_bootstrap_prepare.envelope.request_id = "other"; break;
        case 5: session.m_bootstrap_prepare.op = "ready"; break;
        case 6: session.m_bootstrap_prepare.categories.clear(); break;
        case 7: session.m_bootstrap_prepare.max_bytes = 1; break;
        case 8: session.m_bootstrap_prepare.op = "resume"; session.m_bootstrap_prepare.snapshot_id = "old"; break;
        case 9: session.m_bootstrap_ready.job_id = "other"; break;
        case 10: session.m_bootstrap_ready.mapping_id = "other"; break;
        case 11: session.m_bootstrap_ready.root_id = "other"; break;
        case 12: session.m_bootstrap_ready.snapshot_id.clear(); break;
        case 13: session.m_bootstrap_ready.scope_digest = "sha256:" + std::string(64, '1'); break;
        case 14: session.m_bootstrap_ready.index_digest = "bad-digest"; break;
        case 15: session.m_bootstrap_ready.total_files = 0; break;
        case 16: session.m_bootstrap_ready.total_bytes = session.m_bootstrap_prepare.max_bytes + 1; break;
        case 17: session.m_bootstrap_mapping.mapping_id = "other"; break;
        case 18: session.m_bootstrap_mapping.root_id = "other"; break;
        case 19: session.m_bootstrap_mapping.grant_token.clear(); break;
        case 20: session.m_bootstrap_mapping.active = false; break;
        case 21: session.m_bootstrap_mapping.root_path += "/missing"; break;
        case 22: session.m_bootstrap_mapping.authorized_ns = 0; break;
        case 23: session.m_envelope.session_id = "old-session"; break;
        case 24: session.m_envelope.request_id = "old-request"; break;
        case 25: session.m_bootstrap.reset(); break;
        case 26: session.m_bootstrap_pending = true; break;
        }
    }
    static void mutate_stream(NativeSession& session, int variant) {
        auto& serve = *session.m_serve;
        switch (variant) {
        case 0: serve.active = false; break;
        case 1: serve.bootstrap_request.snapshot_id = "old-snapshot"; break;
        case 2: serve.bootstrap_request.job_id = "old-job"; break;
        case 3: serve.bootstrap_request.envelope.session_id = "old-session"; break;
        case 4: serve.bootstrap_request.envelope.request_id = "old-request"; break;
        case 5: serve.source_mapping.grant_token = "other-grant"; break;
        case 6: ++serve.source_mapping.authorized_ns; break;
        case 7: serve.source_mapping.peer = "other-peer"; break;
        case 8: serve.source_mapping.root_path += "/other"; break;
        case 9: serve.mapping_id = "other"; break;
        case 10: serve.root_id = "other"; break;
        case 11: serve.path = "other-file"; break;
        case 12: ++serve.size; break;
        case 13: serve.digest_hex = QString(64, 'f'); break;
        case 14: serve.task_id = "other"; break;
        case 15: serve.stream = 4097; break;
        }
    }
    static bool idle_without_ready(const NativeSession& session) {
        return !session.m_bootstrap_pending && session.m_bootstrap_ready.snapshot_id.empty() &&
            !session.m_bootstrap_timer.isActive();
    }
};
}
namespace {
using namespace stsync::desktop;
namespace p = stsync::protocol;
void check_source_consistency_blocker(const QString& error) {
    STSYNC_CHECK(error.contains(QStringLiteral("外部写入影响尚未排除")));
    STSYNC_CHECK(error.contains(QStringLiteral("应用资料保存一致性也未验证")));
    STSYNC_CHECK(error.contains(QStringLiteral("停止酒馆或创建系统快照都不能单独证明全部资料已保存")));
    STSYNC_CHECK(error.contains(QStringLiteral("未创建或发布初始化副本")));
    STSYNC_CHECK(!error.contains(QStringLiteral("停写或系统快照证明")));
}
template<class T> concept UnleasedPublicStart = requires(T& source, const NativeShareMapping& mapping,
                                                        const QJsonObject& request, QString* error) {
    source.start(mapping, request, error);
};
template<class T> concept BooleanBootstrapEnable = requires(T& session) {
    session.enable_bootstrap_for_frozen_source(true);
};
static_assert(!UnleasedPublicStart<NativeBootstrapSource>);
static_assert(!BooleanBootstrapEnable<NativeSession>);

bool await(const std::function<bool()>& done) {
    QElapsedTimer clock; clock.start();
    while (!done() && clock.elapsed() < 8000) { QCoreApplication::processEvents(); QThread::msleep(1); }
    return done();
}
bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}
QByteArray read(const QString& path) {
    QFile file(path); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
class CountingSocket final : public QSslSocket {
public:
    int writes{0}; QByteArray captured; bool real_transport{false};
    void arm() { QIODevice::open(QIODevice::WriteOnly | QIODevice::Unbuffered); }
protected:
    qint64 writeData(const char* bytes, qint64 size) override {
        ++writes; captured.append(bytes, size);
        return real_transport ? QSslSocket::writeData(bytes, size) : size;
    }
};
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
class QueueTlsListener final : public QTcpServer {
public:
    QSslCertificate certificate; QSslKey key; QPointer<QSslSocket> peer;
    bool start(CountingSocket& client) {
        QFile cert_file(qEnvironmentVariable("STSYNC_QUEUE_TLS_CERT"));
        QFile key_file(qEnvironmentVariable("STSYNC_QUEUE_TLS_KEY"));
        if (!cert_file.open(QIODevice::ReadOnly) || !key_file.open(QIODevice::ReadOnly)) return false;
        certificate = QSslCertificate(cert_file.readAll(), QSsl::Pem);
        key = QSslKey(key_file.readAll(), QSsl::Rsa, QSsl::Pem);
        if (certificate.isNull() || key.isNull() || !listen(QHostAddress::LocalHost, 0)) return false;
        auto config = QSslConfiguration::defaultConfiguration();
        config.setCaCertificates({certificate}); config.setPeerVerifyMode(QSslSocket::VerifyPeer);
        config.setProtocol(QSsl::TlsV1_2OrLater);
        client.setSslConfiguration(config); client.setPeerVerifyName("localhost");
        client.real_transport = true;
        client.connectToHostEncrypted("127.0.0.1", serverPort());
        return await([&] { return client.isEncrypted() && peer && peer->isEncrypted(); });
    }
protected:
    void incomingConnection(qintptr descriptor) override {
        peer = new QSslSocket(this);
        peer->setLocalCertificate(certificate); peer->setPrivateKey(key);
        peer->setPeerVerifyMode(QSslSocket::VerifyNone);
        peer->setProtocol(QSsl::TlsV1_2OrLater);
        if (!peer->setSocketDescriptor(descriptor)) { peer->deleteLater(); peer.clear(); return; }
        peer->startServerEncryption();
    }
};
#endif
struct Fixture {
    QTemporaryDir temp;
    RunStore runs{path_from_utf8((temp.path() + "/runs").toStdString())};
    TaskController tasks;
    TavernRunner runner{runs};
    NativeShareStore shares{temp.path() + "/shares"};
    NativeShareMapping mapping;
    TavernLaunchSpec spec;
    QJsonObject request;
    Fixture() {
        QDir().mkpath(source_root() + "/data");
        STSYNC_CHECK(write(source_root() + "/server.js", "fixture-server"));
        STSYNC_CHECK(write(source_root() + "/data/profile.json", "fixture-profile"));
        spec.instance_id = "bridge-instance";
        spec.instance_directory = path_from_utf8(source_root().toStdString());
        spec.data_directory = spec.instance_directory / "data";
        spec.executable = spec.instance_directory / "never-executed";
        spec.entry_relative_path = "server.js"; spec.port = 0;
        runner.set_spec(spec, true);
        QString error; STSYNC_CHECK(shares.grant("fixture-peer", source_root(), &mapping, &error));
        request = {{"job_id", "bridge-job"}, {"source_relative", ""},
            {"mapping_id", mapping.mapping_id}, {"root_id", mapping.root_id},
            {"categories", QJsonArray{"source", "user_data", "plugins", "other"}},
            {"max_bytes", "10000"}, {"max_file_bytes", "10000"}};
    }
    QString source_root() const { return temp.path() + "/source"; }
    QString index_root() const { return temp.path() + "/staging/new-index"; }
    bool hold(ManagedSourcePause& pause) {
        return pause.begin("bridge-job", "bridge-instance", source_root()) &&
            await([&] { return !runner.busy(); }) && pause.phase() == ManagedSourcePause::Phase::ManagedStopped;
    }
    bool drained() { return await([&] { return !runner.busy() && !runner.maintenance() && !tasks.busy(); }); }
    bool source_unchanged() const {
        return read(source_root() + "/server.js") == "fixture-server" &&
            read(source_root() + "/data/profile.json") == "fixture-profile";
    }
    p::BootstrapMessage wire_request(const std::string& op, const QString& snapshot = {}) const {
        p::BootstrapMessage result; result.op = op; result.job_id = "bridge-job";
        result.mapping_id = mapping.mapping_id.toStdString(); result.root_id = mapping.root_id.toStdString();
        result.snapshot_id = snapshot.toStdString(); result.categories = {"source", "user_data", "plugins", "other"};
        result.max_bytes = result.max_file_bytes = 10000;
        result.envelope.task_id = result.job_id; result.envelope.request_id = "request"; result.envelope.session_id = "session";
        return result;
    }
};
struct PublicationFixture {
    Fixture source;
    ManagedSourcePause pause{source.runner, source.tasks};
    CountingSocket socket;
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
    QueueTlsListener listener;
#endif
    NativeSession session{socket, source.temp.path() + "/missing-fixture-identity", {}, false};
    p::BootstrapMessage prepare = source.wire_request("prepare");
    p::BootstrapMessage ready = source.wire_request("ready", "synthetic-private-snapshot");
    p::BootstrapEntry entry;
    PublicationFixture() {
        STSYNC_CHECK(source.hold(pause));
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
        STSYNC_CHECK(listener.start(socket));
        QString grant_error;
        STSYNC_CHECK(source.shares.grant(session.peer_id(), source.source_root(), &source.mapping, &grant_error));
        prepare = source.wire_request("prepare");
        ready = source.wire_request("ready", "synthetic-private-snapshot");
        socket.writes = 0; socket.captured.clear();
#else
        socket.arm();
#endif
        session.attach_bootstrap_pause(&pause);
        entry.entry_id = 0; entry.path = "server.js"; entry.category = "source";
        entry.object_id = "fixture-source"; entry.size_bytes = 14;
        entry.digest = "sha256:" + stsync::core::sha256_hex("fixture-server");
        ready.scope_digest = p::bootstrap_scope_digest(prepare);
        ready.index_digest = "sha256:" + stsync::core::sha256_hex(p::bootstrap_index_line(entry));
        ready.total_files = 1; ready.total_bytes = entry.size_bytes;
        seed();
    }
    ~PublicationFixture() {
        session.set_event_handler({});
        BootstrapSourceBridgeTestAccess::reset(session);
        if (pause.phase() == ManagedSourcePause::Phase::ManagedStopped) pause.release();
        STSYNC_CHECK(source.drained()); STSYNC_CHECK(source.source_unchanged());
    }
    void seed() {
        BootstrapSourceBridgeTestAccess::use_private_copy(session,
            std::make_unique<NativeBootstrapSource>(source.index_root()));
        BootstrapSourceBridgeTestAccess::seed(session, source.mapping, prepare, ready);
    }
    p::BootstrapMessage message(const std::string& op) const {
        auto out = ready; out.op = op;
        if (op == "page") { out.entries = {entry}; out.sequence = 0; out.more = false; }
        if (op == "file_request" || op == "file_end") { out.entry = entry; out.stream_id = 17; }
        return out;
    }
    void stream() { BootstrapSourceBridgeTestAccess::stream(session, source.mapping, message("file_request")); }
    void no_write(quint32 previous) const {
        STSYNC_CHECK(socket.writes == 0 && socket.captured.isEmpty());
        STSYNC_CHECK(BootstrapSourceBridgeTestAccess::sequence(session) == previous);
        STSYNC_CHECK(!QFileInfo::exists(source.temp.path() + "/staging"));
    }
    QString rejected(p::MessageType type, const p::JsonValue& body) {
        const auto previous = BootstrapSourceBridgeTestAccess::sequence(session);
        QString error;
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::control(session, type, body, &error));
        STSYNC_CHECK(!error.isEmpty());
        STSYNC_CHECK(error != QStringLiteral("原生控制发送状态无效"));
        no_write(previous); return error;
    }
    QString rejected(const p::BootstrapMessage& message) {
        return rejected(p::bootstrap_frame_type(message.op), p::bootstrap_to_json(message));
    }
    QString binary_rejected(quint32 stream_id = 17) {
        const auto previous = BootstrapSourceBridgeTestAccess::sequence(session);
        QString error;
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::binary(session, stream_id, &error));
        STSYNC_CHECK(!error.isEmpty());
        STSYNC_CHECK(error != QStringLiteral("原生文件块发送状态无效"));
        no_write(previous); return error;
    }
};

}

STSYNC_TEST(source_bridge_stopped_lease_cannot_start_copy_when_external_writers_are_unknown) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.hold(pause)); const auto receipt = pause.receipt();
    STSYNC_CHECK(receipt.has_value()); if (!receipt) return;
    NativeBootstrapSource source(f.index_root()); QString error;
    STSYNC_CHECK(!source.start(pause, f.mapping, f.request, &error));
    check_source_consistency_blocker(error);
    STSYNC_CHECK(!source.busy() && source.snapshot().isEmpty());
    STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
    STSYNC_CHECK(f.source_unchanged()); STSYNC_CHECK(receipt->valid());
    STSYNC_CHECK(f.runner.maintenance() && f.tasks.busy());
    STSYNC_CHECK(!f.runner.request_start());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
    STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(!source.busy());
}

STSYNC_TEST(source_bridge_scope_and_staging_mismatches_fail_before_writes) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    QString error;
    const QStringList expected_errors{QStringLiteral("作业与停止租约不匹配"), QStringLiteral("受控实例目录不匹配"),
        QStringLiteral("路径不可安全核对"), QStringLiteral("共享授权范围不匹配"), QStringLiteral("共享授权范围不匹配"),
        QStringLiteral("临时目录必须"), QStringLiteral("临时目录必须"), QStringLiteral("共享授权范围不匹配")};
    for (int variant = 0; variant != 8; ++variant) {
        auto request = f.request; auto mapping = f.mapping; auto staging = f.index_root();
        if (variant == 0) request["job_id"] = "wrong-job";
        if (variant == 1) request["source_relative"] = "data";
        if (variant == 2) request["source_relative"] = "../outside";
        if (variant == 3) request["mapping_id"] = "wrong-mapping";
        if (variant == 4) mapping.grant_token.clear();
        if (variant == 5) staging = f.source_root() + "/new-temp";
        if (variant == 6) staging = f.temp.path();
        if (variant == 7) mapping.active = false;
        NativeBootstrapSource source(staging);
        error.clear(); STSYNC_CHECK(!source.start(pause, mapping, request, &error));
        STSYNC_CHECK(error.contains(expected_errors[variant]));
        STSYNC_CHECK(!error.contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(!source.busy() && source.snapshot().isEmpty());
        STSYNC_CHECK(!QFileInfo::exists(f.source_root() + "/new-temp"));
        STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
        STSYNC_CHECK(f.source_unchanged()); STSYNC_CHECK(pause.validate());
    }
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_bridge_valid_relative_source_reaches_the_external_writer_gate) {
    Fixture f; QTemporaryDir separate_staging;
    ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    NativeShareMapping parent_mapping; QString error;
    STSYNC_CHECK(f.shares.grant("parent-fixture-peer", f.temp.path(), &parent_mapping, &error));
    auto request = f.request; request["source_relative"] = "source";
    request["mapping_id"] = parent_mapping.mapping_id; request["root_id"] = parent_mapping.root_id;
    const auto staging = separate_staging.path() + "/not-created";
    NativeBootstrapSource source(staging);
    STSYNC_CHECK(!source.start(pause, parent_mapping, request, &error));
    check_source_consistency_blocker(error);
    STSYNC_CHECK(!QFileInfo::exists(staging)); STSYNC_CHECK(f.source_unchanged());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_bridge_external_or_unresolved_data_root_is_not_silently_omitted) {
    for (bool external : {false, true}) {
        Fixture f;
        if (external) {
            QDir().mkpath(f.temp.path() + "/external-data");
            STSYNC_CHECK(write(f.temp.path() + "/external-data/profile.json", "external-profile"));
            f.spec.data_directory = path_from_utf8((f.temp.path() + "/external-data").toStdString());
        } else f.spec.data_directory.clear();
        f.runner.set_spec(f.spec, true);
        ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
        NativeBootstrapSource source(f.index_root()); QString error;
        STSYNC_CHECK(!source.start(pause, f.mapping, f.request, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("独立资料目录")));
        STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging")); STSYNC_CHECK(f.source_unchanged());
        if (external) STSYNC_CHECK(read(f.temp.path() + "/external-data/profile.json") == "external-profile");
        STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
    }
}

STSYNC_TEST(source_bridge_cancellation_release_and_new_intent_invalidate_requests) {
    for (int variant = 0; variant != 3; ++variant) {
        Fixture f; ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
        if (variant == 0) f.tasks.request_cancel(f.tasks.active_task_id());
        else if (variant == 1) STSYNC_CHECK(pause.release());
        else {
            auto intent = f.runs.load(f.spec.instance_id).intent; ++intent.intent_version;
            STSYNC_CHECK(f.runs.save_intent(f.spec.instance_id, intent));
        }
        NativeBootstrapSource source(f.index_root()); QString error;
        STSYNC_CHECK(!source.start(pause, f.mapping, f.request, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("租约已失效")));
        STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
        STSYNC_CHECK(f.drained()); STSYNC_CHECK(f.source_unchanged());
    }
}

STSYNC_TEST(source_bridge_private_copy_restart_and_forged_metadata_never_grant_publication) {
    Fixture f; QString snapshot; QString error;
    {
        NativeBootstrapSource fixture_copy(f.index_root());
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(fixture_copy, f.mapping, f.request, &error));
        STSYNC_CHECK(await([&] { return !fixture_copy.busy(); })); snapshot = fixture_copy.snapshot();
        QJsonObject page; STSYNC_CHECK(fixture_copy.page(f.mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK(page["state"] == "private_copy" && page["publishable"] == false);
    }
    const auto metadata_path = QDir(f.index_root()).filePath(snapshot + "/complete.json");
    auto metadata = QJsonDocument::fromJson(read(metadata_path)).object();
    metadata["publishable"] = true; metadata["external_writers_excluded"] = true;
    metadata["state"] = "ready"; metadata["source_freeze_proven"] = true;
    metadata["invented_publication_proof"] = "trusted";
    STSYNC_CHECK(write(metadata_path, QJsonDocument(metadata).toJson(QJsonDocument::Compact)));
    const auto before = read(metadata_path);
    NativeBootstrapSource restored(f.index_root()); QJsonObject page;
    STSYNC_CHECK(restored.page(f.mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(page["state"] == "private_copy" && page["publishable"] == false);
    STSYNC_CHECK(!page.contains("external_writers_excluded") && !page.contains("source_freeze_proven"));
    STSYNC_CHECK(!page.contains("invented_publication_proof"));
    const auto summary_path = QDir(f.index_root()).filePath(snapshot + "/summary.json");
    auto summary = QJsonDocument::fromJson(read(summary_path)).object();
    summary["live_transaction_consistency_proven"] = true; summary["publishable"] = true;
    summary["external_writers_excluded"] = true; summary["consistency"] = "forged-live-freeze";
    STSYNC_CHECK(write(summary_path, QJsonDocument(summary).toJson(QJsonDocument::Compact)));
    QJsonObject reported_summary; STSYNC_CHECK(restored.summary(f.mapping, snapshot, &reported_summary, &error));
    STSYNC_CHECK(reported_summary["live_transaction_consistency_proven"] == false && reported_summary["publishable"] == false);
    STSYNC_CHECK(!reported_summary.contains("external_writers_excluded"));
    STSYNC_CHECK(reported_summary["consistency"] == "private_copy_with_rescan_not_live_transaction_snapshot");
    QFile copied; STSYNC_CHECK(restored.open_snapshot(f.mapping, snapshot, 0, &copied, &error));
    STSYNC_CHECK(copied.readAll() == "fixture-profile"); copied.close();
    ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    auto resume = f.request; resume["op"] = "resume"; resume["snapshot_id"] = snapshot;
    STSYNC_CHECK(!restored.authorize_publication(pause, f.mapping, resume, &error));
    check_source_consistency_blocker(error);
    STSYNC_CHECK(read(metadata_path) == before); STSYNC_CHECK(f.source_unchanged());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_bridge_session_request_preparation_refuses_stopped_lease_without_enabling_capability) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    QSslSocket socket;
    // The policy gate uses the real NativeSession object without claiming TLS
    // pairing coverage. No connection or user identity is created by this test.
    NativeSession session(socket, f.temp.path() + "/missing-fixture-identity", {}, false);
    session.attach_share(&f.shares, nullptr);
    QString missing_error;
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::prepare(session, f.mapping, f.wire_request("prepare"), &missing_error));
    STSYNC_CHECK(missing_error.contains(QStringLiteral("没有绑定")));
    session.attach_bootstrap_pause(&pause);
    BootstrapSourceBridgeTestAccess::use_private_copy(session, std::make_unique<NativeBootstrapSource>(f.index_root()));
    const auto capabilities = BootstrapSourceBridgeTestAccess::capabilities(session);
    STSYNC_CHECK(capabilities.has("file.read.manifest")); STSYNC_CHECK(!capabilities.has(p::kBootstrapCapability));
    for (const auto& op : {std::string("prepare"), std::string("resume")}) {
        auto request = f.wire_request(op, op == "resume" ? "old-snapshot" : QString{}); QString error;
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::publication_allowed(session, f.mapping, request, &error));
        check_source_consistency_blocker(error);
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::prepare(session, f.mapping, request, &error));
        check_source_consistency_blocker(error);
        STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    }
    STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
    QString error;
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::publication_allowed(session, f.mapping, f.wire_request("prepare"), &error));
    STSYNC_CHECK(f.source_unchanged());
}

STSYNC_TEST(source_bridge_session_dispatch_and_poll_do_not_promote_untrusted_snapshot) {
    Fixture f; QSslSocket socket;
    NativeSession session(socket, f.temp.path() + "/missing-fixture-identity", {}, false);
    session.attach_share(&f.shares, nullptr);
    auto pause = std::make_unique<ManagedSourcePause>(f.runner, f.tasks); STSYNC_CHECK(f.hold(*pause));
    session.attach_bootstrap_pause(pause.get());
    BootstrapSourceBridgeTestAccess::use_private_copy(session, std::make_unique<NativeBootstrapSource>(f.index_root()));
    // Exercise the real control dispatcher, not a TLS peer or a trusted identity.
    // A remote capability cannot enable this local capability.
    BootstrapSourceBridgeTestAccess::receive_request(session, f.wire_request("prepare"));
    STSYNC_CHECK(session.state() == NativeSession::State::Ready);
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    BootstrapSourceBridgeTestAccess::receive_request(session, f.wire_request("resume", "persisted-snapshot"));
    STSYNC_CHECK(session.state() == NativeSession::State::Ready);
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    // A queued stale poll must discard a seeded ready value on authorization failure.
    BootstrapSourceBridgeTestAccess::poll_stale_pending(session, f.wire_request("resume", "persisted-snapshot"));
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    pause.reset(); STSYNC_CHECK(f.drained());
    QString error;
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::prepare(session, f.mapping, f.wire_request("prepare"), &error));
    STSYNC_CHECK(error.contains(QStringLiteral("没有绑定")));
    STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging")); STSYNC_CHECK(f.source_unchanged());
}


STSYNC_TEST(source_bridge_queue_controls_refuse_untrusted_source_before_encoding_or_transport) {
    PublicationFixture f;
    for (const std::string op : {"ready", "page", "file_end", "complete"}) {
        f.seed(); if (op == "file_end") f.stream();
        STSYNC_CHECK(p::validate_bootstrap(f.prepare));
        STSYNC_CHECK(p::validate_bootstrap(f.ready));
        STSYNC_CHECK(p::validate_bootstrap(f.message(op)));
        const auto error = f.rejected(f.message(op));
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
        // Unlike the offline harness, valid peer/context state reaches the real
        // source proof gate. A managed stop still grants no publication permit.
        check_source_consistency_blocker(error);
#endif
    }
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::capabilities(f.session).has(p::kBootstrapCapability));
}

STSYNC_TEST(source_bridge_queue_controls_reject_malformed_or_mislabelled_bootstrap) {
    PublicationFixture f;
    for (const std::string op : {"ready", "page", "file_end", "complete", "error"}) {
        f.seed(); if (op == "file_end") f.stream();
        f.rejected(p::MessageType::kPing, p::bootstrap_to_json(f.message(op)));
    }
    for (const auto& malformed : {p::JsonValue::null(), p::JsonValue::string("ready"), p::JsonValue::object({})}) {
        auto object = p::to_json(f.ready.envelope, p::MessageType::kTaskResult).as_object();
        object.emplace_back("bootstrap", malformed);
        f.rejected(p::MessageType::kTaskResult, p::JsonValue::object(std::move(object)));
    }
    f.stream();
    // Removing bootstrap from an active bootstrap file_end cannot downgrade it.
    f.rejected(p::MessageType::kFileEnd, p::to_json(f.ready.envelope, p::MessageType::kFileEnd));
}

STSYNC_TEST(source_bridge_queue_controls_bind_output_to_current_job_snapshot_and_envelope) {
    PublicationFixture f;
    for (const std::string op : {"ready", "page", "file_end", "complete"}) {
        for (int variant = 0; variant < 7; ++variant) {
            f.seed(); if (op == "file_end") f.stream();
            auto message = f.message(op);
            if (variant == 0) message.job_id = "other-job";
            if (variant == 1) message.mapping_id = "other-mapping";
            if (variant == 2) message.root_id = "other-root";
            if (variant == 3) message.snapshot_id = "other-snapshot";
            if (variant == 4) message.envelope.session_id = "other-session";
            if (variant == 5) message.envelope.request_id = "other-request";
            if (variant == 6) message.envelope.task_id = "other-task";
            STSYNC_CHECK(!f.rejected(message).contains(QStringLiteral("外部写入")));
        }
    }
}

STSYNC_TEST(source_bridge_queue_controls_reject_stale_prepare_ready_and_grant_context) {
    PublicationFixture f;
    for (int variant = 0; variant < 27; ++variant) {
        f.seed(); BootstrapSourceBridgeTestAccess::mutate_context(f.session, variant);
        STSYNC_CHECK(!f.rejected(f.message("ready")).contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(!f.rejected(f.message("page")).contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(!f.rejected(f.message("complete")).contains(QStringLiteral("外部写入")));
    }
}

STSYNC_TEST(source_bridge_queue_controls_bind_completion_and_file_identity) {
    PublicationFixture f;
    for (const std::string op : {"ready", "complete"}) {
        for (int variant = 0; variant < 4; ++variant) {
            auto message = f.message(op);
            if (variant == 0) message.scope_digest = "sha256:" + std::string(64, 'f');
            if (variant == 1) message.index_digest = "sha256:" + std::string(64, 'f');
            if (variant == 2) ++message.total_files;
            if (variant == 3) ++message.total_bytes;
            STSYNC_CHECK(!f.rejected(message).contains(QStringLiteral("外部写入")));
        }
    }
    for (int variant = 0; variant < 7; ++variant) {
        f.seed(); f.stream(); auto message = f.message("file_end");
        if (variant == 0) ++message.entry.entry_id;
        if (variant == 1) message.entry.path = "other.js";
        if (variant == 2) message.entry.category = "other";
        if (variant == 3) message.entry.object_id = "other";
        if (variant == 4) ++message.entry.size_bytes;
        if (variant == 5) message.entry.digest = "sha256:" + std::string(64, 'f');
        if (variant == 6) ++message.stream_id;
        STSYNC_CHECK(!f.rejected(message).contains(QStringLiteral("外部写入")));
    }
}

STSYNC_TEST(source_bridge_queue_binary_requires_current_active_owner_and_source_permission) {
    PublicationFixture f;
    f.binary_rejected();
    f.stream();
    const auto valid_stream_error = f.binary_rejected();
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
    STSYNC_CHECK(valid_stream_error.contains(QStringLiteral("外部写入")));
#endif
    f.binary_rejected(18);
    for (int variant = 0; variant < 16; ++variant) {
        f.seed(); f.stream(); BootstrapSourceBridgeTestAccess::mutate_stream(f.session, variant);
        STSYNC_CHECK(!f.binary_rejected().contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(!f.rejected(f.message("file_end")).contains(QStringLiteral("外部写入")));
    }
    f.seed(); f.stream(); BootstrapSourceBridgeTestAccess::cancel(f.session);
    f.binary_rejected();
}

STSYNC_TEST(source_bridge_queue_refuses_released_cancelled_destroyed_and_rebound_leases) {
    for (int variant = 0; variant < 4; ++variant) {
        PublicationFixture f; f.stream();
        if (variant == 0) { STSYNC_CHECK(f.pause.release()); STSYNC_CHECK(f.source.drained()); }
        if (variant == 1) { f.source.tasks.request_cancel(f.source.tasks.active_task_id()); STSYNC_CHECK(f.source.drained()); }
        if (variant == 2) f.session.attach_bootstrap_pause(nullptr);
        if (variant == 3) {
            auto replacement = std::make_unique<ManagedSourcePause>(f.source.runner, f.source.tasks);
            f.session.attach_bootstrap_pause(replacement.get()); replacement.reset();
        }
        for (const std::string op : {"ready", "page", "file_end", "complete"}) f.rejected(f.message(op));
        f.binary_rejected();
    }
}

STSYNC_TEST(source_bridge_queue_errors_cancel_and_ordinary_share_reach_existing_transport_gate) {
    PublicationFixture f;
    const auto check_transport = [&](p::MessageType type, const p::JsonValue& body) {
        QString error; const auto before = BootstrapSourceBridgeTestAccess::sequence(f.session);
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
        STSYNC_CHECK(BootstrapSourceBridgeTestAccess::control(f.session, type, body, &error));
        STSYNC_CHECK(error.isEmpty());
        STSYNC_CHECK(BootstrapSourceBridgeTestAccess::sequence(f.session) == before + 1);
        QByteArray received;
        STSYNC_CHECK(await([&] { received += f.listener.peer->readAll(); return received.size() == f.socket.captured.size(); }));
        STSYNC_CHECK(!received.isEmpty() && received == f.socket.captured);
        f.socket.writes = 0; f.socket.captured.clear();
#else
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::control(f.session, type, body, &error));
        STSYNC_CHECK(error == QStringLiteral("原生控制发送状态无效")); f.no_write(before);
#endif
    };
    p::ErrorMessage error; error.envelope = f.prepare.envelope;
    error.category = p::ErrorCategory::kAuthorizationDenied; error.detail = "fixture rejection";
    // A diagnostic binding may be incomplete when rejecting malformed input.
    check_transport(p::MessageType::kError, p::bootstrap_error_to_json(error, {}));
    check_transport(p::MessageType::kTaskCancel, p::bootstrap_to_json(f.message("cancel")));
    check_transport(p::MessageType::kManifestResponse, p::to_json(f.ready.envelope, p::MessageType::kManifestResponse));
    BootstrapSourceBridgeTestAccess::stream(f.session, f.source.mapping, f.message("file_request"), false);
    check_transport(p::MessageType::kFileEnd, p::to_json(f.ready.envelope, p::MessageType::kFileEnd));
    QString transport;
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::binary(f.session, 17, &transport));
    STSYNC_CHECK(transport.isEmpty() && f.socket.writes > 0);
    QByteArray received;
    STSYNC_CHECK(await([&] { received += f.listener.peer->readAll(); return received.size() == f.socket.captured.size(); }));
    STSYNC_CHECK(!received.isEmpty() && received == f.socket.captured);
#else
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::binary(f.session, 17, &transport));
    STSYNC_CHECK(transport == QStringLiteral("原生文件块发送状态无效"));
    f.no_write(BootstrapSourceBridgeTestAccess::sequence(f.session));
#endif
}

STSYNC_TEST(source_bridge_cancel_clears_binding_before_callback_and_preserves_reentrant_new_job) {
    PublicationFixture f; f.stream(); int callbacks = 0;
    f.session.set_event_handler([&](const QString&) {
        ++callbacks; STSYNC_CHECK(BootstrapSourceBridgeTestAccess::cleared(f.session));
        STSYNC_CHECK(!f.session.serving());
        f.seed();
    });
    BootstrapSourceBridgeTestAccess::cancel(f.session);
    STSYNC_CHECK(callbacks == 1);
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::cleared(f.session));
    f.rejected(f.message("ready"));
}

STSYNC_TEST(source_bridge_terminal_cleanup_allows_callback_to_destroy_session) {
    for (int terminal = 0; terminal < 3; ++terminal) {
    Fixture f; CountingSocket socket; socket.arm();
    auto session = std::make_unique<NativeSession>(socket, f.temp.path() + "/missing-fixture-identity", QString{}, false);
    auto request = f.wire_request("file_request", "synthetic-private-snapshot");
    request.stream_id = 17; request.entry = {0, "server.js", "source", "fixture-source",
        "sha256:" + stsync::core::sha256_hex("fixture-server"), 14};
    BootstrapSourceBridgeTestAccess::seed(*session, f.mapping, f.wire_request("prepare"), request);
    BootstrapSourceBridgeTestAccess::stream(*session, f.mapping, request);
    int callbacks = 0;
    session->set_event_handler([&](const QString&) {
        ++callbacks; STSYNC_CHECK(BootstrapSourceBridgeTestAccess::cleared(*session)); session.reset();
    });
    if (terminal == 0) BootstrapSourceBridgeTestAccess::cancel(*session);
    if (terminal == 1) BootstrapSourceBridgeTestAccess::fail(*session);
    if (terminal == 2) BootstrapSourceBridgeTestAccess::disconnected(*session);
    STSYNC_CHECK(!session && callbacks == 1 && socket.writes == 0);
    STSYNC_CHECK(f.source_unchanged());
    }
}

STSYNC_TEST(source_bridge_failure_and_pause_replacement_clear_all_source_bindings) {
    for (bool replacement : {false, true}) {
        PublicationFixture f; f.stream(); int callbacks = 0;
        f.session.set_event_handler([&](const QString&) {
            ++callbacks; STSYNC_CHECK(BootstrapSourceBridgeTestAccess::cleared(f.session));
        });
        if (replacement) f.session.attach_bootstrap_pause(nullptr);
        else BootstrapSourceBridgeTestAccess::fail(f.session);
        STSYNC_CHECK(BootstrapSourceBridgeTestAccess::cleared(f.session));
        STSYNC_CHECK(!f.session.serving());
        STSYNC_CHECK(callbacks == 1);
        f.binary_rejected(); f.rejected(f.message("ready"));
    }
}


STSYNC_TEST(source_bridge_disconnect_cleanup_clears_binding_before_observer) {
    // Directly exercise the production slot body. Linux has no DPAPI identity,
    // so this does not claim constructor-installed native pairing/signals.
    PublicationFixture f; f.stream(); int callbacks = 0;
    f.session.set_event_handler([&](const QString&) {
        ++callbacks; STSYNC_CHECK(BootstrapSourceBridgeTestAccess::cleared(f.session));
        STSYNC_CHECK(f.session.state() == NativeSession::State::Closed);
        STSYNC_CHECK(!f.session.serving());
    });
    BootstrapSourceBridgeTestAccess::disconnected(f.session);
    STSYNC_CHECK(callbacks == 1 && BootstrapSourceBridgeTestAccess::cleared(f.session));
    f.binary_rejected(); f.rejected(f.message("ready"));
}


STSYNC_TEST(source_bridge_queue_pages_reject_invalid_ranges_categories_and_budgets) {
    PublicationFixture f;
    for (int variant = 0; variant < 7; ++variant) {
        auto message = f.message("page");
        if (variant == 0) ++message.sequence;
        if (variant == 1) message.more = true;
        if (variant == 2) message.entries.push_back(f.entry);
        if (variant == 3) ++message.entries.front().entry_id;
        if (variant == 4) message.entries.front().size_bytes = f.prepare.max_file_bytes + 1;
        if (variant == 5) message.entries.front().size_bytes = f.ready.total_bytes + 1;
        if (variant == 6) message.entries.front().category = "unrecognised";
        STSYNC_CHECK(!f.rejected(message).contains(QStringLiteral("外部写入")));
    }
}

STSYNC_TEST(source_bridge_source_guard_does_not_reacquire_share_publication_lock) {
    PublicationFixture f;
    auto permit = f.source.shares.authorize(f.source.mapping.peer, nullptr);
    STSYNC_CHECK(permit != nullptr);
    const auto error = f.rejected(f.message("ready"));
#ifdef STSYNC_BOOTSTRAP_QUEUE_TLS_TESTS
    check_source_consistency_blocker(error);
#endif
    STSYNC_CHECK(f.source.shares.authorize(f.source.mapping.peer, nullptr) == nullptr);
    permit.reset();
    STSYNC_CHECK(f.source.shares.authorize(f.source.mapping.peer, nullptr) != nullptr);
}

STSYNC_TEST(source_bridge_poll_without_source_clears_pending_context) {
    PublicationFixture f;
    BootstrapSourceBridgeTestAccess::use_private_copy(f.session, {});
    BootstrapSourceBridgeTestAccess::poll_stale_pending(f.session, f.prepare);
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::cleared(f.session));
    f.rejected(f.message("ready"));
}

STSYNC_TEST(source_bridge_queue_diagnostics_cannot_smuggle_snapshot_content) {
    PublicationFixture f;
    for (const std::string op : {"ready", "page", "file_end", "complete"}) {
        f.rejected(p::MessageType::kError, p::bootstrap_to_json(f.message(op)));
    }
    p::ErrorMessage denied; denied.envelope = f.prepare.envelope;
    denied.category = p::ErrorCategory::kAuthorizationDenied; denied.detail = "fixture rejection";
    const auto error = p::bootstrap_error_to_json(denied, f.message("error"));
    const auto cancel = p::bootstrap_to_json(f.message("cancel"));
    const auto page = p::bootstrap_to_json(f.message("page"));
    const auto entries = *page.find("bootstrap")->find("entries");
    for (bool diagnostic : {false, true}) {
        for (bool nested : {false, true}) {
            auto object = (diagnostic ? error : cancel).as_object();
            if (nested) {
                for (auto& field : object) if (field.first == "bootstrap") {
                    auto binding = field.second.as_object(); binding.emplace_back("entries", entries);
                    field.second = p::JsonValue::object(std::move(binding));
                }
            } else object.emplace_back("entries", entries);
            f.rejected(diagnostic ? p::MessageType::kError : p::MessageType::kTaskCancel,
                p::JsonValue::object(std::move(object)));
        }
    }
    auto ordinary_error = p::to_json(denied).as_object();
    ordinary_error.emplace_back("entries", entries);
    f.rejected(p::MessageType::kError, p::JsonValue::object(std::move(ordinary_error)));
}
