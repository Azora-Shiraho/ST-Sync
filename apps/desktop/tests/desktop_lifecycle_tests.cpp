#include "app/desktop_lifecycle.hpp"
#include "app/single_instance.hpp"
#include "runtime/app_state_paths.hpp"
#include "test_harness_helpers.hpp"

#include <QApplication>
#include <QAbstractButton>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocalSocket>
#include <QLockFile>
#include <QMessageBox>
#include <QImage>
#include <QPixmap>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTextStream>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace stsync::desktop;
#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Lifecycle test failed: " #condition); } while (false)

static void pump(const std::function<bool()>& done) {
    QElapsedTimer timer; timer.start();
    while (!done() && timer.elapsed() < 5000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(done());
}
static void append(const QString& path) {
    QFile file(path); CHECK(file.open(QIODevice::Append)); file.write("activated\n");
}
static QByteArray contents(const QString& path) {
    QFile file(path); if (!file.open(QIODevice::ReadOnly)) return {}; return file.readAll();
}
static std::unique_ptr<QProcess> launch(const QStringList& args) {
    auto process = std::make_unique<QProcess>();
    process->start(QCoreApplication::applicationFilePath(), args);
    CHECK(process->waitForStarted());
    return process;
}
static int result(QProcess& process) {
    CHECK(process.waitForFinished(10000));
    CHECK(process.exitStatus() == QProcess::NormalExit);
    return process.exitCode();
}
static void ready(QProcess& process) {
    QElapsedTimer timer; timer.start(); QByteArray bytes;
    const auto primary = [&] {
        return test_harness::contains_complete_line(
            std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())), "primary");
    };
    while (!primary() && timer.elapsed() < 5000) {
        process.waitForReadyRead(100); bytes += process.readAllStandardOutput();
    }
    if (!primary()) {
        std::cerr << "owner readiness stdout_hex=" << bytes.toHex(' ').constData()
                  << " stderr=" << process.readAllStandardError().constData()
                  << " state=" << static_cast<int>(process.state())
                  << " error=" << process.errorString().toStdString()
                  << " exit=" << process.exitCode() << '\n';
    }
    CHECK(primary());
}
static void checkStatePaths(const QString& root) {
    const auto run = [](const QString& value, bool present, int expected) {
        QProcess child;
        auto environment = QProcessEnvironment::systemEnvironment();
        if (present) environment.insert("STSYNC_APP_STATE_DIR", value);
        else environment.remove("STSYNC_APP_STATE_DIR");
        child.setProcessEnvironment(environment);
        child.start(QCoreApplication::applicationFilePath(), {"--state-path-child"});
        CHECK(child.waitForStarted());
        CHECK(result(child) == expected);
        return QString::fromUtf8(child.readAllStandardOutput()).trimmed();
    };
    const QString isolated = root + "/isolated";
    CHECK(run(isolated, true, 0) == isolated + "/desktop-instance");
    CHECK(!QFileInfo::exists(isolated));
    CHECK(run("relative-state", true, 1).isEmpty());
    CHECK(run(QString(), true, 1).isEmpty());
    QFile file(root + "/state-file");
    CHECK(file.open(QIODevice::WriteOnly)); file.close();
    CHECK(run(file.fileName(), true, 1).isEmpty());
    CHECK(!run(QString(), false, 0).isEmpty());
    std::cout << "PASS: explicit state root, invalid-root refusal, default path without writes\n";
}
static void checkInstances(const QString& root) {
    const QString path = root + "/single";
    auto owner = launch({"--owner", path}); ready(*owner);
    std::vector<std::unique_ptr<QProcess>> peers;
    for (int i=0; i<6; ++i) peers.push_back(launch({"--secondary", path}));
    for (auto& peer : peers) CHECK(result(*peer) == 10);
    CHECK(contents(path + "/activated").count('\n') == 6);
    {
        SingleInstance local(path + "/../single"); QString error;
        CHECK(local.start(&error, 1000) == SingleInstance::Result::Activated);
        CHECK(error.isEmpty());
        QLocalSocket invalid;
        invalid.connectToServer(local.serverName()); CHECK(invalid.waitForConnected());
        invalid.write("shutdown\n"); invalid.flush(); invalid.waitForReadyRead(200);
        CHECK(invalid.readAll().isEmpty());
    }
    CHECK(owner->state() == QProcess::Running);
    CHECK(contents(path + "/activated").count('\n') == 7);
    owner->kill(); CHECK(owner->waitForFinished());
    // Abrupt termination leaves the lock/socket. The new owner must recover it.
    owner = launch({"--owner", path}); ready(*owner);
    auto peer = launch({"--secondary", path}); CHECK(result(*peer) == 10);
    owner->terminate(); CHECK(owner->waitForFinished());
    {
        SingleInstance local(path); QString error;
        CHECK(local.start(&error) == SingleInstance::Result::Primary);
        CHECK(local.start(&error) == SingleInstance::Result::Failed);
    }
    {
        // A live owner that has not yet started its IPC endpoint is not stale.
        QLockFile locked(path + "/owner.lock"); locked.setStaleLockTime(0); CHECK(locked.tryLock());
        auto blocked = launch({"--secondary", path}); CHECK(result(*blocked) == 12);
        CHECK(locked.isLocked());
    }
    {
        QFile file(root + "/not-a-directory"); CHECK(file.open(QIODevice::WriteOnly)); file.close();
        SingleInstance denied(file.fileName()); QString error;
        CHECK(denied.start(&error) == SingleInstance::Result::Failed); CHECK(!error.isEmpty());
    }
    {
        const QString coldRoot = root + "/cold";
        std::vector<std::unique_ptr<QProcess>> cold;
        for (int i=0; i<6; ++i) cold.push_back(launch({"--owner", coldRoot}));
        QElapsedTimer timer; timer.start();
        while (timer.elapsed() < 5000) {
            int live = 0;
            for (auto& contender : cold) {
                contender->waitForFinished(10);
                if (contender->state() != QProcess::NotRunning) ++live;
            }
            if (live == 1) break;
        }
        int owners = 0;
        for (auto& contender : cold) {
            if (contender->state() == QProcess::NotRunning) CHECK(contender->exitCode() == 10);
            else { ++owners; ready(*contender); contender->kill(); CHECK(contender->waitForFinished()); }
        }
        CHECK(owners == 1);
        CHECK(contents(coldRoot + "/activated").count('\n') == 5);
    }
#ifndef Q_OS_WIN
    {
        const QString guardedRoot = root + "/guarded"; CHECK(QDir().mkpath(guardedRoot));
        const QString hash = QString::fromLatin1(QCryptographicHash::hash(
            QFileInfo(guardedRoot).canonicalFilePath().toUtf8(), QCryptographicHash::Sha256).toHex().left(32));
        const QString ipc = "/tmp/stsync-desktop-" + hash;
        const QString untouched = root + "/untouched"; CHECK(QDir().mkpath(untouched));
        CHECK(QFile::link(untouched, ipc));
        SingleInstance protectedOwner(guardedRoot); QString error;
        CHECK(protectedOwner.start(&error) == SingleInstance::Result::Failed);
        CHECK(!error.isEmpty()); CHECK(QFileInfo(ipc).isSymLink()); CHECK(QFile::remove(ipc));
    }
#endif
    std::cout << "PASS: cold-start race, symlink rejection, parallel/repeated launch, canonical path, rejected IPC, crashed owner, live owner without IPC, invalid root\n";
}

class Window final : public QWidget {
public:
    int closes = 0;
    bool accept = false;
protected:
    void closeEvent(QCloseEvent* event) override { ++closes; if (accept) event->accept(); else event->ignore(); }
};
static QMessageBox* confirmation(Window& window) {
    auto* box = window.findChild<QMessageBox*>(QStringLiteral("desktopExitConfirmation"));
    CHECK(box); return box;
}
static void choose(QMessageBox* box, bool exit) {
    for (auto* button : box->buttons()) {
        if (box->buttonRole(button) == (exit ? QMessageBox::AcceptRole : QMessageBox::RejectRole)) {
            button->click(); return;
        }
    }
    CHECK(false);
}
static void checkLifecycle(bool trayAvailable) {
    Window window;
    bool available = trayAvailable;
    DesktopLifecycle lifecycle(window, nullptr, [&available] { return available; });
    CHECK(!window.windowIcon().isNull());
    CHECK(QApplication::windowIcon().cacheKey() == window.windowIcon().cacheKey());
    for (const int size : {16, 20, 24, 32, 40, 48, 64, 96, 128, 256, 512}) {
        const QImage resource(QStringLiteral(":/stsync/icons/stsync-%1.png").arg(size));
        CHECK(!resource.isNull() && resource.size() == QSize(size, size));
        CHECK(resource.pixelColor(size / 2, size / 2) == QColor(245, 241, 232));
        CHECK(resource.pixelColor(0, 0).alpha() == 0);
        CHECK(window.windowIcon().availableSizes().contains(QSize(size, size)));
        const auto rendered = window.windowIcon().pixmap(QSize(size, size), 1.0).toImage();
        CHECK(rendered.size() == QSize(size, size));
        CHECK(rendered.pixelColor(size / 2, size / 2) == QColor(245, 241, 232));
    }
    int shutdowns = 0;
    QObject::connect(&lifecycle, &DesktopLifecycle::shutdownRequested, &window, [&] { ++shutdowns; window.close(); });
    window.show();
    int ticks = 0; QTimer heartbeat; heartbeat.setInterval(1);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++ticks; }); heartbeat.start();
    CHECK(!window.close());
    CHECK(window.closes == 0);
    if (trayAvailable) {
        CHECK(!window.isVisible());
        pump([&] { return ticks > 3; });
        available = false;
        pump([&] { return window.isVisible(); });
        available = true;
        CHECK(!window.close()); CHECK(!window.isVisible());
        lifecycle.showWindow(); CHECK(window.isVisible());
        window.showMinimized(); lifecycle.showWindow(); CHECK(!window.isMinimized());
    } else {
        CHECK(window.isVisible());
        pump([&] { return window.findChild<QMessageBox*>("desktopExitConfirmation") != nullptr; });
        choose(confirmation(window), false);
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        CHECK(window.isVisible() && shutdowns == 0 && !lifecycle.exitPending());
    }
    // Native Quit is routed through the same explicit, cancellable exit flow.
    QEvent quit(QEvent::Quit); QApplication::sendEvent(qApp, &quit);
    pump([&] { return window.findChild<QMessageBox*>("desktopExitConfirmation") != nullptr; });
    auto* first = confirmation(window); lifecycle.requestExit(); CHECK(first == confirmation(window));
    choose(first, false); QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    CHECK(shutdowns == 0 && !lifecycle.exitPending());
    lifecycle.requestExit(); choose(confirmation(window), true);
    pump([&] { return shutdowns == 1; });
    CHECK(lifecycle.exitPending() && window.closes == 1 && window.isVisible() && !window.isEnabled());
    // A controller can drain asynchronously and retry close without hiding.
    window.accept = true; CHECK(window.close()); CHECK(window.closes == 2);
    lifecycle.exitRejected(); CHECK(!lifecycle.exitPending() && window.isVisible() && window.isEnabled());
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    // Do not dismiss a pending operation or start shutdown behind its modal UI.
    QDialog operation(&window); operation.setModal(true); operation.show();
    QApplication::processEvents(); lifecycle.requestExit();
    CHECK(shutdowns == 1 && !lifecycle.exitPending()); CHECK(operation.isVisible());
    operation.close();
    bool finished = false;
    QObject::connect(&lifecycle, &DesktopLifecycle::shutdownFinished, [&] { finished = true; });
    lifecycle.exitFinished(); CHECK(finished);
    std::cout << "PASS: " << (trayAvailable ? "tray" : "no tray")
        << " close, background work, restore, native quit, cancel/repeated exit, asynchronous drain/reject, modal protection\n";
}

int main(int argc, char** argv) {
    try {
        QApplication app(argc, argv); app.setQuitOnLastWindowClosed(false);
        if (argc == 2 && QString::fromLocal8Bit(argv[1]) == "--state-path-child") {
            QTextStream(stdout) << SingleInstance::defaultStateDirectory() << Qt::endl;
            return 0;
        }
        if (argc == 2 && QString::fromLocal8Bit(argv[1]) == "--state-paths") {
            QTemporaryDir root; CHECK(root.isValid());
            checkStatePaths(root.path());
            return 0;
        }
        if (argc == 3) {
            SingleInstance instance(QString::fromLocal8Bit(argv[2]));
            QObject::connect(&instance, &SingleInstance::activationRequested, [&] { append(QString::fromLocal8Bit(argv[2]) + "/activated"); });
            QString error; const auto status = instance.start(&error, 750);
            if (status == SingleInstance::Result::Activated) return 10;
            if (status == SingleInstance::Result::Failed) { QTextStream(stderr) << error << '\n'; return 12; }
            if (QString::fromLocal8Bit(argv[1]) != "--owner") return 11;
            QTextStream(stdout) << "primary\n" << Qt::flush;
            QTimer::singleShot(30000, &app, [] { QCoreApplication::exit(14); });
            return app.exec();
        }
        QTemporaryDir root; CHECK(root.isValid());
        const bool ipcOnly = argc == 2 && QString::fromLocal8Bit(argv[1]) == "--ipc-only";
        if (ipcOnly) {
            if (qEnvironmentVariableIsSet("STSYNC_TEST_SKIP_LOCAL_IPC")) {
                std::cout << "SKIP: local sockets unavailable in this test environment\n";
                return 77;
            }
            checkInstances(root.path());
        } else {
            checkLifecycle(true); checkLifecycle(false);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
