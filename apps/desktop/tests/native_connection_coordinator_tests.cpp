#include "app/native_connection_coordinator.hpp"
#include "main_window.hpp"
#include "onboarding/setup_dialog.hpp"
#include "pages/native_connection_dialog.hpp"
#include "runtime/native_receive.hpp"
#include "runtime/verification_policy.hpp"
#include "stsync/core/sha256.hpp"
#include <QAbstractButton>
#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <iostream>
#include <stdexcept>

using namespace stsync::desktop;
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Connection owner test failed: " #condition); } while (false)
static void pump(const std::function<bool()>& done) {
    QElapsedTimer elapsed; elapsed.start();
    while (!done() && elapsed.elapsed() < 10000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(done());
}
static void write(const QString& path, const QByteArray& bytes) {
    CHECK(QDir().mkpath(QFileInfo(path).absolutePath())); QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly)); CHECK(file.write(bytes)==bytes.size());
}
namespace stsync::desktop {
struct NativeReceiveWindowTestAccess {
    static void pendingPeer(NativeConnectionDialog& view, NativeSession::State state,
                            const QString& oldDestination, const QString& newDestination) {
        CHECK(view.m_session == nullptr);
        view.m_socket = std::make_unique<QSslSocket>();
        view.m_session = new NativeSession(*view.m_socket, view.m_path, {}, true, view.m_socket.get());
        view.m_session->m_state = state;
        view.m_session->m_error.clear();
        view.m_target_peer = "peer-b";
        view.m_destination = oldDestination;
        view.m_forced_destination.clear();
        view.m_saved = false;
        view.m_report.clear();
        view.m_last_ping = QDateTime::currentMSecsSinceEpoch();
        QSettings settings(view.m_path + ".connections.ini", QSettings::IniFormat);
        settings.setValue("peer-a/destination", oldDestination);
        if (!newDestination.isEmpty()) settings.setValue("peer-b/destination", newDestination);
        settings.setValue("/destination", oldDestination);
    }
    static void ready(NativeConnectionDialog& view, bool saved) {
        view.m_session->m_state = NativeSession::State::Ready;
        view.m_saved = saved;
    }
    static void refresh(NativeConnectionDialog& view) { view.refresh(); }
    static bool saved(const NativeConnectionDialog& view) { return view.m_saved; }
    static QString ordinaryDestination(const NativeConnectionDialog& view, const QString& peer) {
        return view.ordinaryReceiveDestination(peer);
    }
    static bool noForcedDestination(const NativeConnectionDialog& view) { return view.m_forced_destination.isEmpty(); }
    static bool readyPublicationPending(const NativeConnectionDialog& view) { return !view.m_saved && view.m_report.isEmpty(); }
    static void deployment(NativeConnectionDialog& view, bool active) { view.m_deploymentActive=active; }
    static QString profile(const NativeConnectionDialog& view) { return QString::fromStdString(view.m_profile.profile_id); }
    static void receipt(NativeConnectionDialog& view, const QString& id, const QString& path,
                        const QString& mapping, quint64 timestamp) {
        view.m_target_peer="fixture-peer";
        NativeTaskRecord record; record.task_id=id; record.peer=view.m_target_peer;
        record.direction="receive"; record.mapping_id=mapping; record.root_id="fixture-root";
        record.path="server.js"; record.digest="sha256:"+QString(64,'a');
        record.staged_content_path=path; record.state="verified";
        record.size_bytes=record.transferred_bytes=1; record.generation=1; record.updated_utc=timestamp;
        QString error; CHECK(view.m_tasks && view.m_tasks->upsert(record,&error));
    }
    static void importReceipt(NativeConnectionDialog& view, const QString& root,
                              const QString& relative, const QByteArray& bytes, bool corrupt) {
        const QString path=root+"/"+relative; write(path,bytes);
        view.m_target_peer="fixture-import-peer";
        NativeTaskRecord record; record.task_id="import-"+relative; record.peer=view.m_target_peer;
        record.direction="receive"; record.mapping_id="import-map"; record.root_id="import-root";
        record.path=relative;
        record.digest="sha256:"+QString::fromStdString(stsync::core::sha256_hex(bytes.constData(),static_cast<std::size_t>(bytes.size())));
        if(corrupt) record.digest="sha256:"+QString(64,'0');
        record.staged_content_path=path; record.state="verified";
        record.size_bytes=record.transferred_bytes=static_cast<quint64>(bytes.size());
        record.generation=1; record.updated_utc=1;
        QString error; CHECK(view.m_tasks->upsert(record,&error));
    }
    static NativeSession* receive(NativeConnectionDialog& view, const QString& root) {
        const QByteArray content(32*1024*1024,'c'); ManifestEntry entry;
        entry.path="cards/lease.bin"; entry.size_bytes=static_cast<std::uint64_t>(content.size());
        entry.digest=stsync::core::sha256_hex(content.constData(),static_cast<std::size_t>(content.size()));
        NativeReceiveWorker::Request request{root,"fixture-peer","fixture-map","fixture-grant",entry,11};
        NativeReceive seed; QString error; CHECK(seed.begin(root,request.peer,request.mapping,request.root,entry,&error));
        CHECK(seed.append(content,&error)); CHECK(seed.finish(&error));
        CHECK(view.m_session==nullptr);
        view.m_socket=std::make_unique<QSslSocket>();
        auto* session=new NativeSession(*view.m_socket,view.m_path,{},true,view.m_socket.get());
        view.m_session=session; view.m_last_ping=QDateTime::currentMSecsSinceEpoch(); view.m_saved=true;
        session->m_state=NativeSession::State::Ready; session->m_error.clear(); session->m_hello=true;
        session->m_envelope.session_id="fixture-session"; session->m_envelope.request_id="fixture-request";
        session->m_manifest_ready=true; session->m_manifest.mapping_id=request.mapping.toStdString();
        session->m_manifest.entries={entry}; session->m_root_id=request.root;
        session->m_remote_capabilities.add("file.read.manifest"); session->m_remote_capabilities.add("file.read.content");
        session->m_receiving_entry=entry; session->m_receive_request=request;
        session->m_receive_request.peer=session->peer_id(); session->m_receive_generation=request.generation;
        session->m_receiving=true;
        session->m_receive_worker=std::make_unique<NativeReceiveWorker>(request,[session] {
            QMetaObject::invokeMethod(session,[session] { session->poll_receive(); },Qt::QueuedConnection);
        });
        session->m_receive_timer.start();
        return session;
    }
};
}
static void testSingleView(const QString& root) {
    MainWindow window(nullptr, root+"/profile.json"); window.show();
    window.showPageByKey("sync");
    auto* entry=window.findChild<QAbstractButton*>("nativeConnectionEntry"); CHECK(entry); entry->click();
    auto* coordinator=window.connectionCoordinator(); CHECK(coordinator);
    QPointer<NativeConnectionDialog> view=coordinator->existingDialog(); CHECK(view);
    CHECK(window.findChildren<NativeConnectionDialog*>().size()==1);
    pump([&] { return !view->preparing(); });
    // Both entry points borrow this exact object and its one connection state.
    SetupDialog setup(&window); setup.setConnectionCoordinator(coordinator);
    setup.selectBranch(SetupDialog::kPeer); setup.setFolderPath(root+"/installation");
    setup.setWindowModality(Qt::ApplicationModal); setup.show();
    setup.beginDetection();
    const auto generation=coordinator->activeReceiveGeneration(); CHECK(generation!=0);
    const QString destination=view->receiveDestination();
    CHECK(coordinator->dialog()==view && window.findChildren<NativeConnectionDialog*>().size()==1);
    CHECK(view->windowModality()==Qt::ApplicationModal);
    pump([&] { return QApplication::activeModalWidget()==view; });
    if (!qEnvironmentVariable("STSYNC_COORDINATOR_SCREENSHOT").isEmpty())
        CHECK(view->grab().save(qEnvironmentVariable("STSYNC_COORDINATOR_SCREENSHOT")));
    setup.beginDetection(); CHECK(coordinator->activeReceiveGeneration()==generation);
    CHECK(view->receiveDestination()==destination);
    auto* picker=view->findChild<QAbstractButton*>("nativeReceiveDestination"); CHECK(picker && !picker->isEnabled());
    auto* close=view->findChild<QAbstractButton*>("nativeConnectionClose"); CHECK(close); close->click();
    pump([&] { return coordinator->activeReceiveGeneration()==0; });
    CHECK(view && !view->isVisible() && view->windowModality()==Qt::NonModal);
    CHECK(setup.isVisible() && !QFileInfo::exists(root+"/installation"));
    setup.reject(); coordinator->showConnection(); CHECK(view->isVisible());
    view->close(); CHECK(view && !view->isVisible());
    std::cout<<"PASS: sync/setup share one view, modal ownership, repeated request, fixed scope, ordinary hide\n";
}
static void testLeaseLifecycle(const QString& root) {
    QWidget window; NativeConnectionCoordinator coordinator(window,nullptr,root+"/identity");
    auto* view=coordinator.dialog();
    pump([&] { return !view->preparing(); });
    QObject owner; int completions=0; QVector<NativeTaskRecord> received;
    const auto callback=[&](quint64,const QString&,const QVector<NativeTaskRecord>& records,bool cancelled) {
        ++completions; CHECK(!cancelled); received=records;
    };
    NativeReceiveWindowTestAccess::deployment(*view,true);
    QString error; CHECK(coordinator.requestSetupReceive(&owner,root+"/staging",callback,&error)==0);
    CHECK(!error.isEmpty()); NativeReceiveWindowTestAccess::deployment(*view,false);
    const auto first=coordinator.requestSetupReceive(&owner,root+"/staging",callback,&error); CHECK(first);
    const QString firstRoot=view->receiveDestination();
    CHECK(coordinator.requestSetupReceive(&owner,root+"/other",callback,&error)==0);
    CHECK(view->receiveDestination()==firstRoot);
    const QString fresh=firstRoot+"/fresh/server.js", historical=root+"/old/server.js";
    write(fresh,"f"); write(historical,"o");
    NativeReceiveWindowTestAccess::receipt(*view,"fresh",fresh,"fresh-map",1);
    NativeReceiveWindowTestAccess::receipt(*view,"old",historical,"old-map",2);
    Profile deferred; deferred.profile_id="deferred-profile";
    coordinator.setDeploymentContext(deferred,nullptr);
    CHECK(NativeReceiveWindowTestAccess::profile(*view)!="deferred-profile");
    view->finishReceiveLease(first,false);
    pump([&] { return completions==1; });
    CHECK(received.size()==1 && received.first().task_id=="fresh");
    pump([&] { return NativeReceiveWindowTestAccess::profile(*view)=="deferred-profile"; });
    const auto second=coordinator.requestSetupReceive(&owner,root+"/staging",callback,&error); CHECK(second>first);
    CHECK(view->receiveDestination()!=firstRoot);
    emit view->receiveLeaseFinished(first,{},false);
    CHECK(coordinator.activeReceiveGeneration()==second && completions==1);
    coordinator.cancelSetupReceive(&owner,first); CHECK(coordinator.activeReceiveGeneration()==second);
    coordinator.cancelSetupReceive(&owner,second);
    pump([&] { return coordinator.activeReceiveGeneration()==0; }); CHECK(completions==1);
    std::cout<<"PASS: exclusive deployment/receive, fresh-root receipts, deferred profile, stale generations, cancel suppression\n";
}
static void testPendingHandshake(const QString& root, NativeSession::State pending, bool readyBeforeReturn,
                                 bool hasDestination) {
    QWidget window; NativeConnectionCoordinator coordinator(window, nullptr, root + "/identity");
    auto* view = coordinator.dialog(); QApplication::processEvents();
    pump([&] { return !view->preparing(); });
    const QString oldDestination = root + "/peer-a-destination";
    const QString newDestination = hasDestination ? root + "/peer-b-destination" : QString();
    NativeReceiveWindowTestAccess::pendingPeer(*view, pending, oldDestination, newDestination);
    CHECK(view->receiveDestination() == oldDestination && !view->authenticated());
    QObject owner; QString error;
    const auto generation = coordinator.requestSetupReceive(&owner, root + "/staging", [](auto, auto, auto, auto) {}, &error);
    CHECK(generation);
    const auto staging = view->receiveDestination();
    CHECK(staging != oldDestination && staging != newDestination);
    if (readyBeforeReturn) NativeReceiveWindowTestAccess::ready(*view, true);
    coordinator.cancelSetupReceive(&owner, generation);
    pump([&] { return coordinator.activeReceiveGeneration() == 0; });
    // The offline fixture has no authenticated TLS certificate. A selected B,
    // or even a synthetic Ready state with no certificate, may not restore A.
    CHECK(view->receiveDestination().isEmpty());
    CHECK(NativeReceiveWindowTestAccess::noForcedDestination(*view));
    CHECK(NativeReceiveWindowTestAccess::ordinaryDestination(*view, {}).isEmpty());
    // Test the saved-directory resolver separately with authenticated identity
    // facts; this is not a claim that a real B TLS handshake was performed.
    CHECK(NativeReceiveWindowTestAccess::ordinaryDestination(*view, "peer-b") == newDestination);
    CHECK(NativeReceiveWindowTestAccess::ordinaryDestination(*view, "peer-a") == oldDestination);
    if (!readyBeforeReturn) {
        CHECK(NativeReceiveWindowTestAccess::readyPublicationPending(*view));
        NativeReceiveWindowTestAccess::ready(*view, false);
        NativeReceiveWindowTestAccess::refresh(*view);
        CHECK(NativeReceiveWindowTestAccess::saved(*view));
        CHECK(view->receiveDestination().isEmpty());
        CHECK(NativeReceiveWindowTestAccess::noForcedDestination(*view));
    }
    std::cout << "PASS: pending handshake destination isolation state=" << static_cast<int>(pending)
              << " readyBeforeReturn=" << readyBeforeReturn << " savedDestination=" << hasDestination << '\n';
}
static void testWorkerDrain(const QString& root, bool destroyOwner) {
    QWidget window; NativeConnectionCoordinator coordinator(window,nullptr,root+"/identity");
    auto* view=coordinator.dialog(); pump([&] { return !view->preparing(); });
    auto owner=std::make_unique<QObject>(); int completions=0;
    QString error; const auto generation=coordinator.requestSetupReceive(owner.get(),root+"/staging",
        [&](quint64,const QString&,const QVector<NativeTaskRecord>&,bool) { ++completions; },&error); CHECK(generation);
    const QString destination=view->receiveDestination();
    QPointer<NativeSession> session=NativeReceiveWindowTestAccess::receive(*view,destination);
    CHECK(session && session->receive_worker_active());
    view->setReceiveDestination(root+"/forbidden-switch");
    CHECK(view->receiveDestination()==destination && session->receive_worker_active());
    if (destroyOwner) owner.reset(); else coordinator.cancelSetupReceive(owner.get(),generation);
    CHECK(coordinator.activeReceiveGeneration()==generation && session);
    CHECK(view->receiveDestination()==destination);
    QObject another;
    CHECK(coordinator.requestSetupReceive(&another,root+"/other",[](auto,auto,auto,auto){},&error)==0);
    pump([&] { return coordinator.activeReceiveGeneration()==0; });
    CHECK(!session && completions==0);
    CHECK(!QFileInfo::exists(root+"/forbidden-switch/.stsync"));
    std::cout<<"PASS: "<<(destroyOwner?"owner destruction":"explicit cancellation")
        <<" drains real receive worker before scope release; no stale callback\n";
}
static void testSetupImport(const QString& root, int mode) {
    CHECK(QDir().mkpath(root));
    MainWindow window(nullptr,root+"/profile.json"); window.show();
    auto* coordinator=window.connectionCoordinator(); auto* view=coordinator->dialog();
    QApplication::processEvents(); pump([&] { return !view->preparing(); });
    SetupDialog setup(&window); setup.setConnectionCoordinator(coordinator);
    setup.selectBranch(SetupDialog::kPeer); setup.setFolderPath(root+"/target"); setup.show();
    setup.beginDetection(); const auto generation=coordinator->activeReceiveGeneration(); CHECK(generation);
    const auto staging=view->receiveDestination();
    NativeReceiveWindowTestAccess::importReceipt(*view,staging,"server.js","console.log('fixture');",mode==1);
    NativeReceiveWindowTestAccess::importReceipt(*view,staging,"package.json",R"({"name":"sillytavern","version":"1.19.0"})",false);
    NativeReceiveWindowTestAccess::importReceipt(*view,staging,"package-lock.json",R"({"name":"sillytavern","lockfileVersion":3})",false);
    NativeReceiveWindowTestAccess::importReceipt(*view,staging,"default/config.yaml","port: 8000\n",false);
    if(mode==2) write(root+"/target/sentinel.txt","preserve");
    view->finishReceiveLease(generation,false);
    pump([&] { return coordinator->activeReceiveGeneration()==0; });
    if(mode==0) {
        CHECK(QFileInfo::exists(root+"/target/server.js"));
        pump([&] { return !setup.detectionScanning(); });
        CHECK(setup.candidateCount()>0 && !setup.profileSaved());
    } else {
        CHECK(setup.hasFieldError()); CHECK(!QFileInfo::exists(root+"/target/server.js"));
        if(mode==2) { QFile file(root+"/target/sentinel.txt"); CHECK(file.open(QIODevice::ReadOnly)); CHECK(file.readAll()=="preserve"); }
    }
    CHECK(QFileInfo::exists(staging+"/server.js"));
    setup.reject();
    std::cout<<"PASS: setup asynchronous import mode="<<mode<<" (valid, corrupt digest, destination changed)\n";
}
int main(int argc,char** argv) {
    try {
        QTemporaryDir root; CHECK(root.isValid());
        qputenv("STSYNC_SETTINGS_FILE",(root.path()+"/settings.ini").toUtf8());
        qputenv("STSYNC_RUN_STORE_DIR",(root.path()+"/run").toUtf8());
        qputenv("STSYNC_NATIVE_IDENTITY_FILE",(root.path()+"/main-identity").toUtf8());
        qputenv("STSYNC_DATA_DIR",(root.path()+"/data").toUtf8());
        verification::enable_offline();
        QApplication app(argc,argv); app.setQuitOnLastWindowClosed(false);
        testSingleView(root.path());
        testLeaseLifecycle(root.path()+"/lease");
        for (const auto state : {NativeSession::State::Connecting, NativeSession::State::AwaitingConfirmation})
            for (const bool ready : {false, true})
                for (const bool saved : {false, true})
                    testPendingHandshake(root.path()+"/pending-"+QString::number(static_cast<int>(state))+
                        "-"+QString::number(ready)+"-"+QString::number(saved), state, ready, saved);
        testWorkerDrain(root.path()+"/cancel",false);
        testWorkerDrain(root.path()+"/destroy",true);
        for(int mode=0;mode<3;++mode) testSetupImport(root.path()+"/import-"+QString::number(mode),mode);
        return 0;
    } catch(const std::exception& error) { std::cerr<<error.what()<<'\n'; return 1; }
}
