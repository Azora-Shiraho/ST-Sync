#include "app/settings.hpp"
#include "app/theme.hpp"
#include "pages/sync_page.hpp"
#include "engine/toolchain.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QMessageBox>
#include <QPointer>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

#define CHECK(value) do { if (!(value)) throw std::runtime_error(std::to_string(__LINE__) + ": " + #value); } while (false)
using namespace stsync::desktop;
namespace fs = std::filesystem;
static void wait_idle(SyncController& controller) {
    QElapsedTimer timer; timer.start();
    while (controller.busy() && timer.elapsed() < 30000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(!controller.busy()); QApplication::processEvents();
}
static void write(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path()); std::ofstream file(path, std::ios::binary | std::ios::trunc); file << bytes;
}
int main(int argc, char** argv) {
    QTemporaryDir temporary;
    if (!temporary.isValid()) return 2;
    qputenv("STSYNC_SETTINGS_FILE", (temporary.path() + "/settings.ini").toUtf8());
    qputenv("STSYNC_RUN_STORE_DIR", (temporary.path() + "/run").toUtf8());
    qputenv("STSYNC_NATIVE_IDENTITY_FILE", (temporary.path() + "/identity").toUtf8());
    qputenv("XDG_CONFIG_HOME", (temporary.path() + "/config").toUtf8());
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    try {
        const fs::path root = path_from_utf8(temporary.path().toStdString());
        for (bool dark : {false, true}) {
            const fs::path space = root / (dark ? "dark" : "light");
            const fs::path local = space / "local", peer = space / "peer";
            fs::create_directories(local); fs::create_directories(peer);
            Theme::instance().apply(dark ? ThemeMode::kDark : ThemeMode::kLight, MotionOverride::kOff,
                                    TransparencyOverride::kSystem, 1.5);
            SyncController controller;
            controller.set_data_space(QString::fromStdString(path_to_utf8(space)));
            SyncPage page;
            Profile profile;
            profile.profile_id = "preflight-window";
            profile.data_space_root = path_to_utf8(space);
            ProfileMapping mapping;
            mapping.mapping_id = "fixture-map";
            mapping.range.mapping_id = mapping.mapping_id;
            mapping.range.source_relative = "local";
            mapping.device_id = "fixture-peer";
            profile.mappings.push_back(mapping);
            page.setController(&controller);
            page.setProfile(profile);
            page.selectMappingById(QStringLiteral("fixture-map"));
            page.setPeerRoot(QString::fromStdString(path_to_utf8(peer)));
            page.resize(1280, 900); page.show(); QApplication::processEvents();
            write(local / "a.txt", "source");
            CHECK(page.requestPreview()); wait_idle(controller);
            CHECK(controller.has_preview());
            write(peer / "a.txt", "new-content");
            CHECK(page.requestExecution()); CHECK(controller.busy());
            CHECK(!page.requestExecution());
            wait_idle(controller);
            CHECK(page.recheckRequired() && page.recheckVisible());
            CHECK(page.changedPaths().contains(QStringLiteral("a.txt")));
            CHECK(!page.requestExecution());
            CHECK(!fs::exists(BaselineStore(space).directory()));
            // A fresh decision and preview is required; old blocked rows cannot retry.
            CHECK(page.requestPreview()); wait_idle(controller);
            CHECK(page.applyDecisionForPath(QStringLiteral("a.txt"), stsync::core::DecisionChoice::kKeepLocal));
            CHECK(page.requestExecution()); wait_idle(controller);
            CHECK(page.resultVisible() && page.previewStale());
            CHECK(!page.requestExecution());
            // The confirmation's nested event loop must not authorize newer decisions.
            fs::remove(local / "a.txt");
            CHECK(page.requestPreview()); wait_idle(controller);
            CHECK(page.applyDecisionForPath(QStringLiteral("a.txt"), stsync::core::DecisionChoice::kKeepLocal));
            bool dialogSeen = false;
            QTimer::singleShot(0, &page, [&] {
                auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (!dialog) return;
                dialogSeen = true;
                CHECK(page.applyDecisionForPath(QStringLiteral("a.txt"), stsync::core::DecisionChoice::kSkip));
                dialog->done(QMessageBox::Yes);
            });
            CHECK(!page.requestExecution());
            CHECK(dialogSeen && !controller.busy() && fs::exists(peer / "a.txt"));
            // Replacing a profile while the confirmation is open invalidates even
            // same-ID mappings whose selector rebuild suppresses change signals.
            CHECK(page.requestPreview()); wait_idle(controller);
            CHECK(page.applyDecisionForPath(QStringLiteral("a.txt"), stsync::core::DecisionChoice::kKeepLocal));
            Profile changedProfile = profile;
            changedProfile.mappings[0].range.source_relative = "new-local";
            fs::create_directories(space / "new-local");
            dialogSeen = false;
            QTimer::singleShot(0, &page, [&] {
                auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (!dialog) return;
                dialogSeen = true;
                page.setProfile(changedProfile);
                dialog->done(QMessageBox::Yes);
            });
            CHECK(!page.requestExecution());
            wait_idle(controller);
            CHECK(dialogSeen && page.previewStale() && fs::exists(peer / "a.txt"));
            page.setProfile(profile);
            // Background hashing keeps the native page interactive and cancellable.
            write(local / "large.bin", std::string(24 * 1024 * 1024, 'x'));
            CHECK(page.requestPreview());
            page.setProfile(changedProfile);
            wait_idle(controller);
            CHECK(page.previewStale() && !page.requestExecution());
            CHECK(fs::exists(peer / "a.txt") && !fs::exists(peer / "large.bin"));
            page.setProfile(profile);
            CHECK(page.requestPreview()); wait_idle(controller);
            CHECK(page.applyDecisionForPath(QStringLiteral("a.txt"), stsync::core::DecisionChoice::kSkip));
            int ticks = 0;
            QTimer heartbeat; heartbeat.setInterval(1);
            QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++ticks; }); heartbeat.start();
            bool cancelled = false;
            QObject::connect(&controller, &SyncController::executionVerificationProgress, &page,
                [&](int, int, const QString&) { cancelled = true; page.cancelCurrentTask(); });
            QElapsedTimer start; start.start();
            CHECK(page.requestExecution()); CHECK(start.elapsed() < 150);
            wait_idle(controller);
            CHECK(cancelled && ticks > 0 && page.resultSummaryText().contains(QStringLiteral("已取消")));
            CHECK(!fs::exists(peer / "large.bin"));
            CHECK(!page.requestExecution());
            SyncController replacement;
            replacement.set_data_space(QString::fromStdString(path_to_utf8(space)));
            std::thread oldProgress([&] {
                emit controller.executionVerificationProgress(1, 1, QStringLiteral("obsolete-job"));
            });
            oldProgress.join();
            page.setController(&replacement);
            const auto beforeOldCallback = page.progressText();
            QApplication::processEvents();
            CHECK(page.progressText() == beforeOldCallback);
            page.setController(&controller);
            page.close();
            // Destruction inside the modal event loop must not execute or dereference
            // the dismissed page when the confirmation returns.
            auto* closingPage = new SyncPage;
            closingPage->setController(&controller);
            closingPage->setProfile(profile);
            closingPage->setPeerRoot(QString::fromStdString(path_to_utf8(peer)));
            closingPage->show();
            CHECK(closingPage->requestPreview()); wait_idle(controller);
            CHECK(closingPage->applyDecisionForPath(QStringLiteral("a.txt"), stsync::core::DecisionChoice::kKeepLocal));
            const QPointer<SyncPage> closedGuard(closingPage);
            QTimer::singleShot(0, &controller, [closingPage] { delete closingPage; });
            CHECK(!closingPage->requestExecution());
            CHECK(!closedGuard && !controller.busy() && fs::exists(peer / "a.txt"));
            std::cout << "PASS " << (dark ? "dark" : "light") << " 150%: changed-target, stale decision modal, async hash, cancel, repeat, modal destruction, profile change during modal and scan\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n'; return 1;
    }
}
