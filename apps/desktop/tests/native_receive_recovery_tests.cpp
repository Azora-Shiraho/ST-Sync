// Real TLS bytes, production receive worker and persistent task finalization.
// The fixture seeds only an already-authorized session state: Linux does not
// implement the Windows identity store, and this is not a pairing acceptance.
#include <test_support.hpp>
#include "runtime/native_session.hpp"
#include "runtime/native_store_lock.hpp"
#include "stsync/core/sha256.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QSslConfiguration>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <functional>
#include <stdexcept>

#define REQUIRE_RECEIVE(condition) do { if (!(condition)) throw std::runtime_error("Receive recovery check failed: " #condition); } while (false)

namespace {
using namespace stsync::desktop;
bool await(const std::function<bool()>& predicate) {
    QElapsedTimer timer; timer.start();
    while (!predicate() && timer.elapsed() < 10000) {
        QCoreApplication::processEvents(); QThread::msleep(1);
    }
    return predicate();
}
QByteArray read_file(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
class TlsPeer final : public QTcpServer {
public:
    QSslCertificate certificate{read_file(qEnvironmentVariable("STSYNC_RECEIVE_TLS_CERT"))};
    QSslKey key{read_file(qEnvironmentVariable("STSYNC_RECEIVE_TLS_KEY")), QSsl::Rsa};
    QPointer<QSslSocket> peer;
    void connect_client(QSslSocket& client) {
        REQUIRE_RECEIVE(!certificate.isNull() && !key.isNull() && QSslSocket::supportsSsl());
        REQUIRE_RECEIVE(isListening() || listen(QHostAddress::LocalHost, 0));
        auto config = QSslConfiguration::defaultConfiguration();
        config.setCaCertificates({certificate});
        config.setPeerVerifyMode(QSslSocket::VerifyPeer);
        config.setProtocol(QSsl::TlsV1_2OrLater);
        client.setSslConfiguration(config); client.setPeerVerifyName("localhost");
        client.connectToHostEncrypted("127.0.0.1", serverPort());
        REQUIRE_RECEIVE(await([&] { return client.isEncrypted() && peer && peer->isEncrypted(); }));
        REQUIRE_RECEIVE(!native_device_id(client.peerCertificate()).isEmpty());
    }
    QByteArray deliver(QSslSocket& client, const QByteArray& bytes) {
        REQUIRE_RECEIVE(peer && peer->write(bytes) == bytes.size());
        QByteArray received;
        REQUIRE_RECEIVE(await([&] { received += client.readAll(); return received.size() == bytes.size(); }));
        REQUIRE_RECEIVE(received == bytes);
        return received;
    }
protected:
    void incomingConnection(qintptr descriptor) override {
        peer = new QSslSocket(this);
        peer->setLocalCertificate(certificate); peer->setPrivateKey(key);
        peer->setPeerVerifyMode(QSslSocket::VerifyNone);
        peer->setProtocol(QSsl::TlsV1_2OrLater);
        if (!peer->setSocketDescriptor(descriptor)) {
            peer->deleteLater(); peer.clear(); return;
        }
        peer->startServerEncryption();
    }
};

void deliver_chunks(TlsPeer& tls, QSslSocket& socket, NativeReceiveWorker& worker,
                    const QByteArray& bytes) {
    constexpr qsizetype chunk_limit = 64 * 1024;
    for (qsizetype offset = 0; offset < bytes.size(); offset += chunk_limit) {
        const auto chunk = bytes.mid(offset, chunk_limit);
        const auto prior_chunks = worker.snapshot().written_chunks;
        REQUIRE_RECEIVE(worker.append(tls.deliver(socket, chunk)));
        REQUIRE_RECEIVE(await([&] {
            const auto state = worker.snapshot();
            return state.phase == NativeReceiveWorker::Phase::Ready || state.drained;
        }));
        const auto state = worker.snapshot();
        if (state.drained) {
            // The size-overrun fixture fails on a final, legally-sized block.
            REQUIRE_RECEIVE(offset + chunk.size() == bytes.size());
            return;
        }
        REQUIRE_RECEIVE(state.written_chunks == prior_chunks + 1);
    }
}
}

namespace stsync::desktop {
struct NativeStoreRaceTestAccess {
    static NativeReceiveWorker& prepare(NativeSession& session, NativeTaskStore& tasks,
                                       const QString& space, const QByteArray& expected, bool requested = true) {
        session.m_state = NativeSession::State::Ready; session.m_error.clear();
        session.m_transfer_error.clear(); session.m_received_path.clear(); session.m_tasks = &tasks;
        session.m_manifest_ready = true; session.m_manifest.mapping_id = "fixture-mapping";
        session.m_root_id = "fixture-grant";
        session.m_remote_capabilities.add("file.read.manifest");
        session.m_remote_capabilities.add("file.read.content");
        session.m_receiving_entry.path = "cards/fixture.bin";
        session.m_receiving_entry.size_bytes = static_cast<std::uint64_t>(expected.size());
        session.m_receiving_entry.digest = core::sha256_hex(expected.constData(), static_cast<std::size_t>(expected.size()));
        session.m_receive_request = {space, session.peer_id(), "fixture-mapping", "fixture-grant",
                                     session.m_receiving_entry, ++session.m_receive_generation};
        session.m_receive_capability_revision = session.m_remote_capability_revision;
        session.m_receiving = true; session.m_receive_requested = requested;
        session.m_receive_cancelling = false; session.m_terminal_receipt = false;
        // No synthetic worker: this is the production serial writer. Polling is
        // explicit so the failure and receipt-lock boundary are deterministic.
        session.m_receive_worker = std::make_unique<NativeReceiveWorker>(session.m_receive_request);
        REQUIRE_RECEIVE(await([&] {
            const auto state = session.m_receive_worker->snapshot();
            return state.phase == NativeReceiveWorker::Phase::Ready || state.drained;
        }));
        session.m_receive_snapshot = session.m_receive_worker->snapshot();
        if (requested) {
            REQUIRE_RECEIVE(session.m_receive_snapshot.phase == NativeReceiveWorker::Phase::Ready);
            session.upsert_receive_record(session.m_receive_snapshot.id, "pending", 0, session.m_receive_snapshot.path);
            REQUIRE_RECEIVE(session.m_transfer_error.isEmpty());
        }
        return *session.m_receive_worker;
    }
    static void poll(NativeSession& session) { session.poll_receive(); }
    static bool drained(const NativeSession& session) { return !session.m_receive_worker && !session.m_receiving; }
};
}

namespace {
struct Fixture {
    QTemporaryDir temporary;
    QSslSocket socket;
    NativeSession session{socket, temporary.path() + "/missing-identity", {}, false};
    TlsPeer tls;
    NativeTaskStore tasks{temporary.path() + "/tasks"};
    Fixture() { tls.connect_client(socket); }
};
}

STSYNC_TEST(native_receive_worker_failure_persists_failed_before_session_close) {
    for (bool wrong_size : {false, true}) {
        Fixture fixture;
        const QByteArray expected(128 * 1024, 'r');
        auto& worker = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
                                                         fixture.temporary.path(), expected);
        const auto initial = worker.snapshot();
        const auto bytes = wrong_size ? expected + "extra" : QByteArray(expected.size(), '!');
        deliver_chunks(fixture.tls, fixture.socket, worker, bytes);
        if (!wrong_size) {
            REQUIRE_RECEIVE(worker.finish());
        }
        REQUIRE_RECEIVE(await([&] { return worker.snapshot().drained; }));
        REQUIRE_RECEIVE(worker.snapshot().phase == NativeReceiveWorker::Phase::Failed);
        const auto transferred = worker.snapshot().bytes;
        NativeStoreRaceTestAccess::poll(fixture.session);
        REQUIRE_RECEIVE(NativeStoreRaceTestAccess::drained(fixture.session));
        REQUIRE_RECEIVE(fixture.session.state() == NativeSession::State::Failed);
        REQUIRE_RECEIVE(!fixture.session.transfer_error().isEmpty());
        REQUIRE_RECEIVE(fixture.session.received_path().isEmpty());
        NativeTaskStore reopened(fixture.temporary.path() + "/tasks");
        NativeTaskRecord record;
        REQUIRE_RECEIVE(reopened.find(initial.id, &record));
        REQUIRE_RECEIVE(record.state == "failed");
        REQUIRE_RECEIVE(record.transferred_bytes == transferred);
        REQUIRE_RECEIVE(!QFile::exists(initial.path));
        fixture.tls.connect_client(fixture.socket);
        auto& retry = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
                                                        fixture.temporary.path(), expected);
        REQUIRE_RECEIVE(retry.snapshot().id == initial.id && retry.snapshot().bytes == 0);
        deliver_chunks(fixture.tls, fixture.socket, retry, expected);
        REQUIRE_RECEIVE(retry.finish());
        REQUIRE_RECEIVE(await([&] { return retry.snapshot().drained; }));
        NativeStoreRaceTestAccess::poll(fixture.session);
        REQUIRE_RECEIVE(reopened.find(initial.id, &record) && record.state == "verified");
        REQUIRE_RECEIVE(record.transferred_bytes == static_cast<quint64>(expected.size()));
        REQUIRE_RECEIVE(fixture.session.received_path() == initial.path);
        REQUIRE_RECEIVE(read_file(initial.path) == expected);
    }
}

STSYNC_TEST(native_receive_failure_receipt_lock_reports_storage_error_without_false_terminal) {
    Fixture fixture; const QByteArray expected(64 * 1024, 'l');
    auto& worker = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
                                                     fixture.temporary.path(), expected);
    const auto initial = worker.snapshot();
    deliver_chunks(fixture.tls, fixture.socket, worker, QByteArray(expected.size(), '!'));
    REQUIRE_RECEIVE(worker.finish());
    REQUIRE_RECEIVE(await([&] { return worker.snapshot().drained; }));
    QString error;
    auto lock = lock_native_store(fixture.tasks.record_path(), &error);
    REQUIRE_RECEIVE(lock != nullptr);
    const auto before = read_file(fixture.tasks.record_path());
    NativeStoreRaceTestAccess::poll(fixture.session);
    REQUIRE_RECEIVE(NativeStoreRaceTestAccess::drained(fixture.session));
    REQUIRE_RECEIVE(read_file(fixture.tasks.record_path()) == before);
    REQUIRE_RECEIVE(fixture.session.transfer_error().contains(QStringLiteral("原生记录")));
    REQUIRE_RECEIVE(fixture.session.received_path().isEmpty());
    lock.reset();
    NativeTaskRecord record;
    REQUIRE_RECEIVE(fixture.tasks.find(initial.id, &record) && record.state == "pending");
}

STSYNC_TEST(native_receive_verified_and_cancelled_records_remain_distinct) {
    for (bool cancel : {false, true}) {
        Fixture fixture; const QByteArray expected(128 * 1024, 'v');
        auto& worker = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
                                                         fixture.temporary.path(), expected);
        const auto initial = worker.snapshot();
        deliver_chunks(fixture.tls, fixture.socket, worker, cancel ? expected.left(64 * 1024) : expected);
        if (cancel) worker.cancel(); else REQUIRE_RECEIVE(worker.finish());
        REQUIRE_RECEIVE(await([&] { return worker.snapshot().drained; }));
        NativeStoreRaceTestAccess::poll(fixture.session);
        REQUIRE_RECEIVE(NativeStoreRaceTestAccess::drained(fixture.session));
        NativeTaskStore reopened(fixture.temporary.path() + "/tasks");
        NativeTaskRecord record;
        REQUIRE_RECEIVE(reopened.find(initial.id, &record));
        REQUIRE_RECEIVE(record.state == (cancel ? "interrupted" : "verified"));
        REQUIRE_RECEIVE(record.transferred_bytes == static_cast<quint64>(cancel ? 64 * 1024 : expected.size()));
        if (cancel) {
            REQUIRE_RECEIVE(fixture.session.received_path().isEmpty() && !QFile::exists(initial.path));
        } else {
            REQUIRE_RECEIVE(fixture.session.received_path() == initial.path);
            REQUIRE_RECEIVE(read_file(initial.path) == expected);
        }
    }
}

STSYNC_TEST(native_receive_prepare_failure_does_not_create_remote_task) {
    Fixture fixture;
    auto& worker = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
        fixture.temporary.path() + "/missing", "fixture", false);
    REQUIRE_RECEIVE(await([&] { return worker.snapshot().drained; }));
    REQUIRE_RECEIVE(worker.snapshot().phase == NativeReceiveWorker::Phase::Failed);
    NativeStoreRaceTestAccess::poll(fixture.session);
    REQUIRE_RECEIVE(NativeStoreRaceTestAccess::drained(fixture.session));
    REQUIRE_RECEIVE(fixture.session.state() == NativeSession::State::Ready);
    NativeTaskStore reopened(fixture.temporary.path() + "/tasks");
    REQUIRE_RECEIVE(reopened.size() == 0);
    REQUIRE_RECEIVE(!QFile::exists(reopened.record_path()));
}

STSYNC_TEST(native_receive_recheck_failure_preserves_previous_verified_record_and_bytes) {
    Fixture fixture; const QByteArray expected(64 * 1024, 'p');
    auto& worker = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
        fixture.temporary.path(), expected);
    const auto initial = worker.snapshot();
    deliver_chunks(fixture.tls, fixture.socket, worker, expected);
    REQUIRE_RECEIVE(worker.finish());
    REQUIRE_RECEIVE(await([&] { return worker.snapshot().drained; }));
    NativeStoreRaceTestAccess::poll(fixture.session);
    const auto receipt_before = read_file(fixture.tasks.record_path());
    QLockFile competing(QFileInfo(initial.path).absolutePath() + "/task.lock");
    competing.setStaleLockTime(0);
    REQUIRE_RECEIVE(competing.tryLock(0));
    auto& retry = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
        fixture.temporary.path(), expected, false);
    REQUIRE_RECEIVE(await([&] { return retry.snapshot().drained; }));
    REQUIRE_RECEIVE(retry.snapshot().phase == NativeReceiveWorker::Phase::Failed);
    NativeStoreRaceTestAccess::poll(fixture.session);
    REQUIRE_RECEIVE(NativeStoreRaceTestAccess::drained(fixture.session));
    REQUIRE_RECEIVE(fixture.session.state() == NativeSession::State::Ready);
    REQUIRE_RECEIVE(fixture.session.received_path().isEmpty());
    REQUIRE_RECEIVE(!fixture.session.transfer_error().isEmpty());
    NativeTaskStore reopened(fixture.temporary.path() + "/tasks");
    NativeTaskRecord record;
    REQUIRE_RECEIVE(reopened.find(initial.id, &record) && record.state == "verified");
    REQUIRE_RECEIVE(read_file(fixture.tasks.record_path()) == receipt_before);
    REQUIRE_RECEIVE(read_file(initial.path) == expected);
}

STSYNC_TEST(native_receive_content_commit_without_receipt_recovers_from_verified_bytes) {
    Fixture fixture; const QByteArray expected(64 * 1024, 'c');
    auto& worker = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
        fixture.temporary.path(), expected);
    const auto initial = worker.snapshot();
    const QString receipt_path = QFileInfo(initial.path).absolutePath() + "/task.json";
    const auto original_receipt = read_file(receipt_path);
    REQUIRE_RECEIVE(!original_receipt.isEmpty() && QFile::remove(receipt_path));
    REQUIRE_RECEIVE(QDir().mkdir(receipt_path));
    deliver_chunks(fixture.tls, fixture.socket, worker, expected);
    REQUIRE_RECEIVE(worker.finish());
    REQUIRE_RECEIVE(await([&] { return worker.snapshot().drained; }));
    REQUIRE_RECEIVE(worker.snapshot().phase == NativeReceiveWorker::Phase::Failed);
    REQUIRE_RECEIVE(read_file(initial.path) == expected);
    NativeStoreRaceTestAccess::poll(fixture.session);
    NativeTaskStore reopened(fixture.temporary.path() + "/tasks");
    NativeTaskRecord record;
    REQUIRE_RECEIVE(reopened.find(initial.id, &record) && record.state == "failed");
    REQUIRE_RECEIVE(fixture.session.received_path().isEmpty());
    REQUIRE_RECEIVE(QDir().rmdir(receipt_path));
    fixture.tls.connect_client(fixture.socket);
    auto& retry = NativeStoreRaceTestAccess::prepare(fixture.session, fixture.tasks,
        fixture.temporary.path(), expected, false);
    REQUIRE_RECEIVE(await([&] { return retry.snapshot().drained; }));
    REQUIRE_RECEIVE(retry.snapshot().phase == NativeReceiveWorker::Phase::Complete);
    REQUIRE_RECEIVE(retry.snapshot().checked_bytes == static_cast<quint64>(expected.size()));
    NativeStoreRaceTestAccess::poll(fixture.session);
    REQUIRE_RECEIVE(reopened.find(initial.id, &record) && record.state == "verified");
    REQUIRE_RECEIVE(fixture.session.received_path() == initial.path);
    REQUIRE_RECEIVE(read_file(initial.path) == expected);
}
