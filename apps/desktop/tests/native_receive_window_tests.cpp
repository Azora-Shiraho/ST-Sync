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
// worker and session completion/cancellation code run unchanged, with no socket
// connection, deployment, profile save or access outside QTemporaryDir.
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
static int run(int argc, char** argv) {
    QTemporaryDir root; CHECK(root.isValid());
    qputenv("STSYNC_RUN_STORE_DIR", (root.path()+"/run").toUtf8());
    qputenv("STSYNC_DATA_DIR", (root.path()+"/app").toUtf8());
    qputenv("XDG_CONFIG_HOME", (root.path()+"/config").toUtf8());
    verification::enable_offline();
    QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false);
    std::cout << std::unitbuf;
    const QByteArray content(32 * 1024 * 1024, 'w');
    ManifestEntry entry; entry.path="cards/window.bin"; entry.size_bytes=static_cast<std::uint64_t>(content.size());
    entry.digest=stsync::core::sha256_hex(content.constData(),static_cast<std::size_t>(content.size()));
    NativeReceiveWorker::Request request{root.path(), "fixture-peer", "fixture-map", "fixture-grant", entry, 23};
    QString path;
    { NativeReceive seed; QString error; CHECK(seed.begin(request.space, request.peer, request.mapping, request.root, entry, &error));
      CHECK(seed.append(content, &error)); CHECK(seed.finish(&error)); path=seed.path(); }
    for (int mode=0; mode<14; ++mode) {
        NativeConnectionDialog dialog(root.path()+"/identity");
        auto* session=NativeReceiveWindowTestAccess::inject(dialog,request);
        QPointer<NativeSession> guard(session);
        dialog.show();
        pump_until([&] { return session->receive_checked_bytes()>0; });
        CHECK(session->file_busy() && session->receive_preparing());
        CHECK(!session->request_manifest()); CHECK(!session->receive_file(0,root.path()));
        CHECK(NativeReceiveWindowTestAccess::sent(*session)==0);
        int heartbeats=0; QTimer heartbeat; heartbeat.setInterval(1);
        QObject::connect(&heartbeat,&QTimer::timeout,[&] { ++heartbeats; }); heartbeat.start();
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
            pump_until([&] { return !session->receive_worker_active(); });
            CHECK(session->received_path()==path && NativeReceiveWindowTestAccess::sent(*session)==0);
            NativeReceiveWindowTestAccess::revise_grant(*session);
            CHECK(!session->manifest_ready() && !session->receive_file(0,root.path()));
        }
        CHECK(latency.elapsed()<15000); CHECK(heartbeats>0);
        std::cout << "PASS receive UI mode=" << mode << " heartbeat=" << heartbeats << '\n';
    }
    QFile preserved(path); CHECK(preserved.open(QIODevice::ReadOnly)); CHECK(preserved.readAll()==content);
    std::cout << "PASS original fixture preserved; no Windows/TLS result inferred\n";
    return 0;
}
int main(int argc, char** argv) { try { return run(argc,argv); } catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; } }
