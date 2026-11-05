#include "main_window.hpp"
#include "app/desktop_lifecycle.hpp"
#include "runtime/verification_policy.hpp"
#include <QApplication>
#include <QAbstractButton>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#if defined(__APPLE__)
#include "runtime/managed_process_probe.hpp"
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace stsync::desktop;
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Shutdown window test failed: " #condition); } while (false)
static void pump(const std::function<bool()>& done) {
    QElapsedTimer clock; clock.start();
    while (!done() && clock.elapsed() < 10000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(done());
}
namespace stsync::desktop {
// Models runner completion facts only. No process handles, ports or user state
// are used; platform stop/kill behavior is deliberately not claimed by this test.
struct ManagedSourcePauseTestAccess {
    struct SimulatedProcess : ProcessHandle {
        bool is_running() override { return true; }
        int exit_code() const override { return 0; }
        bool request_stop(std::uint32_t) override { return false; }
        bool force_stop() override { return false; }
    };
    static void pending(TavernRunner& runner) {
        runner.m_asyncBusy = true;
        TavernStatus status; status.process_live = status.process_managed = true;
        status.state = InstanceState::kRunning;
        runner.m_cachedStatus = status;
    }
#if defined(__APPLE__)
    static std::shared_ptr<ProcessHandle> ownedHandle(const TavernRunner& runner) { return runner.m_process; }
#endif
    static bool stopQueued(TavernRunner& runner) { return runner.m_queuedStop; }
    static void complete(TavernRunner& runner, bool failed) {
        runner.m_asyncBusy = runner.m_queuedStop = runner.m_stopping = false;
        runner.m_intent.intent = RunIntent::kStopped;
        runner.m_process = failed ? std::make_shared<SimulatedProcess>() : nullptr;
        TavernStatus status; status.process_live = status.process_managed = failed;
        status.state = failed ? InstanceState::kFaulted : InstanceState::kStopped;
        runner.m_cachedStatus = status;
        emit runner.operation_finished(QStringLiteral("stop"), failed ? QStringLiteral("injected stop failure") : QString());
    }
};
}
static void checkSync(const QString& root) {
    MainWindow window(nullptr, root + "/profile-sync.json"); window.show();
    int accepted = 0; QObject::connect(&window, &MainWindow::shutdownAccepted, [&] { ++accepted; });
    const QString space = root + "/preview-close";
    CHECK(QDir().mkpath(space + "/local") && QDir().mkpath(space + "/peer"));
    window.syncController()->set_data_space(space);
    SyncPreviewRequest request; request.mappingId = "preview-close-map"; request.devicePair = "close-pair";
    request.sourceRoot = space + "/local"; request.targetRoot = space + "/peer";
    request.dataSpaceRoot = space; request.skipPeer = true;
    request.mappingRange.mapping_id = "preview-close-map"; request.mappingRange.source_relative = "local";
    window.syncController()->start_preview(request); CHECK(window.syncController()->busy());
    CHECK(!window.close()); CHECK(accepted == 0 && window.syncController()->cancel_requested());
    pump([&] { return accepted == 1; }); CHECK(!window.syncController()->busy());
    std::cout << "PASS real MainWindow: sync cancels and drains before close\n";
}
static void checkSyncPreflight(const QString& root, bool duringHash) {
    const QString space = root + (duringHash ? "/preflight-hash" : "/preflight-start");
    const QString local = space + "/local", peer = space + "/peer";
    CHECK(QDir().mkpath(local) && QDir().mkpath(peer));
    { QFile file(local + "/large.bin"); CHECK(file.open(QIODevice::WriteOnly));
      CHECK(file.write(QByteArray(24 * 1024 * 1024, 'p')) == 24 * 1024 * 1024); }
    MainWindow window(nullptr, space + "/profile.json"); window.show();
    auto* controller = window.syncController(); controller->set_data_space(space);
    SyncPreviewRequest preview; preview.mappingId = "close-map"; preview.devicePair = "close-pair";
    preview.sourceRoot = local; preview.targetRoot = peer; preview.dataSpaceRoot = space;
    preview.mappingRange.mapping_id = "close-map"; preview.mappingRange.source_relative = "local";
    controller->start_preview(preview); pump([&] { return !controller->busy(); });
    CHECK(controller->has_preview() && controller->preview_problems().isEmpty());
    SyncExecuteRequest execution; execution.mappingId = preview.mappingId; execution.devicePair = preview.devicePair;
    execution.sourceRoot = local; execution.targetRoot = peer; execution.dataSpaceRoot = space;
    execution.taskId = "close-preflight"; execution.previewRevision = controller->preview_revision();
    for (const auto& record : controller->preview_records()) execution.decisions.push_back(record);
    int accepted = 0; bool closeRequested = false, resultPublished = false;
    QObject::connect(&window, &MainWindow::shutdownAccepted, [&] {
        CHECK(resultPublished && !controller->busy()); ++accepted;
    });
    const auto requestClose = [&] {
        if (closeRequested) return;
        closeRequested = true;
        CHECK(controller->busy() && !window.close());
        CHECK(controller->cancel_requested() && accepted == 0);
    };
    if (duringHash) QObject::connect(controller, &SyncController::executionVerificationProgress,
        &window, [&](int, int, const QString&) { requestClose(); });
    else QObject::connect(controller, &SyncController::executionStarted, &window, requestClose);
    QObject::connect(controller, &SyncController::executionFinished, &window,
        [&](const SyncExecuteSummary& summary) {
            CHECK(controller->busy() && accepted == 0 && summary.cancelled);
            resultPublished = true;
        });
    controller->start_execution(execution);
    pump([&] { return accepted == 1; });
    CHECK(closeRequested && resultPublished && !controller->busy());
    CHECK(QDir(peer).isEmpty());
    CHECK(!std::filesystem::exists(BaselineStore(path_from_utf8(space.toStdString())).directory()));
    std::cout << "PASS real MainWindow: execution preflight " << (duringHash ? "hash" : "start")
              << " cancels, publishes result while busy, then drains before close without writes\n";
}
static void checkTaskAndModal(const QString& root) {
    MainWindow window(nullptr, root + "/profile-task.json"); window.show();
    int accepted = 0, blocked = 0;
    QObject::connect(&window, &MainWindow::shutdownAccepted, [&] { ++accepted; });
    QObject::connect(&window, &MainWindow::shutdownBlocked, [&] { ++blocked; });
    CHECK(window.taskController()->reserve_external("fixture-task"));
    CHECK(!window.close()); CHECK(window.taskController()->cancel_requested() && accepted == 0);
    QDialog operation(&window); operation.setModal(true); operation.show();
    TaskController::Outcome outcome; outcome.cancelled = true;
    window.taskController()->finish_external("fixture-task", outcome);
    pump([&] { return blocked == 1; }); CHECK(window.isVisible() && accepted == 0);
    operation.close(); QApplication::processEvents();
    CHECK(window.taskController()->reserve_external("new-task"));
    window.taskController()->finish_external("new-task", outcome);
    QApplication::processEvents(); CHECK(window.isVisible() && accepted == 0);
    CHECK(window.close()); CHECK(accepted == 1);
    std::cout << "PASS real MainWindow: task drain, late-modal rejection, stale callback invalidation, retry\n";
}
static void checkInstall(const QString& root) {
    MainWindow window(nullptr, root + "/profile-install.json"); window.show();
    int accepted = 0, blocked = 0;
    QObject::connect(&window, &MainWindow::shutdownAccepted, [&] { ++accepted; });
    QObject::connect(&window, &MainWindow::shutdownBlocked, [&] { ++blocked; });
    InstallRequest request; request.source = InstallSource::kExistingDirectory;
    request.instance_id = "exit-fixture"; request.instance_directory = path_from_utf8((root + "/empty-source").toStdString());
    request.data_space_root = path_from_utf8(root.toStdString()); request.entry_relative_path = "server.js";
    CHECK(window.installController()->start(request)); CHECK(!window.close());
    QDialog operation(&window); operation.setModal(true); operation.show();
    pump([&] { return blocked == 1; }); CHECK(!window.installController()->running() && accepted == 0);
    operation.close(); QApplication::processEvents();
    CHECK(window.installController()->start(request));
    pump([&] { return !window.installController()->running(); });
    QApplication::processEvents(); CHECK(window.isVisible() && accepted == 0);
    CHECK(window.close()); CHECK(accepted == 1);
    std::cout << "PASS real MainWindow: install drain, aborted exit and later install do not close the window\n";
}
static void checkRunnerFacts(const QString& root) {
    MainWindow window(nullptr, root + "/profile-runner.json"); window.show();
    int accepted = 0, blocked = 0;
    QObject::connect(&window, &MainWindow::shutdownAccepted, [&] { ++accepted; });
    QObject::connect(&window, &MainWindow::shutdownBlocked, [&] { ++blocked; });
    ManagedSourcePauseTestAccess::pending(*window.tavernRunner());
    CHECK(!window.close()); CHECK(ManagedSourcePauseTestAccess::stopQueued(*window.tavernRunner()));
    ManagedSourcePauseTestAccess::complete(*window.tavernRunner(), true);
    CHECK(blocked == 1 && accepted == 0 && window.isVisible());
    if (auto* error = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) error->accept();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    ManagedSourcePauseTestAccess::pending(*window.tavernRunner());
    CHECK(!window.close()); CHECK(ManagedSourcePauseTestAccess::stopQueued(*window.tavernRunner()));
    ManagedSourcePauseTestAccess::complete(*window.tavernRunner(), false);
    pump([&] { return accepted == 1; });
    std::cout << "PASS real MainWindow: modeled stop failure retains window and permits retry (no platform process claim)\n";
}
#if defined(__APPLE__)
// Owns only the synthetic /bin/sleep launched below. On failure, destroying the
// window first joins the runner worker. Never kill, waitpid or inspect the shared
// ProcessHandle concurrently with the worker's stop operation.
struct OwnedRunnerExitFixture {
    std::unique_ptr<MainWindow> window;
    std::shared_ptr<ProcessHandle> handle;
    explicit OwnedRunnerExitFixture(const QString& root)
        : window(std::make_unique<MainWindow>(nullptr,root+"/unused-profile.json")) {}
    ~OwnedRunnerExitFixture() {
        if(!handle && window) handle=ManagedSourcePauseTestAccess::ownedHandle(*window->tavernRunner());
        window.reset(); // TavernRunner's lifetime fence joins any active worker.
        if(!handle) return;
        const auto pid=static_cast<pid_t>(handle->child().identity.pid);
        if(pid<=0) return;
        // We may signal only this still-unreaped direct child, never a reused PID.
        int status=0; pid_t result;
        do { result=waitpid(pid,&status,WNOHANG); } while(result<0 && errno==EINTR);
        if(result==0) {
            kill(pid,SIGKILL);
            QElapsedTimer deadline; deadline.start();
            do {
                result=waitpid(pid,&status,WNOHANG);
                if(result==pid || (result<0 && errno==ECHILD)) return;
                QThread::msleep(5);
            } while(deadline.elapsed()<2000);
            std::cerr << "FAIL native owned-child cleanup did not reap within 2 seconds\n";
        }
    }
};
static void checkMacOwnedRunnerExit(const QString& root) {
    CHECK(!verification::is_offline());
    int accepted=0; QElapsedTimer total; total.start();
    OwnedRunnerExitFixture fixture(root); auto& window=*fixture.window;
    // Suppress the initial TavernPage's queued refresh before direct runner setup.
    window.showPageByKey("settings"); QApplication::processEvents();
    auto* runner=window.tavernRunner(); CHECK(!runner->busy());
    TavernLaunchSpec spec; spec.instance_id="macos-owned-exit-fixture";
    spec.instance_directory=path_from_utf8(root.toStdString()); spec.executable="/bin/sleep";
    spec.arguments={"20"}; spec.entry_relative_path="sleep-fixture";
    spec.data_directory.clear(); spec.port=0;
    runner->set_spec(spec,true);
    const auto error=runner->start(false); // Only this synthetic, bounded child.
    fixture.handle=ManagedSourcePauseTestAccess::ownedHandle(*runner);
    CHECK(error.isEmpty() && fixture.handle);
    const auto identity=fixture.handle->child().identity;
    CHECK(identity.platform=="macos" && identity.pid!=0 && identity.creation_time_ticks!=0);
    CHECK(probe_managed_process(identity)==ManagedProcessState::MatchingLive);
    CHECK(fixture.handle->is_running()); CHECK(window.profile().data_space_root.empty());
    QObject::connect(&window,&MainWindow::shutdownAccepted,&window,[&] { ++accepted; });
    window.show(); CHECK(!window.close()); CHECK(accepted==0);
    // Production's graceful stop is bounded at 8s. Stop waiting before that
    // bound so failure cleanup can join it and reap within roughly 12s total.
    while((accepted!=1 || runner->busy()) && total.elapsed()<10000) {
        QApplication::processEvents(); QThread::msleep(2);
    }
    CHECK(accepted==1 && !runner->busy());
    CHECK(probe_managed_process(identity)==ManagedProcessState::ProvenGone);
    CHECK(!fixture.handle->is_running());
    int status=0; errno=0;
    const auto waited=waitpid(static_cast<pid_t>(identity.pid),&status,WNOHANG);
    CHECK(waited==-1 && errno==ECHILD);
    CHECK(!QFileInfo::exists(root+"/unused-profile.json"));
    std::cout << "PASS native macOS MainWindow exit: owned /bin/sleep drained, shutdown accepted, child reaped\n";
}
#endif
int main(int argc, char** argv) {
    try {
        const bool nativeOwnedExit=argc==2 && std::string(argv[1])=="--macos-owned-runner-exit";
#if !defined(__APPLE__)
        if(nativeOwnedExit) { std::cerr << "Native macOS owned-child exit requires macOS.\n"; return 77; }
#endif
        QTemporaryDir root; CHECK(root.isValid());
        qputenv("STSYNC_SETTINGS_FILE", (root.path()+"/settings.ini").toUtf8());
        qputenv("STSYNC_NATIVE_IDENTITY_FILE", (root.path()+"/identity").toUtf8());
        qputenv("STSYNC_RUN_STORE_DIR", (root.path()+"/run").toUtf8());
        if(!nativeOwnedExit) verification::enable_offline();
#if defined(__APPLE__)
        if(nativeOwnedExit) {
            for(const char* name : {"HOME","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_CACHE_HOME"}) {
                const auto path=root.path()+"/"+name; CHECK(QDir().mkpath(path)); qputenv(name,path.toUtf8());
            }
            qputenv("STSYNC_DATA_DIR",(root.path()+"/data").toUtf8());
        }
#endif
        QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false);
#if defined(__APPLE__)
        if(nativeOwnedExit) { checkMacOwnedRunnerExit(root.path()); return 0; }
#endif
        checkSync(root.path()); checkSyncPreflight(root.path(), false); checkSyncPreflight(root.path(), true);
        checkTaskAndModal(root.path()); checkInstall(root.path()); checkRunnerFacts(root.path());
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
