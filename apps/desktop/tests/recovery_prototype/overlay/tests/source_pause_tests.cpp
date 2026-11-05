#include <test_support.hpp>
#include "runtime/managed_source_pause.hpp"
#include "engine/toolchain.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>
#include <functional>
#include <thread>

namespace stsync::desktop {
struct ManagedSourcePauseTestAccess {
    static void set_handle(TavernRunner& runner, std::shared_ptr<ProcessHandle> handle) {
        runner.m_process = std::move(handle);
    }
    static QString guarded_stop(TavernRunner& runner, const StoredRunState& expected) {
        runner.m_stopGuard = expected;
        const auto error = runner.stop(false);
        runner.m_stopGuard.reset();
        return error;
    }
};
}

namespace {
using namespace stsync::desktop;
namespace protocol = stsync::protocol;
using Phase = ManagedSourcePause::Phase;

bool await(const std::function<bool()>& done) {
    QElapsedTimer timer; timer.start();
    while (!done() && timer.elapsed() < 8000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return done();
}
struct Fixture {
    QTemporaryDir temp;
    RunStore store{path_from_utf8((temp.path() + "/state").toStdString())};
    TaskController tasks;
    TavernRunner runner{store};
    TavernLaunchSpec spec;
    Fixture() {
        QDir().mkpath(temp.path() + "/source/data");
        spec.instance_id = "pause-fixture";
        spec.instance_directory = path_from_utf8((temp.path() + "/source").toStdString());
        spec.data_directory = spec.instance_directory / "data";
        spec.executable = spec.instance_directory / "never-executed";
        spec.entry_relative_path = "server.js";
        spec.port = 0;
        runner.set_spec(spec, true);
    }
    QString root() const { return QFileInfo(QString::fromStdString(path_to_utf8(spec.instance_directory))).canonicalFilePath(); }
    bool begin(ManagedSourcePause& pause) { return pause.begin("fixture-job", "pause-fixture", root()); }
    bool held(ManagedSourcePause& pause) {
        return await([&] { return pause.phase() == Phase::ManagedStopped || !runner.busy(); }) && pause.phase() == Phase::ManagedStopped;
    }
    bool drained() { return await([&] { return !runner.busy() && !tasks.busy() && !runner.maintenance(); }); }
};
ManagedPauseBinding binding() {
    ManagedPauseBinding b;
    b.task_id = "job";
    b.before.session = "session"; b.before.instance = "instance";
    b.before.source_root = "/source"; b.before.data_root = "/data";
    b.before.spec_revision = 3; b.before.generation = 4;
    b.before.intent_version = 8; b.before.intent = RunIntent::kRunning;
    b.before.process = {1234, 5678, "fixture", {}, {}};
    b.before.phase = InstanceState::kRunning;
    b.before.process_state = ManagedProcessState::MatchingLive;
    b.before.owned_handle = true; b.before.intent_present = b.before.record_present = true;
    b.stopped_intent_version = 9;
    b.stopped_store_fingerprint = "stopped-store";
    return b;
}
ManagedPauseFacts stopped(const ManagedPauseBinding& b) {
    auto c = b.before;
    c.intent = RunIntent::kStopped; c.intent_version = b.stopped_intent_version;
    c.phase = InstanceState::kStopped; c.process_state = ManagedProcessState::ProvenGone;
    c.store_fingerprint = b.stopped_store_fingerprint;
    return c;
}
bool write(const std::filesystem::path& path, const QByteArray& data) {
    QFile file(QString::fromStdString(path_to_utf8(path)));
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(data) == data.size();
}
}

STSYNC_TEST(source_pause_binding_rejects_stale_or_unknown_facts) {
    const auto b = binding(); const auto c = stopped(b);
    STSYNC_CHECK(managed_pause_matches(b, c));
    STSYNC_CHECK(managed_pause_restore_eligible(b, c));
    const std::vector<std::function<void(ManagedPauseFacts&)>> changes{
        [](auto& f) { f.session += "new"; }, [](auto& f) { f.instance += "new"; },
        [](auto& f) { f.source_root += "new"; }, [](auto& f) { f.data_root += "new"; },
        [](auto& f) { ++f.spec_revision; }, [](auto& f) { ++f.generation; },
        [](auto& f) { ++f.intent_version; }, [](auto& f) { f.intent = RunIntent::kRunning; },
        [](auto& f) { ++f.process.pid; }, [](auto& f) { ++f.process.creation_time_ticks; },
        [](auto& f) { f.process.platform += "new"; }, [](auto& f) { f.busy = true; },
        [](auto& f) { f.phase = InstanceState::kFaulted; },
        [](auto& f) { f.process_state = ManagedProcessState::Unknown; },
        [](auto& f) { f.process_state = ManagedProcessState::MatchingLive; },
        [](auto& f) { f.intent_present = false; }, [](auto& f) { f.store_fingerprint = "removed"; }
    };
    for (const auto& change : changes) { auto stale = c; change(stale); STSYNC_CHECK(!managed_pause_matches(b, stale)); }
    auto old = b; old.before.intent = RunIntent::kStopped;
    STSYNC_CHECK(!managed_pause_restore_eligible(old, c));
    old = b; old.before.owned_handle = false;
    STSYNC_CHECK(!managed_pause_restore_eligible(old, c));
}

STSYNC_TEST(source_pause_holds_both_gates_without_enabling_snapshot_or_restart) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
    auto receipt = pause.receipt(); STSYNC_CHECK(receipt.has_value()); if (!receipt) return;
    STSYNC_CHECK(receipt->valid()); STSYNC_CHECK(!receipt->external_writers_excluded());
    STSYNC_CHECK(!pause.restoration_eligible());
    STSYNC_CHECK(f.runner.maintenance()); STSYNC_CHECK(f.tasks.busy());
    STSYNC_CHECK(!f.runner.request_start()); STSYNC_CHECK(!f.runner.request_recover());
    STSYNC_CHECK(!f.runner.start(false).isEmpty());
    STSYNC_CHECK(f.runner.recover().action == RunReconcileAction::kStayStopped);
    STSYNC_CHECK(!f.runner.set_maintenance(true)); STSYNC_CHECK(f.runner.set_maintenance(false));
    STSYNC_CHECK(f.runner.maintenance());
    auto other = f.spec; other.instance_id = "other"; f.runner.set_spec(other, true);
    STSYNC_CHECK_EQ(f.runner.spec()->instance_id, f.spec.instance_id);
    STSYNC_CHECK(!f.runner.set_service_port(2222).isEmpty());
    ManagedSourcePause second(f.runner, f.tasks); STSYNC_CHECK(!f.begin(second));
    TaskController other_tasks; ManagedSourcePause other_gate(f.runner, other_tasks);
    STSYNC_CHECK(!f.begin(other_gate)); STSYNC_CHECK(!other_tasks.busy());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(f.drained());
    STSYNC_CHECK(f.store.load(f.spec.instance_id).intent.intent == RunIntent::kStopped);
    STSYNC_CHECK(f.runner.status().state == InstanceState::kStopped);
}

STSYNC_TEST(source_pause_existing_maintenance_and_wrong_instance_refuse_acquisition) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(!pause.begin("job", "other", f.root()));
    STSYNC_CHECK(!pause.begin("job", "pause-fixture", f.root() + "/other"));
    STSYNC_CHECK(f.runner.set_maintenance(true)); STSYNC_CHECK(!f.begin(pause));
    STSYNC_CHECK(!f.tasks.busy()); STSYNC_CHECK(f.runner.maintenance());
    STSYNC_CHECK(f.runner.set_maintenance(false));
    STSYNC_CHECK(f.tasks.reserve_external("other")); STSYNC_CHECK(!f.begin(pause));
    f.tasks.finish_external("other", {});
}

STSYNC_TEST(source_pause_cancellation_at_every_async_boundary_drains_before_unlock) {
    for (const auto phase : {Phase::Checking, Phase::Stopping, Phase::Verifying}) {
        Fixture f; ManagedSourcePause pause(f.runner, f.tasks); bool requested = false;
        const auto connection = QObject::connect(&f.runner, &TavernRunner::state_changed, &f.tasks,
            [&](const TavernStatus&) {
                if (!requested && pause.phase() == phase && f.runner.busy()) {
                    requested = true; f.tasks.request_cancel(f.tasks.active_task_id()); pause.cancel();
                    STSYNC_CHECK(f.runner.maintenance()); STSYNC_CHECK(f.tasks.busy());
                }
            });
        STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.drained());
        STSYNC_CHECK(requested); STSYNC_CHECK(pause.phase() == Phase::Cancelled);
        STSYNC_CHECK(!pause.receipt()); STSYNC_CHECK(!f.runner.status().process_live);
        QObject::disconnect(connection);
    }
}

STSYNC_TEST(source_pause_task_cancel_revokes_immediately_and_cannot_revive_after_reset) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
    auto receipt = pause.receipt(); STSYNC_CHECK(receipt.has_value()); if (!receipt) return;
    const auto id = f.tasks.active_task_id(); f.tasks.request_cancel(id);
    STSYNC_CHECK(!receipt->valid());
    f.tasks.finish_external(id, {});
    STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(f.drained());
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
    STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_pause_destroyed_coordinator_keeps_gates_until_runner_drains) {
    Fixture f;
    auto pause = std::make_unique<ManagedSourcePause>(f.runner, f.tasks);
    STSYNC_CHECK(f.begin(*pause)); STSYNC_CHECK(f.runner.busy());
    pause.reset(); STSYNC_CHECK(f.runner.maintenance()); STSYNC_CHECK(f.tasks.busy());
    STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_pause_manual_stop_revokes_old_receipt_and_delays_unlock) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
    auto receipt = pause.receipt(); STSYNC_CHECK(receipt.has_value()); if (!receipt) return;
    STSYNC_CHECK(f.runner.request_stop(true));
    STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(f.runner.maintenance()); STSYNC_CHECK(f.tasks.busy());
    STSYNC_CHECK(f.drained()); STSYNC_CHECK(pause.phase() == Phase::Invalidated);
    STSYNC_CHECK(f.store.load(f.spec.instance_id).intent.intent_version > receipt->binding().stopped_intent_version);
}

STSYNC_TEST(source_pause_queued_manual_stop_never_releases_during_following_operation) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks); bool queued = false;
    auto connection = QObject::connect(&f.runner, &TavernRunner::state_changed, &f.tasks, [&](const TavernStatus&) {
        if (!queued && pause.phase() == Phase::Stopping && f.runner.busy()) {
            queued = true; STSYNC_CHECK(f.runner.request_stop(true));
        }
        if (queued && f.runner.busy()) { STSYNC_CHECK(f.tasks.busy()); STSYNC_CHECK(f.runner.maintenance()); }
    });
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.drained()); STSYNC_CHECK(queued);
    STSYNC_CHECK(!pause.receipt()); STSYNC_CHECK(pause.phase() == Phase::Failed);
    QObject::disconnect(connection);
}

STSYNC_TEST(source_pause_store_missing_corrupt_or_changed_invalidates_receipt) {
    for (int variant = 0; variant != 5; ++variant) {
        Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
        STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
        auto receipt = pause.receipt(); STSYNC_CHECK(receipt.has_value()); if (!receipt) continue;
        if (variant == 0) STSYNC_CHECK(QFile::remove(QString::fromStdString(path_to_utf8(f.store.file_for(f.spec.instance_id)))));
        else if (variant == 1) STSYNC_CHECK(write(f.store.file_for(f.spec.instance_id), "{}"));
        else if (variant == 2) STSYNC_CHECK(write(f.store.file_for(f.spec.instance_id), "broken"));
        else {
            auto intent = f.store.load(f.spec.instance_id).intent;
            if (variant == 3) ++intent.last_generation; else ++intent.intent_version;
            STSYNC_CHECK(f.store.save_intent(f.spec.instance_id, intent));
        }
        STSYNC_CHECK(!pause.validate()); STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(f.drained());
    }
}

STSYNC_TEST(source_pause_timer_detects_store_changes_without_polling_receipt) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
    auto receipt = pause.receipt(); STSYNC_CHECK(receipt.has_value()); if (!receipt) return;
    STSYNC_CHECK(write(f.store.file_for(f.spec.instance_id), "{}"));
    STSYNC_CHECK(await([&] { return !receipt->valid(); })); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_pause_stop_worker_rejects_store_change_before_touching_intent) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks); bool changed = false;
    auto connection = QObject::connect(&f.runner, &TavernRunner::state_changed, &f.tasks, [&](const TavernStatus&) {
        if (!changed && pause.phase() == Phase::Stopping && f.runner.busy()) {
            changed = true; RunIntentState intent; intent.intent_version = 77;
            STSYNC_CHECK(f.store.save_intent(f.spec.instance_id, intent));
        }
    });
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.drained()); STSYNC_CHECK(changed);
    STSYNC_CHECK(pause.phase() == Phase::Failed); STSYNC_CHECK(!pause.receipt());
    STSYNC_CHECK_EQ(f.store.load(f.spec.instance_id).intent.intent_version, std::uint64_t{77});
    QObject::disconnect(connection);
}

STSYNC_TEST(source_pause_wrong_record_scope_and_adopted_live_process_never_stop) {
    for (int variant = 0; variant != 5; ++variant) {
        Fixture f;
        RunIntentState intent; intent.intent = RunIntent::kRunning; intent.last_generation = 1; intent.intent_version = 2;
        STSYNC_CHECK(f.store.save_intent(f.spec.instance_id, intent));
        RunRecord record; record.instance_id = f.spec.instance_id; record.generation = 1; record.intent_version = 2;
        record.process = current_process_identity(); record.working_directory = path_to_utf8(f.spec.instance_directory);
        record.entry_relative_path = f.spec.entry_relative_path; record.port = 0;
        if (variant == 0) record.instance_id = "wrong-instance";
        if (variant == 1) record.working_directory = path_to_utf8(f.spec.data_directory);
        if (variant == 2) record.entry_relative_path = "wrong.js";
        if (variant == 3) record.port = 12345;
        STSYNC_CHECK(f.store.save_record(record));
        if (variant == 0) {
            QFile source(QString::fromStdString(path_to_utf8(f.store.file_for(record.instance_id))));
            STSYNC_CHECK(source.open(QIODevice::ReadOnly));
            const auto data = source.readAll();
            // Preserve a valid intent while injecting a record whose instance differs.
            auto json = protocol::parse_json(data.toStdString()); STSYNC_CHECK(json.has_value());
            if (!json) continue;
            auto members = json->as_object(); members.emplace_back("intent", run_intent_to_json(intent));
            STSYNC_CHECK(write(f.store.file_for(f.spec.instance_id), QByteArray::fromStdString(protocol::write_canonical(protocol::JsonValue::object(members)))));
        }
        QFile beforeFile(QString::fromStdString(path_to_utf8(f.store.file_for(f.spec.instance_id))));
        STSYNC_CHECK(beforeFile.open(QIODevice::ReadOnly)); const auto beforeBytes = beforeFile.readAll(); beforeFile.close();
        ManagedSourcePause pause(f.runner, f.tasks);
        STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.drained()); STSYNC_CHECK(!pause.receipt());
        STSYNC_CHECK(process_identity_live(record.process));
        QFile afterFile(QString::fromStdString(path_to_utf8(f.store.file_for(f.spec.instance_id))));
        STSYNC_CHECK(afterFile.open(QIODevice::ReadOnly)); STSYNC_CHECK(afterFile.readAll() == beforeBytes);
        std::string loadError; const auto stored = f.store.load(f.spec.instance_id, &loadError);
        if (variant == 0) STSYNC_CHECK(!loadError.empty()); // Wrong-instance documents are not trusted parsed state.
        else STSYNC_CHECK(loadError.empty() && stored.intent.intent == RunIntent::kRunning);
    }
}

STSYNC_TEST(source_pause_wrong_thread_calls_are_rejected_without_mutation) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.begin(pause)); STSYNC_CHECK(f.held(pause));
    bool rejected = false;
    std::thread other([&] {
        rejected = !pause.validate() && !pause.release() && !pause.receipt() && !pause.restoration_eligible();
        pause.cancel();
    }); other.join();
    STSYNC_CHECK(rejected); STSYNC_CHECK(pause.validate()); STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_pause_runner_and_task_destruction_revoke_and_release_safely) {
    {
        Fixture f; auto runner = std::make_unique<TavernRunner>(f.store); runner->set_spec(f.spec, true);
        ManagedSourcePause pause(*runner, f.tasks);
        STSYNC_CHECK(pause.begin("job", "pause-fixture", f.root()));
        runner.reset();
        STSYNC_CHECK(await([&] { return !f.tasks.busy(); })); STSYNC_CHECK(!pause.receipt());
    }
    {
        Fixture f; auto tasks = std::make_unique<TaskController>();
        ManagedSourcePause pause(f.runner, *tasks);
        STSYNC_CHECK(f.begin(pause)); tasks.reset();
        STSYNC_CHECK(await([&] { return !f.runner.busy() && !f.runner.maintenance(); }));
        STSYNC_CHECK(!pause.receipt());
    }
}

STSYNC_TEST(source_pause_completed_reservation_never_reuses_its_cancel_token) {
    TaskController tasks;
    STSYNC_CHECK(tasks.reserve_external("first"));
    auto old = tasks.cancellation_token();
    tasks.request_cancel("first");
    bool revoked_during_finished = false;
    const auto connection = QObject::connect(&tasks, &TaskController::finished, &tasks,
        [&](const QString&, const TaskController::Outcome&) {
            revoked_during_finished = old->load();
            STSYNC_CHECK(tasks.cancellation_token() != old);
            STSYNC_CHECK(tasks.reserve_external("second"));
            STSYNC_CHECK(!tasks.cancel_requested());
            STSYNC_CHECK(old->load());
        });
    tasks.finish_external("first", {});
    STSYNC_CHECK(revoked_during_finished); STSYNC_CHECK(old->load());
    QObject::disconnect(connection); tasks.finish_external("second", {});
    STSYNC_CHECK(old->load());
}

namespace {
struct HandleEffects { int stops{0}; int destructions{0}; };
struct DestructorEffectHandle final : ProcessHandle {
    std::shared_ptr<HandleEffects> effects;
    DestructorEffectHandle(const ChildProcess& child, std::shared_ptr<HandleEffects> state)
        : effects(std::move(state)) { m_child = child; }
    ~DestructorEffectHandle() override { ++effects->destructions; }
    bool is_running() override { return true; }
    int exit_code() const override { return 0; }
    bool request_stop(std::uint32_t) override { ++effects->stops; return true; }
    bool force_stop() override { ++effects->stops; return true; }
};
std::weak_ptr<ProcessHandle> attach_exited_handle(Fixture& f, const std::shared_ptr<HandleEffects>& effects) {
    RunIntentState intent; intent.last_generation = 1;
    STSYNC_CHECK(f.store.save_intent(f.spec.instance_id, intent));
    RunRecord record; record.instance_id = f.spec.instance_id; record.generation = 1;
    record.process = current_process_identity(); ++record.process.creation_time_ticks;
    record.working_directory = path_to_utf8(f.spec.instance_directory);
    record.entry_relative_path = f.spec.entry_relative_path;
    STSYNC_CHECK(f.store.save_record(record));
    ChildProcess child; child.identity = record.process; child.working_directory = f.spec.instance_directory;
    auto handle = std::make_shared<DestructorEffectHandle>(child, effects);
    std::weak_ptr<ProcessHandle> weak = handle;
    ManagedSourcePauseTestAccess::set_handle(f.runner, std::move(handle));
    return weak; // The runner is the only strong owner after this function.
}
}

STSYNC_TEST(source_pause_existing_handle_is_rejected_without_destructor_side_effects) {
    const auto effects = std::make_shared<HandleEffects>();
    {
        Fixture f; const auto weak = attach_exited_handle(f, effects);
        const auto before = f.store.load(f.spec.instance_id);
        {
            ManagedSourcePause pause(f.runner, f.tasks);
            const bool began = f.begin(pause);
            if (began) f.held(pause); // Also exercises the unsafe pre-fix path in the red test.
            STSYNC_CHECK(!began);
            pause.cancel();
            STSYNC_CHECK(!pause.receipt());
            STSYNC_CHECK(!f.runner.busy());
            STSYNC_CHECK(!weak.expired());
            STSYNC_CHECK_EQ(effects->destructions, 0);
            STSYNC_CHECK_EQ(effects->stops, 0);
        }
        STSYNC_CHECK(f.drained());
        STSYNC_CHECK(!weak.expired()); STSYNC_CHECK_EQ(effects->destructions, 0);
        const auto after = f.store.load(f.spec.instance_id);
        STSYNC_CHECK(after.record_present);
        STSYNC_CHECK(run_intent_to_json(before.intent) == run_intent_to_json(after.intent));
        if (before.record && after.record) STSYNC_CHECK(run_record_to_json(*before.record) == run_record_to_json(*after.record));
    }
    // Normal runner ownership teardown is deliberately outside the coordinator.
    STSYNC_CHECK_EQ(effects->destructions, 1); STSYNC_CHECK_EQ(effects->stops, 0);
}

STSYNC_TEST(source_pause_stop_guard_refuses_handle_before_writes_or_destruction) {
    const auto effects = std::make_shared<HandleEffects>();
    {
        Fixture f; const auto weak = attach_exited_handle(f, effects);
        const auto before = f.store.load(f.spec.instance_id);
        const auto error = ManagedSourcePauseTestAccess::guarded_stop(f.runner, before);
        STSYNC_CHECK(!error.isEmpty()); STSYNC_CHECK(!weak.expired());
        STSYNC_CHECK_EQ(effects->destructions, 0); STSYNC_CHECK_EQ(effects->stops, 0);
        const auto after = f.store.load(f.spec.instance_id);
        STSYNC_CHECK(after.record_present);
        STSYNC_CHECK(run_intent_to_json(before.intent) == run_intent_to_json(after.intent));
        if (before.record && after.record) STSYNC_CHECK(run_record_to_json(*before.record) == run_record_to_json(*after.record));
    }
    STSYNC_CHECK_EQ(effects->destructions, 1); STSYNC_CHECK_EQ(effects->stops, 0);
}
