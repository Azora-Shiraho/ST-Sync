// Isolated store transactions and authorization lease regressions. All content
// and child processes belong to a QTemporaryDir; no network or user identity.
#include <test_support.hpp>
#include "runtime/native_share.hpp"
#include "runtime/native_store_lock.hpp"
#include "runtime/native_session.hpp"
#include "runtime/native_task_store.hpp"
#include "runtime/verification_policy.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <atomic>
#include <cstdio>
#include <future>
#include <iostream>
#include <thread>

namespace stsync::desktop {
struct NativeStoreRaceTestAccess {
    static bool prepare_serve(NativeSession& session, NativeTaskStore& tasks,
                              const QString& file, const QString& task) {
        session.m_state = NativeSession::State::Ready;
        session.m_tasks = &tasks;
        auto serve = std::make_unique<NativeSession::ServeFile>();
        serve->task_id = task;
        serve->source_mapping.peer = QStringLiteral("fixture-peer");
        serve->mapping_id = QStringLiteral("fixture-map");
        serve->root_id = QStringLiteral("fixture-root");
        serve->path = QStringLiteral("fixture.txt");
        serve->digest_hex = QString(64, QLatin1Char('a'));
        serve->file.setFileName(file);
        if (!serve->file.open(QIODevice::ReadOnly)) return false;
        serve->size = static_cast<quint64>(serve->file.size());
        serve->sent = serve->size;
        serve->awaiting_result = true;
        session.m_serve = std::move(serve);
        return session.save_serve_record(QStringLiteral("pending"));
    }
    static void finish(NativeSession& session, const QString& state) {
        session.finish_serve(state, QStringLiteral("fixture terminal result"));
    }
    static bool cleared(const NativeSession& session) {
        return !session.m_serve && !session.m_reply_timer.isActive();
    }
    static bool queue_bytes(NativeSession& session, const QByteArray& bytes, QString* error) {
        return session.queue_bytes(bytes, error);
    }
    static bool confirmation_inert(NativeSession& session, NativeSession::State state) {
        session.m_state = state;
        session.m_local_confirmed = session.m_remote_confirmed = true;
        session.complete_pairing();
        return session.m_state == state && !session.m_authorization_timer.isActive();
    }
    static bool fail_without_disconnect_signal(NativeSession& session, const QString& error) {
        session.m_state = NativeSession::State::Ready;
        session.m_bootstrap_pending = true;
        session.m_bootstrap_timer.start(100);
        session.m_authorization_timer.start(100);
        session.m_reply_timer.start(100);
        session.fail(error);
        return session.m_state == NativeSession::State::Failed && !session.m_bootstrap_pending &&
            !session.m_bootstrap_timer.isActive() && !session.m_authorization_timer.isActive() &&
            !session.m_reply_timer.isActive();
    }
};
}

namespace {
using namespace stsync::desktop;
NativeTaskRecord receipt(const QString& id, const QString& state = QStringLiteral("pending"), quint64 time = 1) {
    NativeTaskRecord record;
    record.task_id = id; record.peer = "fixture-peer"; record.direction = "receive";
    record.state = state; record.updated_utc = time;
    return record;
}
bool put(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}
QByteArray get(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
void launch(QProcess& process, const QStringList& args) {
    process.start(QCoreApplication::applicationFilePath(), args);
    STSYNC_CHECK(process.waitForStarted(10000));
    STSYNC_CHECK(process.waitForReadyRead(10000));
    STSYNC_CHECK(process.readAllStandardOutput().contains("ready"));
}
void finish(QProcess& process) {
    STSYNC_CHECK(process.waitForFinished(20000));
    if (process.exitCode() != 0) std::cerr << process.readAllStandardError().toStdString();
    STSYNC_CHECK(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0);
}
}

STSYNC_TEST(native_task_display_snapshot_is_consistent_bounded_and_not_execution_authority) {
    QTemporaryDir temp; QString error;
    NativeTaskStore store(temp.path());
    STSYNC_CHECK(store.upsert(receipt("first", "verified", 1), &error));
    auto served = receipt("served", "verified", 3); served.direction = "serve"; served.peer = "other-peer";
    STSYNC_CHECK(store.upsert(served, &error));
    const auto initial = store.display_snapshot("fixture-peer", "other-peer");
    STSYNC_CHECK(initial.available && initial.error.isEmpty() && initial.total_records == 2);
    STSYNC_CHECK(initial.received.size() == 1 && initial.served.size() == 1);
    STSYNC_CHECK(initial.served.first().peer == "other-peer");
    // Retaining presentation data must never change the next real query/find.
    STSYNC_CHECK(store.upsert(receipt("first", "failed", 4), &error));
    NativeTaskRecord current;
    STSYNC_CHECK(store.find("first", &current) && current.state == "failed");
    STSYNC_CHECK(initial.received.first().state == "verified");
    {
        auto lock = lock_native_store(store.record_path(), &error); STSYNC_CHECK(lock);
        const auto blocked = store.display_snapshot("fixture-peer", "other-peer");
        STSYNC_CHECK(!blocked.available && !blocked.error.isEmpty());
        STSYNC_CHECK(blocked.total_records == 0 && blocked.received.isEmpty() && blocked.served.isEmpty());
    }
    STSYNC_CHECK(put(store.record_path(), "{broken"));
    const auto corrupt = store.display_snapshot("fixture-peer", "other-peer");
    STSYNC_CHECK(!corrupt.available && !corrupt.error.isEmpty() && corrupt.received.isEmpty());
    STSYNC_CHECK(!store.find("first", &current));
    STSYNC_CHECK(store.query("fixture-peer", {}, {}, 64, &error).isEmpty() && !error.isEmpty());

    QTemporaryDir larger;
    NativeTaskStore many(larger.path());
    for (int i = 0; i < 270; ++i)
        STSYNC_CHECK(many.upsert(receipt(QString::number(i), i % 2 ? "pending" : "verified", i), &error));
    const auto bounded = many.display_snapshot("fixture-peer", "fixture-peer");
    const auto queried = many.query("fixture-peer", {}, "receive", 256);
    STSYNC_CHECK(bounded.available && bounded.total_records == 270 && bounded.received.size() == 256);
    for (int i = 0; i < queried.size(); ++i)
        STSYNC_CHECK(bounded.received[i].task_id == queried[i].task_id);
    const auto no_peer = many.display_snapshot({}, {});
    STSYNC_CHECK(no_peer.available && no_peer.total_records == 270 && no_peer.received.isEmpty());
}

STSYNC_TEST(native_stores_merge_stale_objects_without_regressing_unrelated_receipts) {
    QTemporaryDir temp;
    NativeTaskStore first(temp.path()), second(temp.path()); QString error;
    STSYNC_CHECK(first.load(&error) && second.load(&error));
    STSYNC_CHECK(first.upsert(receipt("a"), &error));
    STSYNC_CHECK(second.upsert(receipt("a", "verified", 2), &error));
    STSYNC_CHECK(first.upsert(receipt("b"), &error));
    NativeTaskRecord found;
    STSYNC_CHECK(first.find("a", &found) && found.state == "verified");
    STSYNC_CHECK(second.find("b", &found));
    STSYNC_CHECK(first.size() == 2 && second.query("fixture-peer", {}, {}, 64).size() == 2);
}

STSYNC_TEST(native_share_revoke_is_fresh_and_unrelated_writes_never_restore_it) {
    QTemporaryDir temp; QString error;
    NativeShareStore first(temp.path() + "/stores"), second(temp.path() + "/stores");
    NativeShareMapping old, current;
    STSYNC_CHECK(first.grant("peer-a", temp.path(), &old, &error));
    STSYNC_CHECK(second.load(&error));
    STSYNC_CHECK(first.revoke("peer-a", &error));
    STSYNC_CHECK(!second.mapping("peer-a", &current) && !current.active);
    STSYNC_CHECK(!second.authorize("peer-a", &error));
    STSYNC_CHECK(second.grant("peer-b", temp.path(), nullptr, &error));
    STSYNC_CHECK(!first.mapping("peer-a", &current));
    STSYNC_CHECK(first.mapping("peer-b", &current));
    STSYNC_CHECK(second.grant("peer-a", temp.path(), &current, &error));
    STSYNC_CHECK(old.mapping_id == current.mapping_id && old.root_id == current.root_id);
    STSYNC_CHECK(old.grant_token != current.grant_token && !same_native_share_grant(old, current));
    STSYNC_CHECK(first.mapping("peer-a", &current));
    STSYNC_CHECK(!same_native_share_grant(old, current));
}

STSYNC_TEST(native_stores_same_object_threads_and_distinct_processes_merge) {
    QTemporaryDir temp; QString error;
    NativeTaskStore store(temp.path());
    std::atomic<int> failures{0};
    auto write = [&](const QString& prefix) {
        for (int i = 0; i < 12; ++i) {
            QString detail;
            if (!store.upsert(receipt(prefix + QString::number(i)), &detail)) ++failures;
        }
    };
    std::thread a(write, "thread-a-"), b(write, "thread-b-"); a.join(); b.join();
    STSYNC_CHECK(failures.load() == 0 && store.size() == 24);
    QProcess first, second;
    launch(first, {"--store-child", "write", temp.path(), "process-a-"});
    launch(second, {"--store-child", "write", temp.path(), "process-b-"});
    STSYNC_CHECK(first.write("go\n") == 3 && second.write("go\n") == 3);
    first.closeWriteChannel(); second.closeWriteChannel();
    finish(first); finish(second);
    STSYNC_CHECK(store.size() == 48);
    NativeShareStore shares(temp.path() + "/shares"); NativeShareMapping mapping;
    STSYNC_CHECK(shares.mapping("process-a-", &mapping));
    STSYNC_CHECK(shares.mapping("process-b-", &mapping));
}

STSYNC_TEST(native_share_publication_lease_serializes_revoke_until_local_boundary) {
    QTemporaryDir temp; QString error;
    NativeShareStore publisher(temp.path() + "/shares"), editor(temp.path() + "/shares");
    NativeShareMapping expected;
    STSYNC_CHECK(publisher.grant("peer", temp.path(), &expected, &error));
    auto publication = publisher.authorize("peer", &error);
    STSYNC_CHECK(publication && same_native_share_grant(publication->mapping(), expected));
    std::promise<void> started;
    auto revoked = std::async(std::launch::async, [&] {
        QString detail; started.set_value(); return editor.revoke("peer", &detail);
    });
    started.get_future().wait();
    STSYNC_CHECK(revoked.wait_for(std::chrono::milliseconds(50)) == std::future_status::timeout);
    // This is the pre-revoke local queue boundary, not a promise to retract data
    // already in the TLS/OS/network/remote buffer. Revoke completes after release.
    publication.reset();
    STSYNC_CHECK(revoked.get());
    STSYNC_CHECK(!publisher.authorize("peer", &error));
    STSYNC_CHECK(!publisher.mapping("peer", &expected));
}

STSYNC_TEST(native_share_authorization_waits_for_short_read_contention) {
    QTemporaryDir temp; QString error;
    NativeShareStore first(temp.path()+"/shares"), second(temp.path()+"/shares");
    NativeShareMapping expected;
    STSYNC_CHECK(first.grant("peer",temp.path(),&expected,&error));
    auto held=first.authorize("peer",&error);
    STSYNC_CHECK(held);
    std::promise<void> started;
    auto read=std::async(std::launch::async,[&] {
        started.set_value();
        auto permit=second.authorize("peer",nullptr);
        return permit && same_native_share_grant(permit->mapping(),expected);
    });
    started.get_future().wait();
    STSYNC_CHECK(read.wait_for(std::chrono::milliseconds(50))==std::future_status::timeout);
    held.reset();
    STSYNC_CHECK(read.get());
    STSYNC_CHECK(second.revoke("peer",&error));
    STSYNC_CHECK(!first.authorize("peer",&error));
}

STSYNC_TEST(native_share_cross_process_revoke_invalidates_existing_authorization_source) {
    QTemporaryDir temp; QString error;
    NativeShareStore live(temp.path() + "/shares"); NativeShareMapping mapping;
    STSYNC_CHECK(live.grant("peer", temp.path(), &mapping, &error));
    QProcess editor;
    launch(editor, {"--store-child", "revoke", temp.path(), "peer"});
    auto publication = live.authorize("peer", &error); STSYNC_CHECK(publication != nullptr);
    STSYNC_CHECK(editor.write("go\n") == 3); editor.closeWriteChannel();
    STSYNC_CHECK(!editor.waitForFinished(50));
    publication.reset(); finish(editor);
    STSYNC_CHECK(!live.authorize("peer", &error));
    STSYNC_CHECK(live.grant("other-peer", temp.path(), nullptr, &error));
    STSYNC_CHECK(!live.mapping("peer", &mapping));
}

STSYNC_TEST(native_stores_lock_failure_and_corruption_never_use_cached_success) {
    QTemporaryDir temp; QString error;
    NativeTaskStore tasks(temp.path()); NativeShareStore shares(temp.path()); NativeShareMapping mapping;
    STSYNC_CHECK(tasks.upsert(receipt("existing"), &error));
    STSYNC_CHECK(shares.grant("peer", temp.path(), &mapping, &error));
    {
        auto lock = lock_native_store(shares.record_path(), &error);
        STSYNC_CHECK(lock != nullptr);
        STSYNC_CHECK(!shares.mapping("peer", &mapping) && !mapping.active);
        STSYNC_CHECK(!shares.any_active() && !shares.authorize("peer", &error));
    }
    error = "previous-error";
    STSYNC_CHECK(tasks.query("unknown-peer", {}, {}, 64, &error).isEmpty() && error.isEmpty());
    {
        const auto original = get(tasks.record_path());
        auto lock = lock_native_store(tasks.record_path(), &error);
        STSYNC_CHECK(lock != nullptr);
        STSYNC_CHECK(tasks.query("fixture-peer", {}, {}, 64, &error).isEmpty() && !error.isEmpty());
        STSYNC_CHECK(!tasks.upsert(receipt("locked-write"), &error));
        STSYNC_CHECK(get(tasks.record_path()) == original);
    }
    STSYNC_CHECK(put(tasks.record_path(), "{broken"));
    STSYNC_CHECK(!tasks.upsert(receipt("new"), &error));
    STSYNC_CHECK(!tasks.usable() && tasks.size() == 0 && tasks.query("fixture-peer", {}, {}, 64).isEmpty());
    STSYNC_CHECK(get(tasks.record_path()) == "{broken");
    STSYNC_CHECK(tasks.query("fixture-peer", {}, {}, 64, &error).isEmpty() && !error.isEmpty());
    const auto saved = get(shares.record_path());
    auto root = QJsonDocument::fromJson(saved).object(); auto array = root["shares"].toArray();
    array.push_back(array[0]); root["shares"] = array;
    const auto duplicate = QJsonDocument(root).toJson();
    STSYNC_CHECK(put(shares.record_path(), duplicate));
    STSYNC_CHECK(!shares.mapping("peer", &mapping) && !shares.any_active());
    STSYNC_CHECK(!shares.grant("other-peer", temp.path(), nullptr, &error));
    STSYNC_CHECK(!shares.revoke("peer", &error) && get(shares.record_path()) == duplicate);
}

STSYNC_TEST(native_share_crashed_lock_owner_is_recoverable_without_age_based_unlock) {
    QTemporaryDir temp; QString error;
    NativeShareStore shares(temp.path() + "/shares"); NativeShareMapping mapping;
    STSYNC_CHECK(shares.grant("peer", temp.path(), &mapping, &error));
    QProcess holder;
    launch(holder, {"--store-child", "hold", temp.path(), "peer"});
    STSYNC_CHECK(!shares.authorize("peer", &error));
    holder.kill(); STSYNC_CHECK(holder.waitForFinished(10000));
    STSYNC_CHECK(holder.exitStatus() == QProcess::CrashExit);
    // QLockFile's dead-owner detection still applies when stale timeout is zero.
    auto recovered = shares.authorize("peer", &error);
    STSYNC_CHECK(recovered && same_native_share_grant(recovered->mapping(), mapping));
}

STSYNC_TEST(native_session_queue_failure_does_not_call_observers_under_publication_lock) {
    class FailingSocket final : public QSslSocket {
    public:
        bool attempted{false};
        void arm() {
            QIODevice::open(QIODevice::WriteOnly | QIODevice::Unbuffered);
            setSocketState(QAbstractSocket::ConnectedState);
        }
    protected:
        qint64 writeData(const char*, qint64) override {
            attempted = true;
            setSocketState(QAbstractSocket::UnconnectedState);
            emit errorOccurred(QAbstractSocket::NetworkError);
            emit disconnected();
            return -1;
        }
    };
    QTemporaryDir temp; QString error;
    NativeShareStore publisher(temp.path() + "/shares"), editor(temp.path() + "/shares");
    STSYNC_CHECK(publisher.grant("peer", temp.path(), nullptr, &error));
    FailingSocket socket;
    NativeSession session(socket, temp.path() + "/nonexistent-identity", {}, false);
    socket.arm();
    int callbacks = 0;
    QObject::connect(&socket, &QSslSocket::errorOccurred, [&] { ++callbacks; });
    QObject::connect(&socket, &QSslSocket::disconnected, [&] { ++callbacks; });
    auto publication = publisher.authorize("peer", &error);
    STSYNC_CHECK(publication != nullptr);
    STSYNC_CHECK(!NativeStoreRaceTestAccess::queue_bytes(session, "fixture-frame", &error));
    STSYNC_CHECK(socket.attempted && callbacks == 0 && !error.isEmpty());
    STSYNC_CHECK(socket.state() == QAbstractSocket::UnconnectedState);
    publication.reset();
    // A real write can disconnect while its signal is blocked. Cleanup must not
    // depend on abort() emitting disconnected a second time.
    STSYNC_CHECK(NativeStoreRaceTestAccess::fail_without_disconnect_signal(session, error));
    // The caller may now report the failure; a callback can revoke immediately.
    STSYNC_CHECK(editor.revoke("peer", &error));
    STSYNC_CHECK(!publisher.authorize("peer", &error));
}

STSYNC_TEST(native_session_out_of_phase_confirmation_cannot_change_session_state) {
    QTemporaryDir temp;
    QSslSocket socket;
    NativeSession session(socket, temp.path() + "/no-identity", {}, false);
    for (const auto state : {NativeSession::State::Connecting, NativeSession::State::Ready,
                            NativeSession::State::Closed, NativeSession::State::Failed})
        STSYNC_CHECK(NativeStoreRaceTestAccess::confirmation_inert(session, state));
    STSYNC_CHECK(!QFile::exists(temp.path() + "/no-identity"));
}

STSYNC_TEST(native_session_terminal_receipt_save_is_required_before_reporting_complete) {
    QTemporaryDir temp; QString error;
    STSYNC_CHECK(put(temp.path() + "/fixture.txt", "synthetic bytes"));
    NativeTaskStore tasks(temp.path() + "/tasks");
    for (const QString& state : {QStringLiteral("verified"), QStringLiteral("failed"), QStringLiteral("interrupted")}) {
        QSslSocket socket;
        NativeSession session(socket, temp.path() + "/no-identity", {}, false);
        STSYNC_CHECK(NativeStoreRaceTestAccess::prepare_serve(session, tasks, temp.path() + "/fixture.txt", state));
        QStringList events;
        session.set_event_handler([&](const QString& event) {
            STSYNC_CHECK(NativeStoreRaceTestAccess::cleared(session));
            events.push_back(event);
        });
        const auto before = get(tasks.record_path());
        auto competing_writer = lock_native_store(tasks.record_path(), &error);
        STSYNC_CHECK(competing_writer != nullptr);
        NativeStoreRaceTestAccess::finish(session, state);
        STSYNC_CHECK(events.size() == 1 && events[0].startsWith(QStringLiteral("文件未完成")));
        STSYNC_CHECK(!events[0].contains(QStringLiteral("文件完成")));
        STSYNC_CHECK(events[0].contains(QStringLiteral("终态回执未保存")) && !session.transfer_error().isEmpty());
        STSYNC_CHECK(get(tasks.record_path()) == before);
        competing_writer.reset();
        NativeTaskRecord record;
        STSYNC_CHECK(tasks.find(state, &record) && record.state == QStringLiteral("pending"));
    }
    // A separate successful finalization really persists the terminal state
    // before the success event, despite this fixture having no TLS certificate.
    QSslSocket socket;
    NativeSession session(socket, temp.path() + "/no-identity", {}, false);
    STSYNC_CHECK(NativeStoreRaceTestAccess::prepare_serve(session, tasks, temp.path() + "/fixture.txt", "success"));
    bool completed = false;
    session.set_event_handler([&](const QString& event) {
        NativeTaskRecord persisted;
        STSYNC_CHECK(NativeStoreRaceTestAccess::cleared(session));
        STSYNC_CHECK(tasks.find("success", &persisted) && persisted.state == QStringLiteral("verified"));
        completed = event.startsWith(QStringLiteral("文件完成"));
    });
    NativeStoreRaceTestAccess::finish(session, QStringLiteral("verified"));
    STSYNC_CHECK(completed && session.transfer_error().isEmpty());
}

STSYNC_TEST(native_session_terminal_corrupt_store_never_reports_complete) {
    QTemporaryDir temp;
    STSYNC_CHECK(put(temp.path() + "/fixture.txt", "synthetic bytes"));
    NativeTaskStore tasks(temp.path() + "/tasks");
    QSslSocket socket;
    NativeSession session(socket, temp.path() + "/no-identity", {}, false);
    STSYNC_CHECK(NativeStoreRaceTestAccess::prepare_serve(session, tasks, temp.path() + "/fixture.txt", "corrupt"));
    STSYNC_CHECK(put(tasks.record_path(), "{broken"));
    QStringList events;
    session.set_event_handler([&](const QString& event) { events.push_back(event); });
    NativeStoreRaceTestAccess::finish(session, QStringLiteral("verified"));
    STSYNC_CHECK(events.size() == 1 && events[0].startsWith(QStringLiteral("文件未完成")));
    STSYNC_CHECK(events[0].contains(QStringLiteral("终态回执未保存")));
    STSYNC_CHECK(NativeStoreRaceTestAccess::cleared(session));
    STSYNC_CHECK(get(tasks.record_path()) == "{broken");
}

STSYNC_TEST(native_session_terminal_save_failure_callback_can_destroy_session) {
    QTemporaryDir temp; QString error;
    STSYNC_CHECK(put(temp.path() + "/fixture.txt", "synthetic bytes"));
    NativeTaskStore tasks(temp.path() + "/tasks");
    QSslSocket socket;
    auto* session = new NativeSession(socket, temp.path() + "/no-identity", {}, false);
    QPointer<NativeSession> guard(session);
    STSYNC_CHECK(NativeStoreRaceTestAccess::prepare_serve(*session, tasks, temp.path() + "/fixture.txt", "delete"));
    auto competing_writer = lock_native_store(tasks.record_path(), &error);
    STSYNC_CHECK(competing_writer != nullptr);
    bool reported = false;
    session->set_event_handler([&](const QString& event) {
        reported = event.startsWith(QStringLiteral("文件未完成")) &&
                   event.contains(QStringLiteral("终态回执未保存"));
        STSYNC_CHECK(NativeStoreRaceTestAccess::cleared(*session));
        delete session;
    });
    NativeStoreRaceTestAccess::finish(*session, QStringLiteral("verified"));
    STSYNC_CHECK(reported && guard.isNull());
    competing_writer.reset();
    NativeTaskRecord record;
    STSYNC_CHECK(tasks.find("delete", &record) && record.state == QStringLiteral("pending"));
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    verification::enable_offline();
    if (app.arguments().value(1) == "--store-child") {
        const auto args = app.arguments();
        const QString operation = args.value(2), root = args.value(3), peer = args.value(4);
        NativeTaskStore tasks(root); NativeShareStore shares(root + "/shares"); QString error;
        if (!tasks.load(&error) || !shares.load(&error)) return 2;
        std::unique_ptr<NativeShareAuthorization> publication;
        if (operation == "hold") {
            publication = shares.authorize(peer, &error);
            if (!publication) return 3;
        }
        std::cout << "ready\n" << std::flush;
        std::string command; std::getline(std::cin, command);
        if (operation == "revoke") return shares.revoke(peer, &error) ? 0 : 4;
        if (operation == "write") {
            for (int i = 0; i < 12; ++i)
                if (!tasks.upsert(receipt(peer + QString::number(i)), &error)) return 5;
            return shares.grant(peer, root, nullptr, &error) ? 0 : 6;
        }
        return 0;
    }
    return stsync::test::run_all(argc, argv);
}
