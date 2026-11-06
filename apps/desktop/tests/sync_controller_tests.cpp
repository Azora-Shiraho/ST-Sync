#include "runtime/sync_controller.hpp"
#include "engine/toolchain.hpp"
#include "test_support.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>

namespace stsync::desktop {
namespace {
namespace fs = std::filesystem;

struct Fixture {
    QTemporaryDir temp;
    fs::path space = path_from_utf8(temp.path().toStdString()) / "space";
    fs::path local = space / "local";
    fs::path peer = path_from_utf8(temp.path().toStdString()) / "peer";
    SyncController controller;
    std::string mapping = "fixture-map";
    Fixture() {
        fs::create_directories(local);
        fs::create_directories(peer);
        controller.set_data_space(QString::fromStdString(path_to_utf8(space)));
    }
    static void write(const fs::path& path, const std::string& bytes) {
        fs::create_directories(path.parent_path());
        std::ofstream stream(path, std::ios::binary | std::ios::trunc);
        stream << bytes;
    }
    static std::string read(const fs::path& path) {
        std::ifstream stream(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    }
    SyncPreviewRequest preview() const {
        SyncPreviewRequest request;
        request.mappingId = QString::fromStdString(mapping);
        request.devicePair = QStringLiteral("fixture-pair");
        request.sourceRoot = QString::fromStdString(path_to_utf8(local));
        request.targetRoot = QString::fromStdString(path_to_utf8(peer));
        request.dataSpaceRoot = QString::fromStdString(path_to_utf8(space));
        request.mappingRange.mapping_id = mapping;
        request.mappingRange.source_relative = "local";
        return request;
    }
    SyncExecuteRequest execution() const {
        const auto p = preview();
        SyncExecuteRequest request;
        request.mappingId = p.mappingId;
        request.devicePair = p.devicePair;
        request.sourceRoot = p.sourceRoot;
        request.targetRoot = p.targetRoot;
        request.dataSpaceRoot = p.dataSpaceRoot;
        request.previewRevision = controller.preview_revision();
        request.taskId = QStringLiteral("fixture-task-%1").arg(request.previewRevision);
        for (const auto& row : controller.preview_records()) request.decisions.append(row);
        return request;
    }
    bool scan() {
        controller.start_preview(preview());
        return idle(controller) && controller.has_preview() && controller.preview_problems().empty();
    }
    static bool idle(SyncController& controller) {
        QElapsedTimer timer;
        timer.start();
        while (controller.busy() && timer.elapsed() < 30000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            QThread::msleep(1);
        }
        return !controller.busy();
    }
    bool metadataAbsent() const { return !fs::exists(BaselineStore(space).directory()); }
};

STSYNC_TEST(sync_preflight_async_hash_keeps_event_loop_and_preserves_baseline_identity) {
    Fixture f;
    const std::string content(24 * 1024 * 1024, 'a');
    Fixture::write(f.local / "large.bin", content);
    STSYNC_CHECK(f.scan());
    STSYNC_CHECK_EQ(f.controller.baseline().mapping_id, std::string("fixture-map"));
    STSYNC_CHECK_EQ(f.controller.baseline().device_pair, std::string("fixture-pair"));
    int ticks = 0;
    int progress = 0;
    bool callbacksOnMain = true;
    SyncExecuteSummary summary;
    QTimer heartbeat;
    heartbeat.setInterval(1);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++ticks; });
    QObject::connect(&f.controller, &SyncController::executionVerificationProgress, &f.controller,
        [&](int, int, const QString&) { ++progress; callbacksOnMain &= QThread::currentThread() == f.controller.thread(); });
    QObject::connect(&f.controller, &SyncController::executionFinished, &f.controller,
        [&](const SyncExecuteSummary& value) { summary = value; });
    heartbeat.start();
    QElapsedTimer call;
    call.start();
    f.controller.start_execution(f.execution());
    const auto elapsed = call.elapsed();
    STSYNC_CHECK(f.controller.busy());
    STSYNC_CHECK(elapsed < 150);
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(ticks > 2);
    STSYNC_CHECK(progress >= 2);
    STSYNC_CHECK(callbacksOnMain);
    STSYNC_CHECK(summary.ok);
    STSYNC_CHECK_EQ(summary.baselineAdvanced, 1);
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "large.bin"), content);
    const auto saved = BaselineStore(f.space).load("fixture-map", "fixture-pair");
    STSYNC_CHECK_EQ(saved.mapping_id, std::string("fixture-map"));
    STSYNC_CHECK_EQ(saved.device_pair, std::string("fixture-pair"));
    STSYNC_CHECK(saved.find("large.bin") != nullptr);
}

STSYNC_TEST(sync_preflight_changed_destination_blocks_whole_batch_without_metadata) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "source-a");
    Fixture::write(f.local / "z.txt", "source-z");
    STSYNC_CHECK(f.scan());
    Fixture::write(f.peer / "z.txt", "new-user-content");
    QStringList changed;
    QObject::connect(&f.controller, &SyncController::executionBlocked, &f.controller,
        [&](const QStringList& value) { changed = value; });
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(changed.contains(QStringLiteral("z.txt")));
    STSYNC_CHECK(!fs::exists(f.peer / "a.txt"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "z.txt"), std::string("new-user-content"));
    STSYNC_CHECK(f.metadataAbsent());
}

STSYNC_TEST(sync_preflight_changed_source_blocks_whole_batch) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "source-a");
    Fixture::write(f.local / "z.txt", "source-z");
    STSYNC_CHECK(f.scan());
    Fixture::write(f.local / "z.txt", "updated-z");
    int blocked = 0;
    QObject::connect(&f.controller, &SyncController::executionBlocked, [&] { ++blocked; });
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK_EQ(blocked, 1);
    STSYNC_CHECK(fs::is_empty(f.peer));
    STSYNC_CHECK(f.metadataAbsent());
}

STSYNC_TEST(sync_preflight_rejects_old_decisions_preview_and_space) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "local");
    Fixture::write(f.peer / "a.txt", "remote");
    STSYNC_CHECK(f.scan());
    STSYNC_CHECK(f.controller.decide(QStringLiteral("a.txt"), core::DecisionChoice::kKeepLocal));
    const auto oldDecision = f.execution();
    STSYNC_CHECK(f.controller.decide(QStringLiteral("a.txt"), core::DecisionChoice::kKeepRemote));
    int refused = 0;
    QObject::connect(&f.controller, &SyncController::executionFailed, [&] { ++refused; });
    f.controller.start_execution(oldDecision);
    STSYNC_CHECK(!f.controller.busy());
    const auto oldPreview = f.execution();
    STSYNC_CHECK(f.scan());
    STSYNC_CHECK(f.controller.decide(QStringLiteral("a.txt"), core::DecisionChoice::kKeepRemote));
    f.controller.start_execution(oldPreview);
    STSYNC_CHECK(!f.controller.busy());
    auto wrongSpace = f.execution();
    wrongSpace.dataSpaceRoot += QStringLiteral("-other");
    f.controller.start_execution(wrongSpace);
    STSYNC_CHECK(!f.controller.busy());
    auto duplicate = f.execution();
    duplicate.decisions.append(duplicate.decisions.front());
    f.controller.start_execution(duplicate);
    STSYNC_CHECK(!f.controller.busy());
    STSYNC_CHECK_EQ(refused, 4);
    STSYNC_CHECK_EQ(Fixture::read(f.local / "a.txt"), std::string("local"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "a.txt"), std::string("remote"));
    STSYNC_CHECK(f.metadataAbsent());
}

STSYNC_TEST(sync_preflight_cancel_at_start_does_not_write_journal_or_baseline) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "local");
    STSYNC_CHECK(f.scan());
    SyncExecuteSummary summary;
    QObject::connect(&f.controller, &SyncController::executionStarted, &f.controller,
        [&] { f.controller.cancel(); });
    QObject::connect(&f.controller, &SyncController::executionFinished, &f.controller,
        [&](const SyncExecuteSummary& value) { summary = value; });
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(summary.cancelled);
    STSYNC_CHECK(fs::is_empty(f.peer));
    STSYNC_CHECK(f.metadataAbsent());
}

STSYNC_TEST(sync_preflight_cancel_during_chunk_and_repeated_click_are_safe) {
    Fixture f;
    Fixture::write(f.local / "large.bin", std::string(24 * 1024 * 1024, 'a'));
    STSYNC_CHECK(f.scan());
    SyncExecuteSummary summary;
    int progress = 0;
    int refused = 0;
    QObject::connect(&f.controller, &SyncController::executionVerificationProgress, &f.controller,
        [&](int, int, const QString&) { ++progress; f.controller.cancel(); });
    QObject::connect(&f.controller, &SyncController::executionFailed, [&] { ++refused; });
    QObject::connect(&f.controller, &SyncController::executionFinished, &f.controller,
        [&](const SyncExecuteSummary& value) { summary = value; });
    const auto request = f.execution();
    f.controller.start_execution(request);
    f.controller.start_execution(request);
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(progress > 0);
    STSYNC_CHECK_EQ(refused, 1);
    STSYNC_CHECK(summary.cancelled);
    STSYNC_CHECK(fs::is_empty(f.peer));
    STSYNC_CHECK(f.metadataAbsent());
}

STSYNC_TEST(sync_preflight_destruction_cancels_hash_without_late_callback) {
    Fixture f;
    Fixture::write(f.local / "large.bin", std::string(24 * 1024 * 1024, 'a'));
    auto controller = std::make_unique<SyncController>();
    controller->set_data_space(f.preview().dataSpaceRoot);
    controller->start_preview(f.preview());
    STSYNC_CHECK(Fixture::idle(*controller));
    auto request = f.execution();
    request.previewRevision = controller->preview_revision();
    for (const auto& row : controller->preview_records()) request.decisions.append(row);
    bool hashing = false;
    int terminal = 0;
    QObject::connect(controller.get(), &SyncController::executionVerificationProgress,
        controller.get(), [&](int, int, const QString&) { hashing = true; });
    QObject::connect(controller.get(), &SyncController::executionFinished,
        &f.controller, [&] { ++terminal; });
    controller->start_execution(request);
    QElapsedTimer timer;
    timer.start();
    while (!hashing && controller->busy() && timer.elapsed() < 30000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    STSYNC_CHECK(hashing);
    timer.restart();
    controller.reset();
    STSYNC_CHECK(timer.elapsed() < 1000);
    QCoreApplication::processEvents();
    STSYNC_CHECK_EQ(terminal, 0);
    STSYNC_CHECK(fs::is_empty(f.peer));
    STSYNC_CHECK(f.metadataAbsent());
}

STSYNC_TEST(sync_preflight_executor_still_rechecks_target_after_preflight) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "source");
    STSYNC_CHECK(f.scan());
    std::atomic<bool> changed{false};
    QObject::connect(&f.controller, &SyncController::executionVerificationProgress, &f.controller,
        [&](int done, int total, const QString&) {
            if (done == total) {
                Fixture::write(f.peer / "a.txt", "late-user-content");
                changed.store(true);
            }
        }, Qt::DirectConnection);
    SyncExecuteSummary summary;
    QObject::connect(&f.controller, &SyncController::executionFinished, &f.controller,
        [&](const SyncExecuteSummary& value) { summary = value; });
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(changed.load());
    STSYNC_CHECK(!summary.ok);
    STSYNC_CHECK(summary.failed > 0);
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "a.txt"), std::string("late-user-content"));
    STSYNC_CHECK_EQ(summary.baselineAdvanced, 0);
}

STSYNC_TEST(sync_preflight_idle_reentry_keeps_new_job_and_cancelled_preview_is_unusable) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "source");
    STSYNC_CHECK(f.scan());
    const auto request = f.execution();
    int ready = 0;
    bool restart = true;
    QObject::connect(&f.controller, &SyncController::previewReady, [&] { ++ready; });
    QObject::connect(&f.controller, &SyncController::busyChanged, &f.controller, [&](bool busy) {
        if (!busy && restart) {
            restart = false;
            f.controller.start_preview(f.preview());
        }
    });
    f.controller.start_execution(request);
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK_EQ(ready, 1);
    STSYNC_CHECK(f.controller.has_preview());
    STSYNC_CHECK(f.controller.preview_revision() != request.previewRevision);
    QObject::connect(&f.controller, &SyncController::previewStarted, &f.controller, [&] { f.controller.cancel(); });
    f.controller.start_preview(f.preview());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(!f.controller.has_preview());
}

STSYNC_TEST(sync_preflight_engine_hash_cancel_does_not_mark_content_changed) {
    Fixture f;
    Fixture::write(f.local / "large.bin", std::string(4 * 1024 * 1024, 'a'));
    const auto local = collect_manifest(path_to_utf8(f.local), "fixture-map");
    const auto remote = collect_manifest(path_to_utf8(f.peer), "fixture-map");
    auto session = build_sync_session("fixture-map", "fixture-pair", {}, local, remote, path_to_utf8(f.peer));
    int chunks = 0;
    const auto count = verify_preview(session, path_to_utf8(f.local), path_to_utf8(f.peer),
        [&](std::size_t, std::size_t, const std::string&) { ++chunks; }, [&] { return chunks >= 3; });
    STSYNC_CHECK_EQ(count, std::size_t{0});
    STSYNC_CHECK(!session.items.front().changed_since_preview);
    STSYNC_CHECK(chunks >= 3);
}

STSYNC_TEST(sync_preflight_retains_skipped_history_with_existing_and_mapping_named_baselines) {
    for (const auto* mapping : {"fixture-map", "mapping"}) {
        Fixture f;
        f.mapping = mapping;
        Fixture::write(f.local / "copy.txt", "old-copy");
        Fixture::write(f.local / "skip.txt", "old-skip");
        STSYNC_CHECK(f.scan());
        f.controller.start_execution(f.execution());
        STSYNC_CHECK(Fixture::idle(f.controller));
        auto baseline = f.controller.baseline();
        baseline.revision = 12;
        STSYNC_CHECK(baseline.find("skip.txt") != nullptr);
        if (baseline.find("skip.txt") == nullptr) return;
        const auto skipped = baseline.find("skip.txt")->content;
        STSYNC_CHECK(BaselineStore(f.space).save(baseline));
        Fixture::write(f.local / "copy.txt", "new-copy");
        Fixture::write(f.local / "skip.txt", "new-local-skip");
        Fixture::write(f.peer / "skip.txt", "new-peer-skip");
        STSYNC_CHECK(f.scan());
        STSYNC_CHECK(f.controller.decide(QStringLiteral("skip.txt"), core::DecisionChoice::kSkip));
        f.controller.start_execution(f.execution());
        STSYNC_CHECK(Fixture::idle(f.controller));
        const auto saved = BaselineStore(f.space).load(mapping, "fixture-pair");
        STSYNC_CHECK_EQ(saved.mapping_id, std::string(mapping));
        STSYNC_CHECK_EQ(saved.device_pair, std::string("fixture-pair"));
        STSYNC_CHECK_EQ(saved.revision, std::uint64_t{13});
        STSYNC_CHECK_EQ(saved.entries.size(), std::size_t{2});
        STSYNC_CHECK(saved.find("skip.txt") != nullptr);
        if (saved.find("skip.txt") == nullptr) return;
        STSYNC_CHECK_EQ(saved.find("skip.txt")->content.digest.hex, skipped.digest.hex);
        STSYNC_CHECK_EQ(Fixture::read(f.peer / "copy.txt"), std::string("new-copy"));
        STSYNC_CHECK_EQ(Fixture::read(f.peer / "skip.txt"), std::string("new-peer-skip"));
        const auto history = BaselineStore(f.space).history();
        STSYNC_CHECK_EQ(history.applied.front().mapping_id, std::string(mapping));
        STSYNC_CHECK_EQ(history.applied.front().device_pair, std::string("fixture-pair"));
    }
}

STSYNC_TEST(sync_preflight_lifecycle_signal_can_destroy_controller_without_late_work) {
    Fixture f;
    Fixture::write(f.local / "a.txt", "source");
    for (bool destroyAtStart : {false, true}) {
        auto controller = std::make_unique<SyncController>();
        controller->set_data_space(f.preview().dataSpaceRoot);
        if (!destroyAtStart) {
            QObject::connect(controller.get(), &SyncController::previewReady, &f.controller,
                [&] { controller.reset(); });
            controller->start_preview(f.preview());
            QElapsedTimer timer; timer.start();
            while (controller && timer.elapsed() < 30000) {
                QCoreApplication::processEvents(); QThread::msleep(1);
            }
            STSYNC_CHECK(!controller);
        } else {
            controller->start_preview(f.preview());
            STSYNC_CHECK(Fixture::idle(*controller));
            auto request = f.execution();
            request.previewRevision = controller->preview_revision();
            for (const auto& row : controller->preview_records()) request.decisions.append(row);
            QObject::connect(controller.get(), &SyncController::executionStarted, &f.controller,
                [&] { controller.reset(); });
            controller->start_execution(request);
            STSYNC_CHECK(!controller);
            QCoreApplication::processEvents();
        }
        STSYNC_CHECK(fs::is_empty(f.peer));
        STSYNC_CHECK(f.metadataAbsent());
    }
}

STSYNC_TEST(sync_batch_decisions_preserve_revision_transaction_and_skipped_baseline) {
    Fixture f;
    Fixture::write(f.local / "conflict.txt", "old-conflict");
    Fixture::write(f.local / "delete.txt", "old-delete");
    STSYNC_CHECK(f.scan());
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    const auto initial = BaselineStore(f.space).load(f.mapping, "fixture-pair");
    STSYNC_CHECK(initial.find("delete.txt") != nullptr);
    if (!initial.find("delete.txt")) return;
    const auto old_deleted_digest = initial.find("delete.txt")->content.digest.hex;
    Fixture::write(f.local / "conflict.txt", "new-local");
    Fixture::write(f.peer / "conflict.txt", "new-remote");
    Fixture::write(f.local / "addition.txt", "independent-addition");
    fs::remove(f.local / "delete.txt");
    STSYNC_CHECK(f.scan());
    const auto stale = f.execution();
    const auto revision = f.controller.preview_revision();
    STSYNC_CHECK_EQ(f.controller.decide_batch({"conflict.txt", "delete.txt", "addition.txt", "missing"},
                                             core::DecisionChoice::kKeepRemote), 1);
    STSYNC_CHECK_EQ(f.controller.preview_revision(), revision + 1);
    f.controller.start_execution(stale);
    STSYNC_CHECK(!f.controller.busy());
    STSYNC_CHECK_EQ(Fixture::read(f.local / "conflict.txt"), std::string("new-local"));
    STSYNC_CHECK_EQ(f.controller.decide_batch({"delete.txt", "addition.txt"}, core::DecisionChoice::kSkip), 2);
    STSYNC_CHECK_EQ(f.controller.preview_revision(), revision + 2);
    SyncExecuteSummary summary;
    QObject::connect(&f.controller, &SyncController::executionFinished, &f.controller,
                     [&](const SyncExecuteSummary& value) { summary = value; });
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(summary.ok);
    STSYNC_CHECK_EQ(summary.copied, 1);
    STSYNC_CHECK_EQ(summary.deleted, 0);
    STSYNC_CHECK_EQ(Fixture::read(f.local / "conflict.txt"), std::string("new-remote"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "delete.txt"), std::string("old-delete"));
    STSYNC_CHECK(!fs::exists(f.local / "delete.txt"));
    STSYNC_CHECK(!fs::exists(f.peer / "addition.txt"));
    const auto saved = BaselineStore(f.space).load(f.mapping, "fixture-pair");
    STSYNC_CHECK(saved.find("addition.txt") == nullptr);
    STSYNC_CHECK(saved.find("delete.txt") != nullptr);
    if (saved.find("delete.txt")) STSYNC_CHECK_EQ(saved.find("delete.txt")->content.digest.hex, old_deleted_digest);
    STSYNC_CHECK(saved.find("conflict.txt") != nullptr);
    if (saved.find("conflict.txt")) STSYNC_CHECK_EQ(saved.find("conflict.txt")->content.digest.hex,
                                                 core::ContentDigest::from_bytes("new-remote").hex);
}

STSYNC_TEST(sync_named_decisions_revision_busy_cancel_and_destination_execution) {
    Fixture f;
    STSYNC_CHECK_EQ(f.controller.decide_batch({"a.txt"}, core::DecisionChoice::kKeepBothRenamed), 0);
    for (const auto& name : {"a.txt", "b.txt", "delete.txt", "a (2).txt"}) {
        Fixture::write(f.local / name, "old");
    }
    STSYNC_CHECK(f.scan());
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    for (const auto& name : {"a.txt", "b.txt"}) {
        Fixture::write(f.local / name, "new-local");
        Fixture::write(f.peer / name, "new-remote");
    }
    fs::remove(f.local / "delete.txt");
    Fixture::write(f.peer / "delete.txt", "modified-remote");
    STSYNC_CHECK(f.scan());
    const auto stale = f.execution();
    const auto revision = f.controller.preview_revision();
    STSYNC_CHECK_EQ(f.controller.decide_batch({"a.txt", "missing", "delete.txt", "b.txt"},
                                             core::DecisionChoice::kKeepBothRenamed), 2);
    STSYNC_CHECK_EQ(f.controller.preview_revision(), revision + 1);
    STSYNC_CHECK_EQ(f.controller.preview_pending_count(), 1);
    STSYNC_CHECK_EQ(f.controller.preview_executable_count(), 2);
    STSYNC_CHECK_EQ(f.controller.decide_batch({"missing", "delete.txt"},
                                             core::DecisionChoice::kKeepBothRenamed), 0);
    STSYNC_CHECK_EQ(f.controller.preview_revision(), revision + 1);
    f.controller.start_execution(stale);
    STSYNC_CHECK(!f.controller.busy());
    STSYNC_CHECK(!fs::exists(f.peer / "a (3).txt"));
    STSYNC_CHECK(f.controller.decide("delete.txt", core::DecisionChoice::kSkip));
    // Busy and cancellation-pending states must refuse both entry points.
    f.controller.start_preview(f.preview());
    const auto before_cancel = f.controller.preview_revision();
    STSYNC_CHECK(f.controller.busy());
    STSYNC_CHECK_EQ(f.controller.decide_batch({"a.txt"}, core::DecisionChoice::kKeepBothRenamed), 0);
    STSYNC_CHECK(!f.controller.decide("b.txt", core::DecisionChoice::kKeepLocal));
    f.controller.cancel();
    STSYNC_CHECK_EQ(f.controller.decide_batch({"a.txt"}, core::DecisionChoice::kKeepBothRenamed), 0);
    STSYNC_CHECK_EQ(f.controller.preview_revision(), before_cancel);
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(!fs::exists(f.peer / "a (3).txt"));
    STSYNC_CHECK(!fs::exists(f.peer / "b (2).txt"));
    STSYNC_CHECK(f.scan());
    STSYNC_CHECK_EQ(f.controller.decide_batch({"a.txt", "b.txt"}, core::DecisionChoice::kKeepBothRenamed), 2);
    STSYNC_CHECK(f.controller.decide("delete.txt", core::DecisionChoice::kSkip));
    SyncExecuteSummary summary;
    QObject::connect(&f.controller, &SyncController::executionFinished, &f.controller,
                     [&](const SyncExecuteSummary& value) { summary = value; });
    f.controller.start_execution(f.execution());
    STSYNC_CHECK(Fixture::idle(f.controller));
    STSYNC_CHECK(summary.ok);
    STSYNC_CHECK_EQ(summary.copied, 2);
    STSYNC_CHECK_EQ(summary.deleted, 0);
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "a.txt"), std::string("new-remote"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "b.txt"), std::string("new-remote"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "a (2).txt"), std::string("old"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "a (3).txt"), std::string("new-local"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "b (2).txt"), std::string("new-local"));
    STSYNC_CHECK_EQ(Fixture::read(f.peer / "delete.txt"), std::string("modified-remote"));
    STSYNC_CHECK(!fs::exists(f.local / "delete.txt"));
}

}  // namespace
}  // namespace stsync::desktop
