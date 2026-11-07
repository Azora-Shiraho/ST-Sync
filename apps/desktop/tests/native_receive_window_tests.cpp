#include "pages/native_connection_dialog.hpp"
#include "runtime/native_receive.hpp"
#include "runtime/verification_policy.hpp"
#include "stsync/core/sha256.hpp"
#include <QApplication>
#include <QDateTime>
#include <QAbstractButton>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QLockFile>
#include <QListWidget>
#include <QLabel>
#include <QThreadPool>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include "runtime/native_store_lock.hpp"
#include "native_receive_hash_gate.hpp"
#include <QPointer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <iostream>
#include <stdexcept>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Receive test failed: " #condition); } while (false)
using namespace stsync::desktop;
namespace p = stsync::protocol;

static void pump_until(const std::function<bool()>& predicate) {
    QElapsedTimer elapsed; elapsed.start();
    while (!predicate() && elapsed.elapsed() < 15000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(predicate());
}
namespace stsync::desktop {
// Offline fixture access bypasses only handshake/key storage. The real serial
// worker pauses at the test-only partial hash gate; its session completion and
// cancellation code is unchanged. No socket connection, deployment, profile save
// or access outside QTemporaryDir is allowed.
struct NativeReceiveWindowTestAccess {
    static NativeSession* inject(NativeConnectionDialog& dialog, const NativeReceiveWorker::Request& request) {
        CHECK(dialog.m_session == nullptr);
        dialog.m_socket = std::make_unique<QSslSocket>();
        auto* session = new NativeSession(*dialog.m_socket, dialog.m_path, {}, true, dialog.m_socket.get());
        dialog.m_session = session;
        dialog.m_last_ping = QDateTime::currentMSecsSinceEpoch();
        dialog.m_saved = true;
        session->m_state = NativeSession::State::Ready; session->m_error.clear(); session->m_hello = true;
        session->m_envelope.session_id = "fixture-session"; session->m_envelope.request_id = "fixture-request";
        session->m_manifest_ready = true; session->m_manifest.mapping_id = request.mapping.toStdString();
        session->m_manifest.entries = {request.entry}; session->m_root_id = request.root;
        session->m_remote_capabilities.add("file.read.manifest"); session->m_remote_capabilities.add("file.read.content");
        session->m_receiving_entry = request.entry; session->m_receive_request = request;
        // Offline QSslSocket has no peer certificate. Worker staging identity
        // remains the explicit fixture peer; the session binding uses that
        // socket's actual (empty) identity only inside this test injection.
        session->m_receive_request.peer = session->peer_id();
        session->m_receive_generation = request.generation;
        session->m_receiving = true;
        session->m_receive_worker = std::make_unique<NativeReceiveWorker>(request, [session] {
            QMetaObject::invokeMethod(session, [session] { session->poll_receive(); }, Qt::QueuedConnection);
        });
        session->m_receive_timer.start();
        return session;
    }
    static void modelDiscoveryBeforeExit(NativeConnectionDialog& dialog) { dialog.m_discoveryBeforeExit = true; }
    static bool drained(const NativeConnectionDialog& dialog) { return dialog.m_session == nullptr; }
    static void revoke(NativeSession& session) {
        p::CapabilityReportMessage report; report.envelope = session.m_envelope;
        session.receive(p::MessageType::kCapabilityReport, p::to_json(report));
    }
    static void revise_grant(NativeSession& session) {
        p::CapabilityReportMessage report; report.envelope = session.m_envelope;
        report.capabilities = session.m_remote_capabilities; report.revision = 1;
        session.receive(p::MessageType::kCapabilityReport, p::to_json(report));
    }
    static void change_root(NativeSession& session) { session.m_root_id = "new-root"; session.poll_receive(); }
    static void new_generation(NativeSession& session) { ++session.m_receive_generation; session.poll_receive(); }
    static std::uint32_t sent(const NativeSession& session) { return session.m_sent; }
    static NativeReceiveWorker::Snapshot worker_snapshot(const NativeSession& session) {
        CHECK(session.m_receive_worker);
        return session.m_receive_worker->snapshot();
    }
    static void finish_cancel_race(NativeSession& session) {
        session.m_receive_requested = true; session.m_stream = 1;
        session.m_receive_snapshot = session.m_receive_worker->snapshot();
        session.stop_receive();
        auto envelope = session.m_envelope; envelope.task_id = session.m_retired_receive_task.toStdString();
        auto body = p::to_json(envelope, p::MessageType::kFileEnd).as_object();
        body.emplace_back("stream_id", p::JsonValue::integer(1));
        session.receive(p::MessageType::kFileEnd, p::JsonValue::object(std::move(body)));
    }
};
}
namespace stsync::desktop {
struct NativeConnectionDisplayTestAccess {
    static void target(NativeConnectionDialog& d, const QString& peer) { d.m_target_peer = peer; d.refresh(); }
    static bool ready(const NativeConnectionDialog& d) { return d.m_displaySnapshot.tasks.available; }
    static bool busy(const NativeConnectionDialog& d) { return d.m_displayInFlight; }
    static bool pending(const NativeConnectionDialog& d) { return d.m_displayPending; }
    static quint64 generation(const NativeConnectionDialog& d) { return d.m_displayGeneration; }
    static quint64 delivered(const NativeConnectionDialog& d) { return d.m_displaySnapshot.generation; }
    static bool timers(const NativeConnectionDialog& d, bool visible) {
        return d.m_timer.isActive() && d.m_timer.interval() == 100 && d.m_displayTimer.isActive() == visible;
    }
    static void request(NativeConnectionDialog& d) { d.requestDisplaySnapshot(); }
    static QMetaObject::Connection countCompletions(NativeConnectionDialog& d, int* count) {
        return QObject::connect(&d.m_displayWatcher, &QFutureWatcherBase::finished, &d, [count] { ++*count; });
    }
    static int count(const NativeConnectionDialog& d) { return d.m_displaySnapshot.tasks.total_records; }
    static int staged(const NativeConnectionDialog& d) { return d.m_staged_tasks->count(); }
    static QString first(const NativeConnectionDialog& d) {
        return d.m_staged_tasks->count() ? d.m_staged_tasks->item(0)->data(Qt::UserRole).toString() : QString();
    }
    static QString error(const NativeConnectionDialog& d) { return d.m_displaySnapshot.tasks.error; }
    static QString label(const NativeConnectionDialog& d) { return d.m_staged_status->text(); }
    static void stop_display_timer(NativeConnectionDialog& d) { d.m_displayTimer.stop(); }
    static void maintenance_report(NativeConnectionDialog& d, const QString& text) { d.m_report = text; }
    static void resetSummaryAndRefresh(NativeConnectionDialog& d) { d.m_summary.clear(); d.refresh(); }
};
}

static void pump_for(int milliseconds) {
    QElapsedTimer elapsed; elapsed.start();
    while (elapsed.elapsed() < milliseconds) { QApplication::processEvents(); QThread::msleep(1); }
}

static void run_hash_gate_teardown(const NativeReceiveWorker::Request& request) {
    testing::ScopedNativeReceiveHashGate gate;
    auto worker = std::make_unique<NativeReceiveWorker>(request);
    pump_until([&] { return gate.snapshot().reached; });
    const auto snapshot = worker->snapshot();
    CHECK(snapshot.phase == NativeReceiveWorker::Phase::Preparing && !snapshot.drained);
    CHECK(snapshot.checked_bytes > 0 && snapshot.checked_bytes < snapshot.total_bytes);
    QElapsedTimer elapsed; elapsed.start();
    // Destruction must cancel the wait itself, without releasing the test gate.
    worker.reset();
    CHECK(elapsed.elapsed() < 5000);
    CHECK(gate.snapshot().cancelled && !gate.snapshot().released);
    std::cout << "PASS worker destruction cancels partial hash gate without release\n";
}

static void run_display_regressions(const QString& root) {
    using Access = NativeConnectionDisplayTestAccess;
    QString error;
    const QString identity = root + "/display-identity";
    NativeTaskStore tasks(identity + ".tasks");
    NativeTaskRecord a; a.task_id = "a"; a.peer = "peer-a"; a.direction = "receive";
    a.state = "verified"; a.path = "cards/a"; a.updated_utc = 1;
    CHECK(tasks.upsert(a, &error));
    NativeTaskRecord b = a; b.task_id = "b"; b.peer = "peer-b"; b.path = "cards/b";
    CHECK(tasks.upsert(b, &error));
    NativeConnectionDialog dialog(identity);
    Access::target(dialog, "peer-a");
    pump_until([&] { return !dialog.preparing(); });
    CHECK(Access::timers(dialog, false) && !Access::busy(dialog));
    dialog.show();
    pump_until([&] { return Access::ready(dialog); });
    CHECK(Access::count(dialog) == 2 && Access::staged(dialog) == 1 && Access::first(dialog) == "a");
    pump_until([&] { return !Access::busy(dialog); });

    // A contended real OS-visible lock must not hold up GUI event delivery.
    Access::stop_display_timer(dialog);
    int completions = 0;
    const auto counted = Access::countCompletions(dialog, &completions);
    auto lock = lock_native_store(tasks.record_path(), &error); CHECK(lock);
    int heartbeats = 0; qint64 largest_gap = 0; QElapsedTimer elapsed; elapsed.start();
    qint64 last = 0;
    QTimer heartbeat; heartbeat.setInterval(5);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] {
        const auto now = elapsed.elapsed(); largest_gap = std::max(largest_gap, now - last);
        last = now; ++heartbeats;
    }); heartbeat.start();
    Access::request(dialog);
    CHECK(Access::busy(dialog));
    const auto generation = Access::generation(dialog);
    for (int i = 0; i < 1000; ++i) Access::request(dialog);
    CHECK(Access::pending(dialog) && Access::generation(dialog) == generation);
    pump_until([&] { return !Access::error(dialog).isEmpty(); });
    CHECK(heartbeats >= 40 && largest_gap < 250);
    CHECK(!Access::ready(dialog) && Access::staged(dialog) == 0);
    CHECK(Access::label(dialog).contains(QStringLiteral("不可用")));
    pump_until([&] { return !Access::busy(dialog); });
    CHECK(completions == 2 && !Access::pending(dialog));
    QObject::disconnect(counted);
    std::cout << "PASS 1000 overlapping refresh requests coalesced into two completions\n";
    std::cout << "PASS display lock contention: heartbeat=" << heartbeats << " max_gap_ms=" << largest_gap << '\n';

    dialog.hide();
    CHECK(Access::timers(dialog, false));
    lock.reset();
    pump_until([&] { return !Access::busy(dialog); });
    const auto hidden_label = Access::label(dialog);
    const auto hidden_generation = Access::generation(dialog);
    Access::maintenance_report(dialog, "hidden-maintenance");
    pump_for(350);
    CHECK(dialog.status_text() == "hidden-maintenance");
    CHECK(Access::generation(dialog) == hidden_generation && Access::delivered(dialog) == 0);
    CHECK(Access::label(dialog) == hidden_label && !Access::busy(dialog));

    // Hide/show plus peer and profile changes invalidate the old in-flight read.
    dialog.show(); pump_until([&] { return Access::ready(dialog) && !Access::busy(dialog); });
    lock = lock_native_store(tasks.record_path(), &error); CHECK(lock);
    Access::request(dialog); CHECK(Access::busy(dialog));
    const auto old_generation = Access::generation(dialog);
    dialog.hide(); dialog.show();
    Access::target(dialog, "peer-b");
    Profile profile; profile.profile_id = "display-new-profile";
    dialog.setDeploymentContext(profile, nullptr);
    CHECK(Access::generation(dialog) > old_generation && !Access::ready(dialog));
    lock.reset();
    pump_until([&] { return Access::ready(dialog); });
    CHECK(Access::delivered(dialog) == Access::generation(dialog) && Access::first(dialog) == "b");
    CHECK(Access::timers(dialog, true));
    std::cout << "PASS hidden refresh stopped, maintenance retained, show/peer/profile generation resumed\n";

    // Previously displayed verification never substitutes for a fresh action read.
    pump_until([&] { return !Access::busy(dialog); });
    Access::stop_display_timer(dialog);
    CHECK(!dialog.latestVerifiedReceivedTasks().isEmpty());
    QFile broken(tasks.record_path()); CHECK(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
    CHECK(broken.write("{broken") == 7); broken.close();
    CHECK(Access::ready(dialog) && dialog.latestVerifiedReceivedTasks().isEmpty());
    Access::request(dialog); pump_until([&] { return !Access::error(dialog).isEmpty(); });
    CHECK(!Access::ready(dialog) && Access::staged(dialog) == 0);
    CHECK(broken.open(QIODevice::ReadOnly)); CHECK(broken.readAll() == "{broken"); broken.close();
    std::cout << "PASS corrupt snapshot clears display; execution read refuses stale verified receipt\n";
    dialog.hide();
    pump_until([&] { return !Access::busy(dialog); });

    // Destroy with a lock-blocked job: only captured values outlive the dialog.
    const QString doomed_id = root + "/doomed-display";
    NativeTaskStore doomed_store(doomed_id + ".tasks"); CHECK(doomed_store.load(&error));
    auto* doomed = new NativeConnectionDialog(doomed_id);
    Access::target(*doomed, "peer-a");
    pump_for(50); pump_until([&] { return !doomed->preparing(); });
    lock = lock_native_store(doomed_store.record_path(), &error); CHECK(lock);
    doomed->show(); CHECK(Access::busy(*doomed));
    QElapsedTimer destruction; destruction.start(); delete doomed;
    const auto destroy_ms = destruction.elapsed();
    CHECK(destroy_ms < 250);
    lock.reset();
    pump_for(150);
    CHECK(QThreadPool::globalInstance()->waitForDone(5000));
    std::cout << "PASS destruction does not join display I/O, elapsed_ms=" << destroy_ms << '\n';

    // Maintenance summary observers may destroy the view synchronously. The
    // refresh wrapper must not continue to presentation after that notification.
    auto* observed = new NativeConnectionDialog(root + "/observer-display");
    pump_for(50); pump_until([&] { return !observed->preparing(); });
    QPointer<NativeConnectionDialog> observed_guard(observed);
    QObject::connect(observed, &NativeConnectionDialog::connectionStateChanged, observed,
                     [observed](const QString&) { delete observed; });
    Access::resetSummaryAndRefresh(*observed);
    CHECK(!observed_guard);
    std::cout << "PASS synchronous summary observer can destroy view before presentation\n";


    // Large persisted JSON is parsed off-thread; repeated refresh stays bounded.
    const QString stress_id = root + "/stress-display";
    NativeTaskStore stress(stress_id + ".tasks"); CHECK(stress.upsert(a, &error));
    QFile json(stress.record_path()); CHECK(json.open(QIODevice::ReadOnly));
    auto document = QJsonDocument::fromJson(json.readAll()).object(); json.close();
    const auto base = document["tasks"].toArray().first().toObject(); QJsonArray records;
    for (int i = 0; i < 4096; ++i) {
        auto record = base; record["task_id"] = QString::number(i);
        record["path"] = QString(1500, QLatin1Char('x')) + QString::number(i);
        record["updated_utc"] = QString::number(i); records.push_back(record);
    }
    document["tasks"] = records; const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
    CHECK(json.open(QIODevice::WriteOnly | QIODevice::Truncate)); CHECK(json.write(bytes) == bytes.size()); json.close();
    NativeConnectionDialog stressed(stress_id); Access::target(stressed, "peer-a");
    pump_for(50); pump_until([&] { return !stressed.preparing(); });
    heartbeats = 0; largest_gap = 0; elapsed.restart(); last = 0;
    stressed.show(); pump_for(1200);
    CHECK(Access::ready(stressed) && Access::count(stressed) == 4096 && Access::staged(stressed) == 256);
    CHECK(heartbeats >= 40 && largest_gap < 250);
    std::cout << "PASS display JSON stress: bytes=" << bytes.size() << " heartbeat=" << heartbeats
              << " max_gap_ms=" << largest_gap << '\n';
    stressed.hide(); pump_until([&] { return !Access::busy(stressed); });
}

static int run(int argc, char** argv) {
    QTemporaryDir root; CHECK(root.isValid());
    qputenv("STSYNC_RUN_STORE_DIR", (root.path()+"/run").toUtf8());
    qputenv("STSYNC_DATA_DIR", (root.path()+"/app").toUtf8());
    qputenv("XDG_CONFIG_HOME", (root.path()+"/config").toUtf8());
    verification::enable_offline();
    QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false);
    std::cout << std::unitbuf;
    if (app.arguments().contains("--display-only")) {
        run_display_regressions(root.path());
        return 0;
    }
    if (app.arguments().contains("--display-single-snapshot")) {
        using Access = NativeConnectionDisplayTestAccess;
        const QString identity = root.path() + "/count-display";
        NativeTaskStore tasks(identity + ".tasks"); QString error;
        NativeTaskRecord record; record.task_id = "count"; record.peer = "peer";
        record.direction = "receive"; record.state = "verified";
        CHECK(tasks.upsert(record, &error));
        NativeConnectionDialog dialog(identity);
        Access::target(dialog, "peer"); pump_for(50);
        pump_until([&] { return !dialog.preparing(); });
        dialog.show(); Access::stop_display_timer(dialog);
        pump_until([&] { return Access::ready(dialog) && !Access::busy(dialog); });
        CHECK(Access::count(dialog) == 1);
        dialog.hide(); pump_for(350); CHECK(!Access::busy(dialog));
        std::cout << "PASS one visible snapshot, no hidden jobs: " << tasks.record_path().toStdString() << '\n';
        return 0;
    }

    const QByteArray content(32 * 1024 * 1024, 'w');
    ManifestEntry entry; entry.path="cards/window.bin"; entry.size_bytes=static_cast<std::uint64_t>(content.size());
    entry.digest=stsync::core::sha256_hex(content.constData(),static_cast<std::size_t>(content.size()));
    NativeReceiveWorker::Request request{root.path(), "fixture-peer", "fixture-map", "fixture-grant", entry, 23};
    QString path;
    { NativeReceive seed; QString error; CHECK(seed.begin(request.space, request.peer, request.mapping, request.root, entry, &error));
      CHECK(seed.append(content, &error)); CHECK(seed.finish(&error)); path=seed.path(); }
    run_hash_gate_teardown(request);
    for (int mode=0; mode<14; ++mode) {
        testing::ScopedNativeReceiveHashGate gate;
        NativeConnectionDialog dialog(root.path()+"/identity");
        auto* session=NativeReceiveWindowTestAccess::inject(dialog,request);
        QPointer<NativeSession> guard(session);
        dialog.show();
        pump_until([&] { return gate.snapshot().reached && session->receive_checked_bytes()>0; });
        const auto partial = gate.snapshot();
        CHECK(partial.checked_bytes > 0 && partial.checked_bytes < partial.total_bytes);
        const auto worker = NativeReceiveWindowTestAccess::worker_snapshot(*session);
        CHECK(worker.phase == NativeReceiveWorker::Phase::Preparing && !worker.drained);
        CHECK(worker.checked_bytes == partial.checked_bytes && worker.total_bytes == partial.total_bytes);
        CHECK(session->file_busy() && session->receive_preparing());
        CHECK(!session->request_manifest()); CHECK(!session->receive_file(0,root.path()));
        CHECK(NativeReceiveWindowTestAccess::sent(*session)==0);
        int heartbeats=0; QTimer heartbeat; heartbeat.setInterval(1);
        QObject::connect(&heartbeat,&QTimer::timeout,[&] { ++heartbeats; }); heartbeat.start();
        // Prove GUI delivery while the real worker is held mid-hash, independent
        // of file-cache speed or how quickly cancellation later drains it.
        pump_until([&] { return heartbeats >= 3; });
        CHECK(session->receive_preparing() && session->receive_checked_bytes() == partial.checked_bytes);
        CHECK(!gate.snapshot().released && !gate.snapshot().cancelled);
        QElapsedTimer latency; latency.start();
        if (mode==0) {
            dialog.disconnect_node(); CHECK(latency.elapsed()<250);
            CHECK(guard && session->receive_draining());
            pump_until([&] { return NativeReceiveWindowTestAccess::drained(dialog); }); CHECK(!guard);
        } else if (mode==1) {
            dialog.setModal(true); dialog.reject(); CHECK(dialog.isVisible());
            pump_until([&] { return !dialog.isVisible(); }); CHECK(!guard);
        } else if (mode==2) {
            Profile changed; changed.profile_id="new-profile"; changed.data_space_root=(root.path()+"/new").toStdString();
            dialog.setDeploymentContext(changed,nullptr);
            pump_until([&] { return NativeReceiveWindowTestAccess::drained(dialog); }); CHECK(!guard);
        } else if (mode==3) {
            NativeReceiveWindowTestAccess::revoke(*session);
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(!session->can_read_files() && session->received_path().isEmpty());
            CHECK(NativeReceiveWindowTestAccess::sent(*session)==0);
        } else if (mode==4 || mode==5) {
            if(mode==4) NativeReceiveWindowTestAccess::change_root(*session);
            else NativeReceiveWindowTestAccess::new_generation(*session);
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(session->received_path().isEmpty() && NativeReceiveWindowTestAccess::sent(*session)==0);
        } else if (mode==6) {
            NativeReceiveWindowTestAccess::finish_cancel_race(*session);
            CHECK(session->state()==NativeSession::State::Ready);
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(session->received_path().isEmpty());
        } else if (mode==12) {
            NativeReceiveWindowTestAccess::revise_grant(*session);
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(session->can_read_files() && !session->manifest_ready() && session->received_path().isEmpty());
            CHECK(NativeReceiveWindowTestAccess::sent(*session)==0);
        } else if (mode==10) {
            dialog.setModal(true); dialog.close(); CHECK(dialog.isVisible());
            pump_until([&] { return !dialog.isVisible(); }); CHECK(!guard);
        } else if (mode==11) {
            dialog.setReceiveDestination(root.path()+"/changed-destination");
            CHECK(guard && session->receive_worker_active());
            CHECK(!gate.snapshot().cancelled);
            gate.release();
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(session->received_path()==path);
            CHECK(!QFile::exists(root.path()+"/changed-destination/.stsync"));
        } else if (mode==8 || mode==9) {
            dialog.setModal(mode==8);
            auto* close = dialog.findChild<QAbstractButton*>("nativeConnectionClose"); CHECK(close);
            close->click();
            if (mode==8) {
                CHECK(dialog.isVisible());
                pump_until([&] { return !dialog.isVisible(); }); CHECK(!guard);
            } else {
                CHECK(!dialog.isVisible() && guard);
                CHECK(!gate.snapshot().cancelled);
                gate.release();
                pump_until([&] { return !session->receive_worker_active(); });
                CHECK(session->received_path()==path);
            }
        } else if (mode==13) {
            dialog.beginApplicationExit();
            CHECK(!dialog.applicationExitReady());
            CHECK(!dialog.connect_node() && !dialog.prepare_identity());
            pump_until([&] { return dialog.applicationExitReady(); }); CHECK(!guard);
            // Offline fixture models a prior discovery session; restoration is
            // refused by the network policy and must be reported, not hidden.
            NativeReceiveWindowTestAccess::modelDiscoveryBeforeExit(dialog);
            const auto denied = verification::denied_network.load();
            dialog.resumeAfterCancelledExit();
            CHECK(verification::denied_network.load() == denied + 1);
            CHECK(dialog.status_text().contains(QStringLiteral("重新连接")));
            CHECK(dialog.status_text().contains(QStringLiteral("恢复设备发现失败")));
            dialog.resumeAfterCancelledExit();
            CHECK(verification::denied_network.load() == denied + 1);
        } else {
            dialog.reject(); CHECK(!dialog.isVisible()); CHECK(guard);
            CHECK(!gate.snapshot().cancelled);
            gate.release();
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(session->received_path()==path && NativeReceiveWindowTestAccess::sent(*session)==0);
            NativeReceiveWindowTestAccess::revise_grant(*session);
            CHECK(!session->manifest_ready() && !session->receive_file(0,root.path()));
        }
        if (mode != 7 && mode != 9 && mode != 11)
            CHECK(gate.snapshot().cancelled && !gate.snapshot().released);
        CHECK(latency.elapsed()<15000); CHECK(heartbeats>0);
        std::cout << "PASS receive UI mode=" << mode << " heartbeat=" << heartbeats << '\n';
    }
    QFile preserved(path); CHECK(preserved.open(QIODevice::ReadOnly)); CHECK(preserved.readAll()==content);
    run_display_regressions(root.path());
    std::cout << "PASS original fixture preserved; no Windows/TLS result inferred\n";
    return 0;
}
int main(int argc, char** argv) { try { return run(argc,argv); } catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; } }
