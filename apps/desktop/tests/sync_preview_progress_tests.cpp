#include "runtime/sync_controller.hpp"
#include "engine/toolchain.hpp"
#include "test_support.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QThread>

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <vector>

namespace stsync::desktop {
namespace {
namespace fs = std::filesystem;

struct ProgressFixture {
    QTemporaryDir temp;
    fs::path space = path_from_utf8(temp.path().toStdString()) / "space";
    fs::path local = space / "local";
    fs::path peer = path_from_utf8(temp.path().toStdString()) / "peer";

    ProgressFixture() { fs::create_directories(local); fs::create_directories(peer); }
    static void files(const fs::path& root, const char* prefix, int count) {
        fs::create_directories(root);
        for (int index = 0; index < count; ++index) {
            std::ofstream file(root / (std::string(prefix) + std::to_string(index) + ".txt"));
            file << "fixture";
        }
    }
    SyncPreviewRequest request(const QString& id = QStringLiteral("progress-map")) const {
        SyncPreviewRequest request;
        request.mappingId = id;
        request.devicePair = QStringLiteral("progress-pair");
        request.dataSpaceRoot = QString::fromStdString(path_to_utf8(space));
        request.sourceRoot = QString::fromStdString(path_to_utf8(local));
        request.targetRoot = QString::fromStdString(path_to_utf8(peer));
        request.mappingRange.mapping_id = id.toStdString();
        request.mappingRange.source_relative = "local";
        return request;
    }
    static bool until(const std::function<bool()>& done) {
        QElapsedTimer elapsed; elapsed.start();
        while (!done() && elapsed.elapsed() < 30000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(1);
        }
        return done();
    }
    static void drain() {
        QElapsedTimer elapsed; elapsed.start();
        while (elapsed.elapsed() < 110) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(1);
        }
    }
};

// Count real delivered Qt events on both the producer's GUI objects and a
// default AutoConnection GUI receiver, not just the number of emitted signals.
struct GuiEvents : QObject {
    QObject* controller;
    QObject* receiver;
    int metaCalls{0};
    int timers{0};
    GuiEvents(QObject* producer, QObject* consumer) : controller(producer), receiver(consumer) {
        QCoreApplication::instance()->installEventFilter(this);
    }
    ~GuiEvents() override { QCoreApplication::instance()->removeEventFilter(this); }
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() == QEvent::MetaCall && (object == controller || object == receiver)) ++metaCalls;
        if (event->type() == QEvent::Timer && object->parent() == controller) ++timers;
        return false;
    }
};

STSYNC_TEST(sync_preview_progress_20k_files_bounds_gui_events_and_preserves_phase_tails) {
    ProgressFixture fixture;
    ProgressFixture::files(fixture.local, "local-", 10000);
    ProgressFixture::files(fixture.peer, "peer-", 10000);
    SyncController controller;
    controller.set_data_space(fixture.request().dataSpaceRoot);
    QObject receiver;
    GuiEvents events(&controller, &receiver);
    int callbacks = 0, peerLast = 0, localLast = 0, ready = 0;
    bool localSeen = false, lateProgress = false, wrongThread = false, wrongOrder = false;
    QObject::connect(&controller, &SyncController::previewProgress, &receiver,
        [&](int visited, const QString& path) {
            ++callbacks;
            lateProgress |= ready > 0;
            wrongThread |= QThread::currentThread() != controller.thread();
            if (path.startsWith(QStringLiteral("对端："))) {
                wrongOrder |= localSeen || visited < peerLast;
                peerLast = visited;
            } else {
                localSeen = true;
                wrongOrder |= visited < localLast;
                localLast = visited;
            }
        });
    QObject::connect(&controller, &SyncController::previewReady, &receiver,
        [&](const QString&, int items) {
            ++ready;
            STSYNC_CHECK_EQ(peerLast, 10000);
            STSYNC_CHECK_EQ(localLast, 10000);
            STSYNC_CHECK_EQ(items, 20000);
        });
    QElapsedTimer elapsed; elapsed.start();
    controller.start_preview(fixture.request());
    // A congested GUI must not turn the producer's callbacks into a backlog.
    QThread::msleep(250);
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    const auto scanMs = elapsed.elapsed();
    const auto terminalCallbacks = callbacks;
    ProgressFixture::drain();
    STSYNC_CHECK_EQ(ready, 1);
    STSYNC_CHECK_EQ(callbacks, terminalCallbacks);
    STSYNC_CHECK(!lateProgress && !wrongThread && !wrongOrder);
    STSYNC_CHECK_EQ(events.metaCalls, 1); // Only the worker completion invocation.
    STSYNC_CHECK(callbacks <= 2 * events.timers + 2);
    STSYNC_CHECK(callbacks < 1000);
    std::cout << "[metric] preview_files=20000 gui_meta_calls=" << events.metaCalls
              << " gui_timer_events=" << events.timers << " progress_callbacks=" << callbacks
              << " scan_ms=" << scanMs << " stalled_gui_ms=250 peer_last=" << peerLast
              << " local_last=" << localLast << '\n';
}

STSYNC_TEST(sync_preview_progress_short_task_flushes_before_ready_without_timer) {
    ProgressFixture fixture;
    ProgressFixture::files(fixture.local, "local-", 1);
    ProgressFixture::files(fixture.peer, "peer-", 1);
    SyncController controller;
    controller.set_data_space(fixture.request().dataSpaceRoot);
    QObject receiver;
    GuiEvents events(&controller, &receiver);
    QStringList order;
    QObject::connect(&controller, &SyncController::previewProgress, &receiver,
        [&](int visited, const QString& path) {
            STSYNC_CHECK_EQ(visited, 1);
            order.append(path.startsWith(QStringLiteral("对端：")) ? "peer" : "local");
        });
    QObject::connect(&controller, &SyncController::previewReady, &receiver, [&] { order.append("ready"); });
    controller.start_preview(fixture.request());
    QElapsedTimer elapsed; elapsed.start();
    while (controller.busy() && elapsed.elapsed() < 30000) {
        // Deliver completion only, deliberately never dispatching the timer.
        QCoreApplication::sendPostedEvents(&controller, QEvent::MetaCall);
        QThread::msleep(1);
    }
    STSYNC_CHECK(!controller.busy());
    STSYNC_CHECK(order == QStringList({"peer", "local", "ready"}));
    STSYNC_CHECK_EQ(events.timers, 0);
}

STSYNC_TEST(sync_preview_progress_cancel_at_final_flush_and_immediate_restart_isolated) {
    ProgressFixture fixture;
    ProgressFixture::files(fixture.local, "local-", 1);
    ProgressFixture::files(fixture.peer, "peer-", 1);
    SyncController controller;
    controller.set_data_space(fixture.request().dataSpaceRoot);
    QObject receiver;
    int run = 0, failed = 0, ready = 0, oldCallbacks = 0, newCallbacks = 0;
    bool finished = false, late = false;
    QObject::connect(&controller, &SyncController::previewStarted, &receiver, [&] { ++run; });
    QObject::connect(&controller, &SyncController::previewProgress, &receiver, [&](int, const QString&) {
        late |= finished;
        if (run == 1) { ++oldCallbacks; controller.cancel(); }
        else ++newCallbacks;
    });
    QObject::connect(&controller, &SyncController::previewFailed, &receiver, [&] { ++failed; });
    QObject::connect(&controller, &SyncController::previewReady, &receiver, [&] { ++ready; finished = true; });
    QObject::connect(&controller, &SyncController::busyChanged, &receiver, [&](bool busy) {
        if (!busy && run == 1) controller.start_preview(fixture.request(QStringLiteral("next-map")));
    });
    controller.start_preview(fixture.request());
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    ProgressFixture::drain();
    STSYNC_CHECK_EQ(run, 2);
    STSYNC_CHECK_EQ(failed, 1);
    STSYNC_CHECK_EQ(ready, 1);
    STSYNC_CHECK_EQ(oldCallbacks, 2);
    STSYNC_CHECK_EQ(newCallbacks, 2);
    STSYNC_CHECK(!late);
    STSYNC_CHECK(controller.has_preview());
    STSYNC_CHECK(controller.preview_mapping_id() == QStringLiteral("next-map"));
}

STSYNC_TEST(sync_preview_progress_cancel_during_scan_preserves_tail_without_new_task_leak) {
    ProgressFixture fixture;
    ProgressFixture::files(fixture.local, "old-local-", 10000);
    ProgressFixture::files(fixture.peer, "old-peer-", 10000);
    const fs::path nextLocal = fixture.space / "next";
    const fs::path nextPeer = fixture.space / "next-peer";
    ProgressFixture::files(nextLocal, "new-local-", 1);
    ProgressFixture::files(nextPeer, "new-peer-", 1);
    auto next = fixture.request(QStringLiteral("next-map"));
    next.sourceRoot = QString::fromStdString(path_to_utf8(nextLocal));
    next.targetRoot = QString::fromStdString(path_to_utf8(nextPeer));
    next.mappingRange.source_relative = "next";
    SyncController controller;
    controller.set_data_space(fixture.request().dataSpaceRoot);
    QObject receiver;
    int run = 0, failed = 0, ready = 0, first = 0, last = 0;
    bool cancelled = false, stale = false;
    QObject::connect(&controller, &SyncController::previewStarted, &receiver, [&] { ++run; });
    QObject::connect(&controller, &SyncController::previewProgress, &receiver, [&](int visited, const QString& path) {
        if (run == 1) {
            last = visited;
            if (!cancelled) { first = visited; cancelled = true; controller.cancel(); }
        } else stale |= !path.contains(QStringLiteral("new-"));
    });
    QObject::connect(&controller, &SyncController::previewFailed, &receiver, [&] { ++failed; });
    QObject::connect(&controller, &SyncController::previewReady, &receiver, [&] { ++ready; });
    QObject::connect(&controller, &SyncController::busyChanged, &receiver, [&](bool busy) {
        if (!busy && run == 1) controller.start_preview(next);
    });
    controller.start_preview(fixture.request());
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    ProgressFixture::drain();
    STSYNC_CHECK(cancelled);
    STSYNC_CHECK_EQ(failed, 1);
    STSYNC_CHECK_EQ(ready, 1);
    STSYNC_CHECK(last >= first);
    STSYNC_CHECK(!stale);
    STSYNC_CHECK(controller.has_preview());
}

STSYNC_TEST(sync_preview_progress_nested_events_complete_and_restart_without_old_job_access) {
    ProgressFixture fixture;
    ProgressFixture::files(fixture.local, "local-", 10000);
    ProgressFixture::files(fixture.peer, "peer-", 10000);
    // The first full scan exercises timer publication. Restart isolation needs
    // only a distinct small snapshot, not a second disk-throughput benchmark.
    const fs::path nextLocal = fixture.space / "next";
    const fs::path nextPeer = fixture.space / "next-peer";
    ProgressFixture::files(nextLocal, "new-local-", 1);
    ProgressFixture::files(nextPeer, "new-peer-", 1);
    auto next = fixture.request(QStringLiteral("nested-map"));
    next.sourceRoot = QString::fromStdString(path_to_utf8(nextLocal));
    next.targetRoot = QString::fromStdString(path_to_utf8(nextPeer));
    next.mappingRange.source_relative = "next";
    SyncController controller;
    controller.set_data_space(fixture.request().dataSpaceRoot);
    QObject receiver;
    GuiEvents events(&controller, &receiver);
    int run = 0, ready = 0;
    bool nested = false, late = false, done = false, stale = false;
    QObject::connect(&controller, &SyncController::previewStarted, &receiver, [&] { ++run; });
    QObject::connect(&controller, &SyncController::previewReady, &receiver, [&] { ++ready; });
    QObject::connect(&controller, &SyncController::busyChanged, &receiver, [&](bool busy) {
        if (!busy && run == 1) controller.start_preview(next);
        else if (!busy && run == 2) done = true;
    });
    QObject::connect(&controller, &SyncController::previewProgress, &receiver, [&](int, const QString& path) {
        late |= done;
        if (run == 2) stale |= !path.contains(QStringLiteral("new-"));
        if (!nested && events.timers > 0) {
            nested = true;
            STSYNC_CHECK(ProgressFixture::until([&] { return done; }));
        }
    });
    controller.start_preview(fixture.request());
    STSYNC_CHECK(ProgressFixture::until([&] { return done; }));
    ProgressFixture::drain();
    STSYNC_CHECK(nested);
    STSYNC_CHECK_EQ(ready, 2);
    STSYNC_CHECK(!late && !stale);
    STSYNC_CHECK_EQ(controller.preview_item_count(), 2);
    STSYNC_CHECK(controller.preview_mapping_id() == QStringLiteral("nested-map"));
}

STSYNC_TEST(sync_preview_progress_destroy_from_flush_or_timer_has_no_late_callback) {
    for (bool timerCase : {false, true}) {
        ProgressFixture fixture;
        ProgressFixture::files(fixture.local, "local-", timerCase ? 10000 : 1);
        ProgressFixture::files(fixture.peer, "peer-", timerCase ? 10000 : 1);
        auto controller = std::make_unique<SyncController>();
        controller->set_data_space(fixture.request().dataSpaceRoot);
        QObject receiver;
        GuiEvents events(controller.get(), &receiver);
        int callbacks = 0, terminals = 0;
        bool destroyed = false, late = false;
        QObject::connect(controller.get(), &SyncController::previewReady, &receiver, [&] { ++terminals; });
        QObject::connect(controller.get(), &SyncController::previewFailed, &receiver, [&] { ++terminals; });
        QObject::connect(controller.get(), &SyncController::previewProgress, &receiver, [&](int, const QString&) {
            ++callbacks;
            late |= destroyed;
            destroyed = true;
            controller.reset();
        });
        controller->start_preview(fixture.request());
        STSYNC_CHECK(ProgressFixture::until([&] { return !controller; }));
        ProgressFixture::drain();
        STSYNC_CHECK_EQ(callbacks, 1);
        STSYNC_CHECK_EQ(terminals, 0);
        STSYNC_CHECK(!late);
        STSYNC_CHECK_EQ(events.timers > 0, timerCase);
    }
}

STSYNC_TEST(sync_preview_progress_skip_peer_empty_failure_and_cancel_at_start) {
    ProgressFixture fixture;
    SyncController controller;
    controller.set_data_space(fixture.request().dataSpaceRoot);
    QObject receiver;
    int callbacks = 0, ready = 0, failed = 0;
    bool peer = false;
    QObject::connect(&controller, &SyncController::previewProgress, &receiver, [&](int, const QString& path) {
        ++callbacks; peer |= path.startsWith(QStringLiteral("对端："));
    });
    QObject::connect(&controller, &SyncController::previewReady, &receiver, [&] { ++ready; });
    QObject::connect(&controller, &SyncController::previewFailed, &receiver, [&] { ++failed; });
    controller.start_preview(fixture.request());
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    STSYNC_CHECK_EQ(callbacks, 0);
    auto request = fixture.request();
    request.sourceRoot += QStringLiteral("-missing");
    controller.start_preview(request);
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    ProgressFixture::files(fixture.local, "local-", 1);
    ProgressFixture::files(fixture.peer, "peer-", 1);
    request = fixture.request(); request.skipPeer = true;
    controller.start_preview(request);
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    STSYNC_CHECK_EQ(callbacks, 1);
    STSYNC_CHECK(!peer);
    QObject::connect(&controller, &SyncController::previewStarted, &receiver, [&] { controller.cancel(); });
    controller.start_preview(fixture.request());
    STSYNC_CHECK(ProgressFixture::until([&] { return !controller.busy(); }));
    ProgressFixture::drain();
    STSYNC_CHECK_EQ(callbacks, 1);
    STSYNC_CHECK_EQ(ready, 2);
    STSYNC_CHECK_EQ(failed, 2);
    STSYNC_CHECK(!controller.has_preview());
}

}  // namespace
}  // namespace stsync::desktop
