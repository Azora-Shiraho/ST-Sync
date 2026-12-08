// ST-Sync desktop entry point.
//
// The window is created in code (no .ui files, no QML). The command line exists
// so the evidence run can open a specific page, theme and preview data set, and
// so the interactive check run can execute without a human at the keyboard.

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFile>
#include <QFileInfo>
#include <QScreen>
#include <QStyleFactory>
#include <QTextStream>
#include <QTimer>
#include <QStringList>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <memory>
#include <QLabel>
#include <QMessageBox>
#include <QAbstractButton>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "app/install_verification.hpp"
#include "app/single_instance.hpp"
#include "app/desktop_lifecycle.hpp"
#include "app/icons.hpp"
#include "app/run_verification.hpp"
#include "app/self_check.hpp"
#include "app/navigation_profile.hpp"
#include "app/settings.hpp"
#include "app/theme.hpp"
#include "engine/toolchain.hpp"
#include "main_window.hpp"
#include "onboarding/setup_dialog.hpp"
#include "pages/native_deployment_dialog.hpp"
#include "runtime/native_task_store.hpp"
#include "runtime/verification_policy.hpp"

using stsync::desktop::AppSettings;
using stsync::desktop::MainWindow;
using stsync::desktop::MotionOverride;
using stsync::desktop::NativeDeploymentDialog;
using stsync::desktop::NativeTaskStore;
using stsync::desktop::SelfCheckReport;
using stsync::desktop::Theme;
using stsync::desktop::ThemeMode;

namespace {

void configure_bundled_runtime() {
#ifdef Q_OS_WIN
    const QString runtime = QDir(QCoreApplication::applicationDirPath()).filePath(
        QStringLiteral("runtime"));
    const QStringList bundled = {
        QDir(runtime).filePath(QStringLiteral("nodejs")),
        QDir(runtime).filePath(QStringLiteral("git/cmd")),
        QDir(runtime).filePath(QStringLiteral("git/mingw64/bin")),
        QDir(runtime).filePath(QStringLiteral("git/usr/bin")),
    };
    QStringList available;
    for (const QString& path : bundled) {
        if (QFileInfo(path).isDir()) available.push_back(QDir::toNativeSeparators(path));
    }
    if (!available.isEmpty()) {
        const QString current = qEnvironmentVariable("PATH");
        if (!current.isEmpty()) available.push_back(current);
        const std::wstring updated = available.join(QLatin1Char(';')).toStdWString();
        if (_wputenv_s(L"PATH", updated.c_str()) != 0)
            qFatal("Cannot configure bundled runtime PATH.");
    }
#endif
}

ThemeMode parseTheme(const QString& value, ThemeMode fallback) {
    if (value == QLatin1String("light")) {
        return ThemeMode::kLight;
    }
    if (value == QLatin1String("dark")) {
        return ThemeMode::kDark;
    }
    if (value == QLatin1String("system")) {
        return ThemeMode::kSystem;
    }
    return fallback;
}

MotionOverride parseMotion(const QString& value, MotionOverride fallback) {
    if (value == QLatin1String("on")) {
        return MotionOverride::kOn;
    }
    if (value == QLatin1String("off")) {
        return MotionOverride::kOff;
    }
    if (value == QLatin1String("system")) {
        return MotionOverride::kSystem;
    }
    return fallback;
}

bool saveWindowShot(QWidget& window, const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    // A modal dialog owns the interaction; the evidence run wants that window.
    QWidget* target = QApplication::activeModalWidget();
    if (target == nullptr) {
        target = QApplication::activeWindow();
    }
    if (target == nullptr) {
        target = &window;
    }
    QScreen* screen = target->screen() != nullptr ? target->screen()
                                                  : QGuiApplication::primaryScreen();
    QPixmap shot;
    if (screen != nullptr && target->winId() != 0) {
        // Captures the real top-level window including its frame.
        shot = screen->grabWindow(target->winId());
    }
    if (shot.isNull()) {
        shot = target->grab();
    }
    return shot.save(path);
}

}  // namespace

int main(int argc, char* argv[]) {
    auto application = stsync::desktop::makeNavigationApplication(argc, argv);
    QApplication& app = *application;
    configure_bundled_runtime();
    QApplication::setOrganizationName(QStringLiteral("ST-Sync"));
    QApplication::setApplicationName(QStringLiteral("ST-Sync Desktop"));
    QApplication::setApplicationVersion(QStringLiteral(STSYNC_DESKTOP_VERSION));
    if (QStyleFactory::keys().contains(QStringLiteral("Fusion"))) {
        app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("ST-Sync desktop shell (P0/P1 sample build)"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption themeOption(QStringLiteral("theme"),
                                         QStringLiteral("system | light | dark"),
                                         QStringLiteral("value"));
    const QCommandLineOption pageOption(QStringLiteral("page"),
                                        QStringLiteral("tavern | install | sync | settings | logs"),
                                        QStringLiteral("value"));
    const QCommandLineOption demoOption(QStringLiteral("demo"),
                                        QStringLiteral("Load the separate preview data set"));
    const QCommandLineOption onboardingOption(QStringLiteral("onboarding"),
                                              QStringLiteral("Open the first-run setup dialog"));
    const QCommandLineOption openConnectionOption(
        QStringLiteral("open-connection"),
        QStringLiteral("Open the native phone connection dialog (evidence run)"));
    const QCommandLineOption openReceiveOption(
        QStringLiteral("open-receive"),
        QStringLiteral("Open the receive-from-existing-service dialog (evidence run)"));
    const QCommandLineOption openDeploymentEvidenceOption(
        QStringLiteral("open-deployment-evidence"),
        QStringLiteral("Open the formal deployment dialog with an isolated received-task store"),
        QStringLiteral("identity-path"));
    const QCommandLineOption deploymentPeerOption(
        QStringLiteral("deployment-peer"),
        QStringLiteral("Paired device identity in the isolated task store"), QStringLiteral("id"));
    const QCommandLineOption deploymentStagingOption(
        QStringLiteral("deployment-staging"),
        QStringLiteral("Dedicated verified receive staging root"), QStringLiteral("path"));
    const QCommandLineOption openSetupOption(
        QStringLiteral("open-setup"),
        QStringLiteral("Show the first-run setup sheet without blocking (evidence run)"));
    const QCommandLineOption noOnboardingOption(
        QStringLiteral("no-onboarding"), QStringLiteral("Skip the first-run setup dialog"));
    const QCommandLineOption profileOption(QStringLiteral("profile"),
                                           QStringLiteral("Set the profile path"),
                                           QStringLiteral("path"));
    const QCommandLineOption profileFileOption(
        QStringLiteral("profile-file"),
        QStringLiteral("Directory profile file the window loads and writes"), QStringLiteral("path"));
    const QCommandLineOption scaleOption(QStringLiteral("scale"), QStringLiteral("Text scale"),
                                         QStringLiteral("value"));
    const QCommandLineOption motionOption(QStringLiteral("motion"),
                                          QStringLiteral("system | on | off"),
                                          QStringLiteral("value"));
    const QCommandLineOption windowSizeOption(
        QStringLiteral("window-size"), QStringLiteral("Window client size, e.g. 1024x680"),
        QStringLiteral("size"));
    const QCommandLineOption captureOption(QStringLiteral("capture"),
                                           QStringLiteral("Save a window screenshot"),
                                           QStringLiteral("path"));
    const QCommandLineOption captureDelayOption(QStringLiteral("capture-delay"),
                                                QStringLiteral("Delay before capture (ms)"),
                                                QStringLiteral("ms"));
    const QCommandLineOption exitAfterOption(QStringLiteral("exit-after"),
                                             QStringLiteral("Quit after N milliseconds"),
                                             QStringLiteral("ms"));
    const QCommandLineOption selfCheckOption(QStringLiteral("self-check"),
                                             QStringLiteral("Write interaction check results"),
                                             QStringLiteral("path"));
    const QCommandLineOption offlineRootOption(QStringLiteral("offline-self-check-root"),
        QStringLiteral("Run the non-network self-check in a fresh child of this absolute directory"),
        QStringLiteral("directory"));
    const QCommandLineOption offlineUiRootOption(QStringLiteral("offline-ui-root"),
        QStringLiteral("Inspect native UI in a fresh isolated directory with network/processes disabled"),
        QStringLiteral("directory"));
    const QCommandLineOption pairedSyncPreviewOption(QStringLiteral("paired-sync-preview"),
        QStringLiteral("Show the synthetic paired sync flow; requires --offline-ui-root"));
    const QCommandLineOption navigationProfileOption(QStringLiteral("navigation-profile"),
        QStringLiteral("Measure real native page switches; requires --offline-ui-root"), QStringLiteral("path"));
    const QCommandLineOption navigationLogStressOption(QStringLiteral("navigation-log-stress"),
        QStringLiteral("Include synthetic log notifications in offline navigation profiling"));
    const QCommandLineOption visualCheckOption(QStringLiteral("visual-check"),
        QStringLiteral("Capture native UI matrix and check control geometry"), QStringLiteral("directory"));
    const QCommandLineOption selectOption(QStringLiteral("select"),
                                          QStringLiteral("Select a diff row and open its detail"),
                                          QStringLiteral("row"));
    const QCommandLineOption tasksOption(QStringLiteral("tasks"),
                                         QStringLiteral("Add a preview task and expand the area"));
    const QCommandLineOption menuOption(QStringLiteral("menu"),
                                        QStringLiteral("Open the preview data menu"));
    const QCommandLineOption captureScreenOption(
        QStringLiteral("capture-screen"),
        QStringLiteral("Save a full-screen screenshot (includes popups)"), QStringLiteral("path"));
    const QCommandLineOption auditOption(
        QStringLiteral("audit-widgets"),
        QStringLiteral("Write a layout audit of squeezed or clipped widgets"),
        QStringLiteral("path"));
    // Local run verification: starts and stops a real instance and reports the
    // result, so DG2 has a repeatable entry instead of a manual session.
    const QCommandLineOption verifyRunOption(
        QStringLiteral("verify-run"),
        QStringLiteral("Run the local start/stop/recovery verification and write a report"),
        QStringLiteral("path"));
    const QCommandLineOption verifyInstanceOption(
        QStringLiteral("verify-instance"),
        QStringLiteral("Tavern directory the verification runs against"),
        QStringLiteral("path"));
    const QCommandLineOption verifyDataOption(
        QStringLiteral("verify-data"),
        QStringLiteral("User data directory the verification run may write to"),
        QStringLiteral("path"));
    const QCommandLineOption verifyPortOption(QStringLiteral("verify-port"),
                                              QStringLiteral("Service port for the verification"),
                                              QStringLiteral("port"));
    const QCommandLineOption verifyTimeoutOption(
        QStringLiteral("verify-service-timeout"),
        QStringLiteral("Milliseconds the verification waits for the service (default 300000, "
                       "which covers the frontend compile of a cold data directory)"),
        QStringLiteral("ms"));
    // Install verification: runs the DG7 install plan with a real checkout.
    const QCommandLineOption verifyInstallOption(
        QStringLiteral("verify-install"),
        QStringLiteral("Run the install verification and write a report"),
        QStringLiteral("path"));
    const QCommandLineOption verifyInstallRootOption(
        QStringLiteral("verify-install-root"),
        QStringLiteral("Dedicated directory the install verification writes to"),
        QStringLiteral("path"));
    const QCommandLineOption verifyMirrorOption(
        QStringLiteral("verify-mirror"),
        QStringLiteral("Download source used instead of the official repository"),
        QStringLiteral("url"));
    const QCommandLineOption verifyRegistryOption(
        QStringLiteral("verify-registry"),
        QStringLiteral("Package registry used by the dependency step"),
        QStringLiteral("url"));
    const QCommandLineOption verifyNoDependenciesOption(
        QStringLiteral("verify-skip-dependencies"),
        QStringLiteral("Skip the dependency step of the install verification"));
    // Component inventory: read-only scan of a tavern directory or of a fixture
    // directory that holds component checkouts.
    const QCommandLineOption verifyPluginsOption(
        QStringLiteral("verify-plugins"),
        QStringLiteral("Run the component inventory and write a report"),
        QStringLiteral("path"));
    const QCommandLineOption verifyPluginsRootOption(
        QStringLiteral("verify-plugins-root"),
        QStringLiteral("Directory to inventory; defaults to the directory given by "
                       "--verify-plugins"), QStringLiteral("path"));
    const QCommandLineOption verifyPluginsFixtureOption(
        QStringLiteral("verify-plugins-fixture"),
        QStringLiteral("Treat the directory as a fixture directory of component checkouts "
                       "instead of a tavern directory"));
    parser.addOptions({themeOption, pageOption, demoOption, onboardingOption, noOnboardingOption,
                       profileOption, profileFileOption, scaleOption, motionOption, windowSizeOption,
                       captureOption,
                       captureDelayOption, exitAfterOption, selfCheckOption, offlineRootOption, offlineUiRootOption, pairedSyncPreviewOption, navigationProfileOption, navigationLogStressOption, visualCheckOption,
                       openConnectionOption, openReceiveOption, openSetupOption, selectOption,
                       openDeploymentEvidenceOption, deploymentPeerOption, deploymentStagingOption,
                       tasksOption, menuOption, captureScreenOption, auditOption, verifyRunOption,
                       verifyInstanceOption, verifyDataOption, verifyPortOption,
                       verifyTimeoutOption, verifyInstallOption, verifyInstallRootOption,
                       verifyMirrorOption, verifyRegistryOption, verifyNoDependenciesOption,
                       verifyPluginsOption, verifyPluginsRootOption, verifyPluginsFixtureOption});
    parser.process(app);

    QString initialProfileFile = parser.value(profileFileOption);
    if (parser.isSet(navigationLogStressOption) && !parser.isSet(navigationProfileOption)) {
        QTextStream(stderr) << "Log stress requires offline navigation profiling\n";
        return 2;
    }
    if (parser.isSet(navigationProfileOption) && !parser.isSet(offlineUiRootOption)) {
        QTextStream(stderr) << "Navigation profiling requires the isolated offline UI mode\n";
        return 2;
    }
    if (parser.isSet(pairedSyncPreviewOption) && !parser.isSet(offlineUiRootOption)) {
        QTextStream(stderr) << "Paired sync preview requires the isolated offline UI mode\n";
        return 2;
    }
    if (parser.isSet(offlineRootOption) || parser.isSet(offlineUiRootOption)) {
        const bool uiInspection = parser.isSet(offlineUiRootOption);
        QSet<QString> allowed = {"offline-self-check-root", "self-check", "demo",
            "no-onboarding", "theme", "motion", "scale", "window-size"};
        if (uiInspection) {
            allowed.remove(QStringLiteral("offline-self-check-root"));
            allowed.remove(QStringLiteral("self-check"));
            allowed.unite({"offline-ui-root", "paired-sync-preview", "page", "capture", "capture-delay", "exit-after", "audit-widgets", "navigation-profile", "navigation-log-stress"});
            bool validTimeout = false;
            const int timeout = parser.value(exitAfterOption).toInt(&validTimeout);
            if (!validTimeout || timeout < 1000 || timeout > 600000) {
                QTextStream(stderr) << "Offline UI inspection requires --exit-after between 1000 and 600000 ms\n";
                return 2;
            }
        }
        for (const QString& name : parser.optionNames()) {
            if (!allowed.contains(name)) {
                QTextStream(stderr) << "Offline self-check refuses option: " << name << '\n';
                return 2;
            }
        }
        const QString base = parser.value(uiInspection ? offlineUiRootOption : offlineRootOption);
        if ((!uiInspection && !parser.isSet(selfCheckOption)) || !QDir::isAbsolutePath(base) || !QDir().mkpath(base)) {
            QTextStream(stderr) << "Offline self-check requires --self-check and an absolute writable root\n";
            return 2;
        }
        QTemporaryDir isolated(QDir(base).filePath(QStringLiteral("run-XXXXXX")));
        if (!isolated.isValid()) return 2;
        isolated.setAutoRemove(false);
        const QString root = isolated.path();
        stsync::desktop::verification::enable_offline();
        const auto isolate = [&](const char* key, const QString& leaf) {
            const QString path = QDir::toNativeSeparators(QDir(root).filePath(leaf));
#ifdef Q_OS_WIN
            const QString wKey = QString::fromLatin1(key);
            _wputenv_s(
                reinterpret_cast<const wchar_t*>(wKey.utf16()),
                reinterpret_cast<const wchar_t*>(path.utf16()));
            SetEnvironmentVariableW(
                reinterpret_cast<LPCWSTR>(wKey.utf16()),
                reinterpret_cast<LPCWSTR>(path.utf16()));
#else
            qputenv(key, path.toUtf8());
#endif
            return path;
        };
        isolate("STSYNC_OFFLINE_TEST_ROOT", QString());
        isolate("STSYNC_SETTINGS_FILE", QStringLiteral("settings.ini"));
        QDir().mkpath(isolate("STSYNC_RUN_STORE_DIR", QStringLiteral("run-store")));
        isolate("STSYNC_NATIVE_IDENTITY_FILE", QStringLiteral("identity"));
        for (const char* key : {"TEMP", "TMP", "TMPDIR"}) {
            QDir().mkpath(isolate(key, QStringLiteral("temp")));
        }
        QDir().mkpath(isolate("APPDATA", QStringLiteral("appdata")));
        QDir().mkpath(isolate("LOCALAPPDATA", QStringLiteral("local-appdata")));
        if (!QDir::setCurrent(root)) return 2;
        initialProfileFile = QDir(root).filePath(QStringLiteral("profile.json"));
        QFile audit(QDir(root).filePath(QStringLiteral("bootstrap.json")));
        if (!audit.open(QIODevice::WriteOnly)) return 2;
        audit.write(QJsonDocument(QJsonObject{{"root", root}, {"profile", initialProfileFile},
            {"settings", qEnvironmentVariable("STSYNC_SETTINGS_FILE")},
            {"networkDisabledBeforeWindow", true}, {"externalProcessesDisabled", true},
            {"profileExistedBeforeWindow", QFileInfo::exists(initialProfileFile)}}).toJson());
        audit.close();
    }

    // Offline verification already isolates every state path and forbids real
    // services. It must not create IPC/network endpoints either. Every ordinary
    // launch uses one per-user owner, independent of executable/profile path.
    std::unique_ptr<stsync::desktop::SingleInstance> instance;
    if (!stsync::desktop::verification::is_offline()) {
        instance = std::make_unique<stsync::desktop::SingleInstance>(
            stsync::desktop::SingleInstance::defaultStateDirectory());
        QString instanceError;
        const auto instanceResult = instance->start(&instanceError);
        if (instanceResult == stsync::desktop::SingleInstance::Result::Activated) return 0;
        if (instanceResult != stsync::desktop::SingleInstance::Result::Primary) {
            QTextStream(stderr) << instanceError << '\n';
            QMessageBox::warning(nullptr, QStringLiteral("ST-Sync 未启动"), instanceError);
            return 2;
        }
    }

    AppSettings& settings = AppSettings::instance();
    if (parser.isSet(noOnboardingOption) || stsync::desktop::verification::is_offline()) {
        settings.setOnboardingCompleted(true);
    }
    if (parser.isSet(profileOption)) {
        settings.setProfilePath(parser.value(profileOption));
    }
    settings.applyAppearance();

    // Command line appearance overrides stay in memory so the evidence run does
    // not rewrite the user's stored preference.
    const ThemeMode mode = parseTheme(parser.value(themeOption), settings.themeMode());
    const MotionOverride motion = parseMotion(parser.value(motionOption), settings.motionOverride());
    const double scale = parser.isSet(scaleOption) ? parser.value(scaleOption).toDouble()
                                                   : settings.textScale();
    Theme::instance().apply(mode, motion, settings.transparencyOverride(), scale);

    // Select the explicit profile before the constructor performs its first load.
    MainWindow window(nullptr, initialProfileFile);
    stsync::desktop::DesktopLifecycle lifecycle(window);
    auto syncTrayAppearance = [&window, &lifecycle] {
        const auto* runner = window.tavernRunner();
        const bool running =
            runner != nullptr && runner->status().state == stsync::desktop::InstanceState::kRunning;
        lifecycle.setTrayState(
            running,
            running ? stsync::desktop::trayRunningIcon(Theme::instance().colorPreset()) : QIcon());
    };
    if (auto* runner = window.tavernRunner()) {
        QObject::connect(runner, &stsync::desktop::TavernRunner::state_changed, &lifecycle,
                         syncTrayAppearance);
    }
    QObject::connect(&Theme::instance(), &Theme::changed, &lifecycle, syncTrayAppearance);
    syncTrayAppearance();
    app.setQuitOnLastWindowClosed(false);
    if (instance) QObject::connect(instance.get(), &stsync::desktop::SingleInstance::activationRequested,
                                   &lifecycle, &stsync::desktop::DesktopLifecycle::showWindow);
    QObject::connect(&lifecycle, &stsync::desktop::DesktopLifecycle::shutdownRequested,
                     &window, [&window] { window.close(); });
    QObject::connect(&window, &MainWindow::shutdownAccepted,
                     &lifecycle, &stsync::desktop::DesktopLifecycle::exitFinished);
    QObject::connect(&window, &MainWindow::shutdownBlocked,
                     &lifecycle, &stsync::desktop::DesktopLifecycle::exitRejected);
    QObject::connect(&lifecycle, &stsync::desktop::DesktopLifecycle::shutdownFinished,
                     &app, &QCoreApplication::quit, Qt::QueuedConnection);
    if (parser.isSet(navigationProfileOption)) {
        window.setAttribute(Qt::WA_ShowWithoutActivating);
        window.setWindowFlag(Qt::WindowDoesNotAcceptFocus, true);
    }
    window.show();
    if (parser.isSet(navigationProfileOption)) window.lower();

    if (parser.isSet(windowSizeOption)) {
        const QStringList parts = parser.value(windowSizeOption).split(QLatin1Char('x'));
        if (parts.size() == 2) {
            const int width = parts.at(0).toInt();
            const int height = parts.at(1).toInt();
            if (width > 0 && height > 0) {
                window.resize(width, height);
            }
        }
    }

    if (parser.isSet(pageOption)) {
        window.showPageByKey(parser.value(pageOption));
    }
    if (parser.isSet(pairedSyncPreviewOption)) {
        window.syncPage()->showOfflinePairedSyncPreview();
        window.showPageByKey(QStringLiteral("sync"));
    }
    if (parser.isSet(demoOption)) {
        window.loadDemoData(true);
    }
    if (parser.isSet(selectOption)) {
        const int row = parser.value(selectOption).toInt();
        window.syncPage()->selectRows({row});
        window.syncPage()->openDetailForProxyRow(row);
    }
    if (parser.isSet(tasksOption)) {
        window.enqueuePreviewTask(QStringLiteral("evidence-scan"), QStringLiteral("扫描差异"),
                                  QStringLiteral("样机任务：阶段、进度与结果入口"));
        window.taskCenter()->setExpanded(true);
    }
    if (parser.isSet(menuOption)) {
        QTimer::singleShot(900, &window, [&window] { window.toolbar()->popupDemoMenu(); });
    }
    if (parser.isSet(navigationProfileOption)) {
        new stsync::desktop::NavigationProfile(&window, parser.value(navigationProfileOption), parser.isSet(navigationLogStressOption));
    }
    if (parser.isSet(openSetupOption)) {
        QTimer::singleShot(700, &window, [&window] {
            auto* sheet = new stsync::desktop::SetupDialog(&window);
            sheet->setProfileFile(window.profileFile());
            sheet->setConnectionCoordinator(window.connectionCoordinator());
            sheet->setProfileCommitter([&window](const stsync::desktop::Profile& profile, QString* error) {
                const bool saved = window.saveProfile(profile);
                if (!saved && error) *error = window.settingsPage()->profileSaveError();
                return saved;
            });
            sheet->setAttribute(Qt::WA_DeleteOnClose);
            sheet->show();
            sheet->raise();
            sheet->activateWindow();
        });
    }
    if (parser.isSet(openConnectionOption)) {
        QTimer::singleShot(700, &window, [&window] {
            window.showPageByKey(QStringLiteral("sync"));
            if (auto* entry = window.findChild<QAbstractButton*>(QStringLiteral("nativeConnectionEntry"))) {
                entry->click();
            }
        });
    }
    if (parser.isSet(openReceiveOption)) {
        QTimer::singleShot(700, &window, [&window] {
            window.showPageByKey(QStringLiteral("sync"));
            if (auto* page = window.findChild<QAbstractButton*>(QStringLiteral("syncOpenLegacy"))) {
                page->click();
            }
            if (auto* entry = window.findChild<QAbstractButton*>(QStringLiteral("legacyReceiveEntry"))) {
                entry->click();
            }
        });
    }
    if (parser.isSet(openDeploymentEvidenceOption)) {
        const QString identityPath = parser.value(openDeploymentEvidenceOption);
        const QString peer = parser.value(deploymentPeerOption);
        const QString stagingRoot = parser.value(deploymentStagingOption);
        QTimer::singleShot(700, &window, [&window, identityPath, peer, stagingRoot] {
            NativeTaskStore tasks(identityPath + QStringLiteral(".tasks"));
            QString loadError;
            tasks.load(&loadError);
            NativeDeploymentDialog deployment(identityPath, peer, QStringLiteral("验收设备"),
                                               stagingRoot, &tasks, window.profile(),
                                               window.tavernRunner(), &window);
            deployment.exec();
        });
    }
    const QString capturePath = parser.value(captureOption);
    const QString screenPath = parser.value(captureScreenOption);
    const bool automatedCapture = !capturePath.isEmpty() || !screenPath.isEmpty();

    if (parser.isSet(onboardingOption)) {
        QTimer::singleShot(300, &window, [&window] { window.openSetupDialog(); });
    } else if (!settings.onboardingCompleted()) {
        QTimer::singleShot(400, &window, [&window, automatedCapture] {
            window.openOnboardingIfNeeded(!automatedCapture);
        });
    }

    if (automatedCapture) {
        const int delay = parser.isSet(captureDelayOption)
                              ? parser.value(captureDelayOption).toInt()
                              : 2200;
        QTimer::singleShot(std::max(200, delay), &window, [&window, capturePath, screenPath] {
            if (screenPath.isEmpty()) {
                const bool saved = saveWindowShot(window, capturePath);
                QTextStream(stdout) << "capture: " << (saved ? "ok " : "failed ") << capturePath
                                    << "\n";
            } else {
                QScreen* screen = QGuiApplication::primaryScreen();
                QPixmap shot = screen != nullptr ? screen->grabWindow(0) : QPixmap();
                const bool saved = !shot.isNull() && shot.save(screenPath);
                QTextStream(stdout) << "capture-screen: " << (saved ? "ok " : "failed ")
                                    << screenPath << "\n";
            }
            std::fflush(stdout);
        });
    }

    // Layout audit: reports visible widgets that are squeezed below their size
    // hint or that reach past their parent's bottom edge. Used to find text that
    // a window edge would cut in half.
    if (parser.isSet(auditOption)) {
        const QString path = parser.value(auditOption);
        QTimer::singleShot(1200, &window, [&window, path] {
            QStringList lines;
            const std::function<void(QWidget*)> walk = [&lines, &walk, &window](QWidget* widget) {
                if (widget == nullptr || !widget->isVisible()) {
                    return;
                }
                const QSize hint = widget->sizeHint();
                const QRect geometry = widget->geometry();
                QString text;
                if (auto* label = qobject_cast<QLabel*>(widget)) {
                    text = label->text().left(40);
                } else if (auto* button = qobject_cast<QAbstractButton*>(widget)) {
                    text = button->text().left(40);
                }
                if (text.isEmpty()) {
                    // Painted widgets (status pills) expose their label through
                    // the accessible name instead.
                    text = widget->accessibleName().left(40);
                }
                const bool squeezedVertically = hint.height() > 0 && geometry.height() < hint.height();
                const bool squeezedHorizontally = hint.width() > 0 && geometry.width() < hint.width() &&
                                                  !text.isEmpty();
                const bool pastBottom =
                    widget->parentWidget() != nullptr &&
                    geometry.bottom() > widget->parentWidget()->height();
                // Window-absolute position, so a text line half cut by the window
                // edge or by a scroll viewport is visible in the report.
                const QPoint abs = widget->mapTo(&window, QPoint(0, 0));
                const int absBottom = abs.y() + geometry.height();
                const bool cutByWindow = !text.isEmpty() && abs.y() < 0 && absBottom > 0;
                const bool nearWindowBottom =
                    !text.isEmpty() && absBottom > window.height() - geometry.height();
                if (squeezedVertically || squeezedHorizontally || pastBottom) {
                    lines.append(QStringLiteral(
                                     "%1/%2 text=\"%3\" geo=%4,%5 %6x%7 hint=%8x%9 abs=%10,%11-%12 "
                                     "squeezedV=%13 squeezedH=%14 pastBottom=%15 cutByWindow=%16")
                                     .arg(QString::fromLatin1(widget->parentWidget() != nullptr
                                                                  ? widget->parentWidget()->metaObject()->className()
                                                                  : "?"),
                                          QString::fromLatin1(widget->metaObject()->className()))
                                     .arg(text)
                                     .arg(geometry.x())
                                     .arg(geometry.y())
                                     .arg(geometry.width())
                                     .arg(geometry.height())
                                     .arg(hint.width())
                                     .arg(hint.height())
                                     .arg(abs.x())
                                     .arg(abs.y())
                                     .arg(absBottom)
                                     .arg(squeezedVertically)
                                     .arg(squeezedHorizontally)
                                     .arg(pastBottom)
                                     .arg(cutByWindow));
                }
                if (nearWindowBottom) {
                    lines.append(QStringLiteral("NEAR-BOTTOM text=\"%1\" abs=%2-%3 windowH=%4")
                                     .arg(text)
                                     .arg(abs.y())
                                     .arg(absBottom)
                                     .arg(window.height()));
                }
                for (QObject* child : widget->children()) {
                    if (auto* childWidget = qobject_cast<QWidget*>(child)) {
                        walk(childWidget);
                    }
                }
            };
            walk(&window);
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << QStringLiteral("layout audit: %1 finding(s)\n").arg(lines.size());
                for (const QString& line : lines) {
                    stream << line << "\n";
                }
            }
            QTextStream(stdout) << "audit: " << lines.size() << " finding(s)\n";
            std::fflush(stdout);
        });
    }

    if (parser.isSet(visualCheckOption)) {
        const QString directory = parser.value(visualCheckOption);
        QTimer::singleShot(600, &window, [&window, directory] {
            const auto report = stsync::desktop::runVisualCheck(&window, directory);
            QFile file(directory + QStringLiteral("/checks.txt"));
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file); stream << report.toText();
            }
            QTextStream(stdout) << report.toText();
            QCoreApplication::exit(report.ok() ? 0 : 2);
        });
    }
    if (parser.isSet(selfCheckOption)) {
        const QString path = parser.value(selfCheckOption);
        QTimer::singleShot(600, &window, [&window, path, demo = parser.isSet(demoOption)] {
            const SelfCheckReport report = runSelfCheck(&window, demo);
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << report.toText();
                file.close();
            }
            QTextStream(stdout) << report.toText();
            std::fflush(stdout);
            QCoreApplication::exit(report.ok() ? 0 : 2);
        });
    }

    if (parser.isSet(verifyRunOption)) {
        const QString path = parser.value(verifyRunOption);
        stsync::desktop::RunVerificationOptions verify_options;
        verify_options.instance_directory =
            stsync::desktop::path_from_utf8(parser.value(verifyInstanceOption).toStdString());
        verify_options.data_directory =
            stsync::desktop::path_from_utf8(parser.value(verifyDataOption).toStdString());
        verify_options.profile_file =
            stsync::desktop::path_from_utf8(parser.value(profileFileOption).toStdString());
        // The instance output goes next to the report, so a start that never
        // answers can be diagnosed from the same directory.
        verify_options.instance_log_file =
            stsync::desktop::path_from_utf8((path + QStringLiteral(".log")).toStdString());
        if (parser.isSet(verifyPortOption)) {
            verify_options.port = static_cast<std::uint16_t>(parser.value(verifyPortOption).toUInt());
        } else {
            verify_options.port = stsync::desktop::find_free_port(18700, 18800);
        }
        verify_options.service_timeout_ms = parser.isSet(verifyTimeoutOption)
                                                ? parser.value(verifyTimeoutOption).toUInt()
                                                : 300000;
        const bool has_instance = !verify_options.instance_directory.empty();
        QTimer::singleShot(400, &window, [&window, path, verify_options, has_instance] {
            stsync::desktop::RunVerificationReport report;
            if (!has_instance) {
                report.failed = 1;
                report.lines.push_back(QStringLiteral(
                    "[失败] 未指定实例目录 — 请使用 --verify-instance 指定真实酒馆目录。"));
            } else {
                report = stsync::desktop::runRunVerification(window, verify_options);
            }
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << report.toText();
                file.close();
            }
            QTextStream(stdout) << report.toText();
            std::fflush(stdout);
            QCoreApplication::exit(report.ok() ? 0 : 3);
        });
    }

    if (parser.isSet(verifyInstallOption)) {
        const QString path = parser.value(verifyInstallOption);
        stsync::desktop::InstallVerificationOptions install_options;
        install_options.root =
            stsync::desktop::path_from_utf8(parser.value(verifyInstallRootOption).toStdString());
        install_options.mirror_url = parser.value(verifyMirrorOption).toStdString();
        install_options.npm_registry = parser.value(verifyRegistryOption).toStdString();
        install_options.run_dependencies = !parser.isSet(verifyNoDependenciesOption);
        const bool has_root = !install_options.root.empty();
        QTimer::singleShot(400, &window, [path, install_options, has_root] {
            stsync::desktop::InstallVerificationReport report;
            if (!has_root) {
                report.failed = 1;
                report.lines.push_back(QStringLiteral(
                    "[失败] 未指定专用目录 — 请使用 --verify-install-root 指定验收目录。"));
            } else {
                report = stsync::desktop::runInstallVerification(install_options);
            }
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << report.toText();
                file.close();
            }
            QTextStream(stdout) << report.toText();
            std::fflush(stdout);
            QCoreApplication::exit(report.ok() ? 0 : 4);
        });
    }

    if (parser.isSet(verifyPluginsOption)) {
        const QString path = parser.value(verifyPluginsOption);
        QString directory = parser.value(verifyPluginsRootOption);
        if (directory.isEmpty()) {
            directory = path;
        }
        const bool fixture = parser.isSet(verifyPluginsFixtureOption);
        QTimer::singleShot(400, &window, [path, directory, fixture] {
            const stsync::desktop::PluginCompatibilityReport report =
                stsync::desktop::runPluginInventory(
                    stsync::desktop::path_from_utf8(directory.toStdString()), fixture);
            const QString text = stsync::desktop::pluginReportText(report);
            QFile file(path);
            if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream stream(&file);
                stream << text;
                file.close();
            }
            QTextStream(stdout) << text;
            std::fflush(stdout);
            QCoreApplication::exit(report.ok() ? 0 : 5);
        });
    }

    if (parser.isSet(exitAfterOption)) {        const int after = std::max(200, parser.value(exitAfterOption).toInt());
        QTimer::singleShot(after, &app, [] { QCoreApplication::exit(0); });
    }

    return app.exec();
}
