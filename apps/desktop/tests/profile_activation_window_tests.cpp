#include "main_window.hpp"
#include "app/settings.hpp"
#include "app/native_connection_coordinator.hpp"
#include "pages/native_connection_dialog.hpp"
#include "runtime/verification_policy.hpp"
#include "runtime/managed_process_probe.hpp"
#include "engine/transaction.hpp"
#include "onboarding/setup_dialog.hpp"
#include <QAbstractButton>
#include <QLineEdit>
#include <QApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QThread>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace stsync::desktop;
namespace fs = std::filesystem;
namespace core = stsync::core;
#define CHECK(c) do { if (!(c)) throw std::runtime_error(std::string("Profile activation test line ") + std::to_string(__LINE__) + ": " #c); } while (false)
static QString q(const fs::path& p) { return QString::fromStdString(path_to_utf8(p)); }
static void write(const fs::path& p, const std::string& bytes) {
    fs::create_directories(p.parent_path()); std::ofstream stream(p, std::ios::binary); stream << bytes;
    CHECK(stream.good());
}
static std::string read(const fs::path& p) {
    std::ifstream stream(p, std::ios::binary); CHECK(stream.good());
    return std::string(std::istreambuf_iterator<char>(stream), {});
}
static void pump(const std::function<bool()>& done) {
    QElapsedTimer elapsed; elapsed.start();
    while (!done() && elapsed.elapsed() < 15000) { QApplication::processEvents(); QThread::msleep(1); }
    CHECK(done());
}
static Profile profile(const fs::path& root) {
    Profile p; p.profile_id = "activation-profile"; p.data_space_root = path_to_utf8(root);
    p.scope.kind = core::ScopeKind::kWholeMaterialSpace;
    TavernInstance instance; instance.instance_id = "fixture"; instance.relative_path = "tavern";
    instance.entry_relative_path = "server.js"; instance.data_relative_path = "data"; instance.active = true;
    p.instances.push_back(instance);
    ProfileMapping mapping; mapping.mapping_id = "activation-map"; mapping.device_id = "fixture-peer"; mapping.device_name = "Fixture peer";
    mapping.range.mapping_id = mapping.mapping_id; mapping.range.source_relative = "data";
    mapping.range.target_relative = "data"; mapping.range.enabled = true; p.mappings.push_back(mapping);
    CHECK(validate_profile(p).ok()); return p;
}
namespace stsync::desktop {
// Synthetic facts only: no OS process, service probe or peer connection.
struct ManagedSourcePauseTestAccess {
    struct RetainedProcess final : ProcessHandle {
        bool is_running() override { return false; }
        int exit_code() const override { return 0; }
        bool request_stop(std::uint32_t) override { return false; }
        bool force_stop() override { return false; }
    };
    struct GuardProcess final : ProcessHandle {
        int stopCalls=0, forceCalls=0;
        explicit GuardProcess(const RunRecordIdentity& identity) { m_child.identity=identity; m_child.started=true; }
        bool is_running() override { return true; }
        int exit_code() const override { return 0; }
        bool request_stop(std::uint32_t) override { ++stopCalls; return false; }
        bool force_stop() override { ++forceCalls; return false; }
    };
    static std::shared_ptr<GuardProcess> guardProcess(TavernRunner& runner, const RunRecordIdentity& identity,
                                                     const RunIntentState& intent, const RunRecord& receipt) {
        auto handle=std::make_shared<GuardProcess>(identity);
        runner.m_process=handle; runner.m_intent=intent; runner.m_record=receipt;
        return handle;
    }
    static bool holds(const TavernRunner& runner, const std::shared_ptr<GuardProcess>& handle) {
        return runner.m_process==handle;
    }
    static void clearFakeProcess(TavernRunner& runner) { runner.m_process.reset(); }
    static void busy(TavernRunner& runner, bool value) { runner.m_asyncBusy = value; }
    static std::uint64_t revision(const TavernRunner& runner) { return runner.m_specRevision; }
    static void retained(TavernRunner& runner, bool value) {
        runner.m_process = value ? std::make_shared<RetainedProcess>() : nullptr;
    }
};
struct NativeReceiveWindowTestAccess {
    static void deployment(NativeConnectionDialog& view, bool value) { view.m_deploymentActive = value; }
    static void disconnectPending(NativeConnectionDialog& view, bool value) { view.m_disconnect_pending = value; }
};
}
struct Fixture {
    fs::path base, a, b, peer, file;
    std::unique_ptr<MainWindow> window;
    explicit Fixture(const fs::path& root, bool initial = true)
        : base(root), a(root/"A"), b(root/"B"), peer(root/"peer"), file(root/"profile.json") {
        fs::create_directories(a/"data"); fs::create_directories(b/"data"); fs::create_directories(peer);
        if (initial) CHECK(ProfileStore(file).save(profile(a)).ok);
        window = std::make_unique<MainWindow>(nullptr, q(file));
        // Do not let the constructor's queued TavernPage activation introduce
        // an unrelated runner refresh into sync-idle activation assertions.
        window->showPageByKey("settings"); QApplication::processEvents();
        pump([&] { return !window->tavernRunner()->busy(); });
    }
    SyncController* controller() { return window->syncController(); }
    void bound(const fs::path& root) {
        CHECK(fs::path(window->profile().data_space_root) == fs::canonical(root));
        CHECK(fs::path(window->syncPage()->profile().data_space_root) == fs::canonical(root));
        CHECK(controller()->data_space() == q(fs::canonical(root)));
    }
    SyncPreviewRequest preview(const fs::path& root) {
        SyncPreviewRequest request; request.mappingRange = profile(root).mappings.front().range;
        request.mappingId = "activation-map"; request.devicePair = "fixture-peer";
        request.sourceRoot = q((fs::canonical(root)/"data").lexically_normal());
        request.targetRoot = q(peer); request.dataSpaceRoot = q(fs::canonical(root));
        return request;
    }
    void scan(const fs::path& root) {
        controller()->start_preview(preview(root)); pump([&] { return !controller()->busy(); });
        CHECK(controller()->has_preview() && controller()->preview_problems().isEmpty());
    }
    SyncExecuteRequest execution(const fs::path& root) {
        const auto p = preview(root); SyncExecuteRequest e;
        e.mappingId=p.mappingId; e.devicePair=p.devicePair; e.sourceRoot=p.sourceRoot;
        e.targetRoot=p.targetRoot; e.dataSpaceRoot=p.dataSpaceRoot; e.taskId="activation-execute";
        e.previewRevision=controller()->preview_revision();
        for (const auto& record : controller()->preview_records()) e.decisions.push_back(record);
        return e;
    }
};
static void firstSaveAndIsolation(const fs::path& root) {
    Fixture f(root, false); CHECK(f.controller()->data_space().isEmpty());
    CHECK(f.window->saveProfile(profile(f.a))); f.bound(f.a);
    core::Baseline old; old.mapping_id="activation-map"; old.device_pair="fixture-peer"; old.revision=12;
    core::BaselineEntry entry; const std::string previous="previous confirmed peer";
    entry.content.size_bytes=previous.size(); entry.content.digest=core::ContentDigest::from_bytes(previous);
    entry.revision=12; entry.last_task_id="old-A"; old.entries["item.txt"]=entry;
    CHECK(BaselineStore(f.a).save(old)); const auto oldBytes=read(BaselineStore(f.a).baseline_path(old.mapping_id));
    write(f.b/"data/item.txt", "new B local"); write(f.peer/"item.txt",previous);
    CHECK(f.window->saveProfile(profile(f.b))); f.bound(f.b);
    f.window->syncPage()->setPeerRoot(q(f.peer)); CHECK(f.window->syncPage()->requestPreview());
    pump([&] { return !f.controller()->busy(); });
    CHECK(f.controller()->has_preview() && f.controller()->preview_problems().isEmpty());
    CHECK(f.controller()->preview_records().size()==1);
    CHECK(f.controller()->preview_records().front().action==core::SyncAction::kConflictSameName);
    CHECK(f.controller()->decide("item.txt",core::DecisionChoice::kKeepLocal));
    SyncExecuteSummary result; bool finished=false;
    QObject::connect(f.controller(), &SyncController::executionFinished, f.window.get(),
        [&](const SyncExecuteSummary& value) { result=value; finished=true; });
    QObject::connect(f.controller(), &SyncController::executionFailed, f.window.get(),
        [&](const QString& message) { result.failure=message; });
    f.controller()->start_execution(f.execution(f.b)); pump([&] { return !f.controller()->busy(); });
    if (!finished || !result.ok || result.copied != 1)
        std::cerr << "Synthetic sync diagnostic: finished=" << finished << " copied=" << result.copied
                  << " failure=" << result.failure.toStdString() << '\n';
    CHECK(finished && result.ok && result.copied==1); CHECK(read(f.peer/"item.txt")=="new B local");
    const auto journalRelative = relative_inside(path_to_utf8(f.b), result.journal.toStdString());
    CHECK(journalRelative && !journalRelative->empty());
    CHECK(fs::is_regular_file(path_from_utf8(result.journal.toStdString())));
    CHECK(read(BaselineStore(f.a).baseline_path(old.mapping_id))==oldBytes);
    CHECK(fs::exists(BaselineStore(f.b).directory()));
    CHECK(!BaselineStore(f.b).stored_mappings().empty());
    CHECK(!fs::exists(tx_journal_path(f.a,"activation-execute")));
    std::cout << "PASS first save, A-to-B conflict isolation, execution journal/baseline in B\n";
}
static void busyReentry(const fs::path& root, bool execute) {
    Fixture f(root); write(f.a/"data/a.txt","A content"); write(f.b/"data/b.txt","B content");
    const auto persisted=read(f.file); bool switched=false, published=false;
    if (execute) f.scan(f.a);
    const auto resultPublished=[&] {
        CHECK(f.controller()->busy()); CHECK(!f.window->saveProfile(profile(f.b)));
        CHECK(read(f.file)==persisted); f.bound(f.a); published=true;
    };
    if (execute) QObject::connect(f.controller(), &SyncController::executionFinished, f.window.get(),
        [&](const SyncExecuteSummary& result) { CHECK(result.ok); resultPublished(); });
    else QObject::connect(f.controller(), &SyncController::previewReady, f.window.get(),
        [&](const QString&, int) { if (!switched) resultPublished(); });
    QObject::connect(f.controller(), &SyncController::busyChanged, f.window.get(), [&](bool busy) {
        if (busy || switched) return;
        CHECK(published); switched=true;
        const bool saved=f.window->saveProfile(profile(f.b));
        if(!saved) std::cerr << "idle activation: " << f.window->settingsPage()->profileSaveError().toStdString()
            << " runner busy=" << f.window->tavernRunner()->busy() << " maintenance=" << f.window->tavernRunner()->maintenance()
            << " state=" << static_cast<int>(f.window->tavernRunner()->status().state)
            << " intent=" << static_cast<int>(f.window->tavernRunner()->intent().intent)
            << " can_reconfigure=" << f.window->tavernRunner()->can_reconfigure()
            << " task_busy=" << f.window->taskController()->busy() << '\n';
        CHECK(saved); f.bound(f.b);
        CHECK(!f.controller()->has_preview()); f.controller()->start_preview(f.preview(f.b));
    });
    if (execute) f.controller()->start_execution(f.execution(f.a)); else f.controller()->start_preview(f.preview(f.a));
    CHECK(f.controller()->busy()); CHECK(!f.window->saveProfile(profile(f.b)));
    CHECK(!f.controller()->set_data_space(q(f.b))); CHECK(read(f.file)==persisted); f.bound(f.a);
    pump([&] { return switched && !f.controller()->busy(); }); f.bound(f.b);
    CHECK(f.controller()->has_preview());
    bool foundB=false; for (const auto& record : f.controller()->preview_records()) if(record.path=="b.txt") foundB=true;
    CHECK(foundB); QApplication::processEvents(); f.bound(f.b);
    std::cout << "PASS busy " << (execute ? "execution" : "preview") << " refusal, idle switch, no stale publication\n";
}
static void journalRefusal(const fs::path& root, bool malformed) {
    Fixture f(root); write(f.peer/"item.txt","peer stays untouched");
    const auto journal=tx_journal_path(f.b,"unfinished");
    if (malformed) write(journal,"malformed synthetic journal\n");
    else {
        TxHeader header; header.task_id="unfinished"; header.mapping_id="activation-map";
        header.device_pair="fixture-peer"; header.source_root=path_to_utf8(f.b/"data"); header.target_root=path_to_utf8(f.peer);
        CHECK(append_tx_header(journal,header));
        const auto backup=tx_backup_root(f.b,"unfinished")/"item.txt"; write(backup,"old backed-up bytes");
        TxEntry entry; entry.path="item.txt"; entry.action="copy_local_to_remote";
        entry.phase=TxPhase::kBackedUp; entry.backup_path=path_to_utf8(backup);
        CHECK(append_tx_entry(journal,header,entry));
    }
    const auto journalBytes=read(journal), fileBytes=read(f.file);
    CHECK(!f.window->saveProfile(profile(f.b))); f.bound(f.a);
    CHECK(read(f.file)==fileBytes && read(journal)==journalBytes && read(f.peer/"item.txt")=="peer stays untouched");
    const auto candidate=f.base/"candidate.json"; CHECK(ProfileStore(candidate).save(profile(f.b)).ok);
    f.window->setProfileFile(q(candidate)); CHECK(f.window->profileFile()==q(f.file)); f.bound(f.a);
    CHECK(read(journal)==journalBytes);
    MainWindow startup(nullptr,q(candidate)); CHECK(startup.profile().data_space_root.empty());
    CHECK(startup.syncController()->data_space().isEmpty()); CHECK(startup.syncPage()->profile().data_space_root.empty());
    CHECK(read(journal)==journalBytes && read(f.peer/"item.txt")=="peer stays untouched");
    // Reload also uses the candidate gate, preserving the currently active A.
    CHECK(ProfileStore(f.file).save(profile(f.b)).ok); const auto rejectedDisk=read(f.file);
    CHECK(!f.window->reloadProfile()); f.bound(f.a); CHECK(read(f.file)==rejectedDisk && read(journal)==journalBytes);
    std::cout << "PASS " << (malformed?"malformed":"unfinished") << " journal blocks save/reload/file switch/startup without recovery writes\n";
}
static void unreadableJournalAndFinished(const fs::path& root) {
    Fixture f(root); const auto bytes=read(f.file);
    const auto journal=tx_journal_path(f.b,"not-a-readable-file");
    // A directory at the journal filename fails deterministically even under
    // privileged CI users, unlike chmod-based permission fixtures.
    fs::create_directories(journal); write(journal/"sentinel","keep directory");
    CHECK(!f.window->saveProfile(profile(f.b))); f.bound(f.a);
    CHECK(read(f.file)==bytes && read(journal/"sentinel")=="keep directory");
    fs::remove_all(journal);
    TxHeader header; header.task_id="closed"; header.mapping_id="activation-map";
    header.source_root=path_to_utf8(f.b/"data"); header.target_root=path_to_utf8(f.peer);
    const auto closed=tx_journal_path(f.b,"closed");
    CHECK(append_tx_header(closed,header)); CHECK(append_tx_finish(closed,header,false,{}));
    const auto closedBytes=read(closed); CHECK(f.window->saveProfile(profile(f.b))); f.bound(f.b);
    CHECK(read(closed)==closedBytes);
    std::cout << "PASS unreadable journal shape refusal; completed journal activation is read-only\n";
}
static void persistenceAndPaths(const fs::path& root) {
    Fixture f(root); const auto bytes=read(f.file);
    fs::create_directory(fs::path(f.file.string()+".tmp"));
    CHECK(!f.window->saveProfile(profile(f.b))); f.bound(f.a); CHECK(read(f.file)==bytes);
    fs::remove(fs::path(f.file.string()+".tmp"));
    const auto bad=f.base/"invalid.json"; write(bad,"not JSON");
    f.window->setProfileFile(q(bad)); CHECK(f.window->profileFile()==q(f.file)); f.bound(f.a);
    auto same=profile(f.a); same.data_space_root=path_to_utf8(f.a/"data/..");
    CHECK(f.window->saveProfile(same)); f.bound(f.a); CHECK(read(bad)=="not JSON");
    const auto alternate=f.base/"alternate.json"; CHECK(ProfileStore(alternate).save(profile(f.b)).ok);
    f.window->setProfileFile(q(alternate)); CHECK(f.window->profileFile()==q(alternate)); f.bound(f.b);
    auto metadata=profile(f.b); metadata.display_name="saved to alternate";
    CHECK(f.window->saveProfile(metadata)); CHECK(ProfileStore(alternate).load()->profile.display_name==metadata.display_name);
    std::cout << "PASS failed persistence/file candidate preserve state; equivalent path and valid file switch\n";
}
static void unsafeRunnerDataPath(const fs::path& root) {
    Fixture f(root); write(f.a/"data/a.txt","A stays intact");
    write(f.b/"data/b.txt","B stays intact"); write(f.peer/"peer.txt","peer stays intact");
    auto& runner=*f.window->tavernRunner(); CHECK(runner.spec());
    const auto old=*runner.spec(); const auto revision=ManagedSourcePauseTestAccess::revision(runner);
    const auto originalDisk=read(f.file);
    const auto intact=[&] {
        f.bound(f.a); CHECK(f.window->profile().instances.front().data_relative_path=="data");
        CHECK(f.window->syncPage()->profile().instances.front().data_relative_path=="data");
        CHECK(runner.spec()); const auto& current=*runner.spec();
        CHECK(ManagedSourcePauseTestAccess::revision(runner)==revision);
        CHECK(current.instance_id==old.instance_id && current.instance_directory==old.instance_directory);
        CHECK(current.executable==old.executable && current.arguments==old.arguments && current.environment==old.environment);
        CHECK(current.port==old.port && current.entry_relative_path==old.entry_relative_path);
        CHECK(current.data_directory==old.data_directory && current.log_file==old.log_file);
        CHECK(read(f.a/"data/a.txt")=="A stays intact" && read(f.b/"data/b.txt")=="B stays intact");
        CHECK(read(f.peer/"peer.txt")=="peer stays intact" && !fs::exists(tx_work_root(f.b)));
    };
    auto bad=profile(f.b); bad.instances.front().data_relative_path="data:alternate";
    // This is deliberately valid to the generic profile validator but invalid
    // to the launch-spec path guard. Activation must validate both before save.
    CHECK(validate_profile(bad).ok()); CHECK(!is_safe_relative_path(bad.instances.front().data_relative_path));
    CHECK(!f.window->saveProfile(bad)); CHECK(read(f.file)==originalDisk); intact();
    auto sameRoot=bad; sameRoot.data_space_root=path_to_utf8(f.a);
    CHECK(validate_profile(sameRoot).ok()); CHECK(!f.window->saveProfile(sameRoot));
    CHECK(read(f.file)==originalDisk); intact();

    CHECK(ProfileStore(f.file).save(bad).ok); const auto badDisk=read(f.file);
    CHECK(!f.window->reloadProfile()); CHECK(read(f.file)==badDisk); intact();
    write(f.file,originalDisk);
    const auto badFile=root/"bad-candidate.json"; CHECK(ProfileStore(badFile).save(bad).ok);
    const auto candidateDisk=read(badFile);
    f.window->setProfileFile(q(badFile)); CHECK(f.window->profileFile()==q(f.file));
    CHECK(read(f.file)==originalDisk && read(badFile)==candidateDisk); intact();
    { MainWindow startup(nullptr,q(badFile));
      CHECK(startup.profile().data_space_root.empty() && startup.syncController()->data_space().isEmpty());
      CHECK(startup.syncPage()->profile().data_space_root.empty() && !startup.tavernRunner()->spec());
      CHECK(read(badFile)==candidateDisk); }
    intact();

    bad.instances.front().data_relative_path="data";
    CHECK(f.window->saveProfile(bad)); f.bound(f.b); CHECK(runner.spec());
    CHECK(runner.spec()->instance_directory==f.b/"tavern" && runner.spec()->data_directory==f.b/"data");
    CHECK(runner.spec()->entry_relative_path=="server.js");
    CHECK(ManagedSourcePauseTestAccess::revision(runner)>revision);
    CHECK(path_from_utf8(ProfileStore(f.file).load()->profile.data_space_root).lexically_normal()==f.b.lexically_normal());
    CHECK(read(f.a/"data/a.txt")=="A stays intact" && read(f.b/"data/b.txt")=="B stays intact");
    CHECK(read(f.peer/"peer.txt")=="peer stays intact" && !fs::exists(tx_work_root(f.b)));
    std::cout << "PASS unsafe runner data path rejected before save/reload/file-switch/startup publication; corrected binding activates\n";
}
static void busyOwners(const fs::path& root) {
    Fixture f(root); const auto bytes=read(f.file);
    CHECK(f.window->taskController()->reserve_external("activation-task"));
    CHECK(!f.window->saveProfile(profile(f.b))); f.bound(f.a); CHECK(read(f.file)==bytes);
    TaskController::Outcome outcome; f.window->taskController()->finish_external("activation-task",outcome);
    InstallRequest install; install.source=InstallSource::kExistingDirectory; install.instance_id="fixture";
    install.instance_directory=f.base/"missing-install"; install.data_space_root=f.a; install.entry_relative_path="server.js";
    CHECK(f.window->installController()->start(install)); CHECK(!f.window->saveProfile(profile(f.b)));
    f.bound(f.a); CHECK(read(f.file)==bytes); pump([&] { return !f.window->installController()->running(); });
    auto* coordinator=f.window->connectionCoordinator(); auto* view=coordinator->dialog();
    // The dialog queues identity preparation on its first event-loop turn.
    QApplication::processEvents(); pump([&] { return !view->preparing(); });
    QObject owner; QString error;
    const auto generation=coordinator->requestSetupReceive(&owner,q(f.base/"staging"),[](auto,auto,auto,auto){},&error);
    CHECK(generation && !view->operationBusy());
    CHECK(!f.window->saveProfile(profile(f.b))); f.bound(f.a); CHECK(read(f.file)==bytes);
    coordinator->cancelSetupReceive(&owner,generation); pump([&] { return coordinator->activeReceiveGeneration()==0; });
    for (const bool deployment : {false,true}) {
        if(deployment) NativeReceiveWindowTestAccess::deployment(*view,true);
        else NativeReceiveWindowTestAccess::disconnectPending(*view,true);
        CHECK(view->operationBusy()); const bool saved=f.window->saveProfile(profile(f.b));
        if(deployment) NativeReceiveWindowTestAccess::deployment(*view,false);
        else NativeReceiveWindowTestAccess::disconnectPending(*view,false);
        CHECK(!saved); f.bound(f.a); CHECK(read(f.file)==bytes);
    }
    const bool saved=f.window->saveProfile(profile(f.b));
    if(!saved) std::cerr << "owners drained: " << f.window->settingsPage()->profileSaveError().toStdString()
        << " runner_busy=" << f.window->tavernRunner()->busy() << " maintenance=" << f.window->tavernRunner()->maintenance()
        << " can_reconfigure=" << f.window->tavernRunner()->can_reconfigure()
        << " task_busy=" << f.window->taskController()->busy() << " view_busy=" << view->operationBusy()
        << " lease=" << view->receiveLeaseGeneration() << '\n';
    CHECK(saved); f.bound(f.b);
    std::cout << "PASS task/install/idle receive lease/connection operation/deployment gates\n";
}
static void runnerAndClosing(const fs::path& root) {
    Fixture f(root); auto& runner=*f.window->tavernRunner(); CHECK(runner.spec());
    const auto revision=ManagedSourcePauseTestAccess::revision(runner); const auto old=*runner.spec();
    ManagedSourcePauseTestAccess::busy(runner,true);
    auto metadata=profile(f.a); metadata.display_name="metadata only"; metadata.instances.front().version_hint="fixture-v2";
    const bool metadataSaved=f.window->saveProfile(metadata);
    auto changed=metadata; changed.instances.front().data_relative_path="other-data";
    const bool dataSaved=f.window->saveProfile(changed); const bool rootSaved=f.window->saveProfile(profile(f.b));
    const bool allowed=runner.can_reconfigure(); ManagedSourcePauseTestAccess::busy(runner,false);
    CHECK(metadataSaved && !dataSaved && !rootSaved && !allowed); f.bound(f.a);
    CHECK(ManagedSourcePauseTestAccess::revision(runner)==revision);
    CHECK(runner.spec()->data_directory==old.data_directory && runner.spec()->instance_directory==old.instance_directory);
    CHECK(f.window->profile().display_name==metadata.display_name);
    ManagedSourcePauseTestAccess::retained(runner,true);
    const bool retainedAllowed=runner.can_reconfigure(); const bool retainedSaved=f.window->saveProfile(profile(f.b));
    ManagedSourcePauseTestAccess::retained(runner,false);
    CHECK(!retainedAllowed && !retainedSaved); f.bound(f.a);
    CHECK(runner.set_maintenance(true)); const bool maintenanceSaved=f.window->saveProfile(profile(f.b));
    CHECK(runner.set_maintenance(false)); CHECK(!maintenanceSaved); f.bound(f.a);
    const auto bytes=read(f.file); f.window->show(); CHECK(f.window->close());
    CHECK(!f.window->saveProfile(profile(f.b))); CHECK(read(f.file)==bytes); f.bound(f.a);
    std::cout << "PASS runner metadata/spec preservation, changed binding/retained handle/maintenance refusal, closing refusal\n";
}
static void inactiveRunBindings(const fs::path& root) {
    Fixture f(root); auto original=profile(f.a);
    auto inactive=original.instances.front(); inactive.instance_id="inactive-fixture";
    inactive.relative_path="inactive"; inactive.data_relative_path="inactive-data"; inactive.active=false;
    original.instances.push_back(inactive); CHECK(f.window->saveProfile(original));
    RunStore store(path_from_utf8(qEnvironmentVariable("STSYNC_RUN_STORE_DIR").toStdString()));
    RunIntentState intent; intent.intent=RunIntent::kRunning; intent.intent_version=3;
    CHECK(store.save_intent(inactive.instance_id,intent));
    const auto receipt=read(store.file_for(inactive.instance_id)); const auto disk=read(f.file);
    for(int change=0;change<4;++change) {
        auto candidate=original;
        if(change==0) candidate.instances.back().relative_path="moved";
        if(change==1) candidate.instances.back().data_relative_path="changed-data";
        if(change==2) candidate.instances.back().entry_relative_path="changed-entry.js";
        if(change==3) candidate.instances.pop_back();
        CHECK(!f.window->saveProfile(candidate)); f.bound(f.a); CHECK(read(f.file)==disk);
        CHECK(read(store.file_for(inactive.instance_id))==receipt);
    }
    auto metadata=original; metadata.instances.back().version_hint="metadata-v2"; metadata.instances.back().commit="fixture-commit";
    CHECK(f.window->saveProfile(metadata)); CHECK(read(store.file_for(inactive.instance_id))==receipt);
    fs::remove(store.file_for(inactive.instance_id));
#if !defined(_WIN32)
    // An existence-check error is not evidence that an instance is stopped.
    const auto loopFile = store.file_for("inaccessible-instance");
    fs::create_symlink(loopFile.filename(), loopFile);
    std::string inspectionError;
    store.load("inaccessible-instance", &inspectionError);
    CHECK(!inspectionError.empty());
    fs::remove(loopFile);
#endif
    std::cout << "PASS inactive running-intent path/data/entry/removal protected; metadata allowed\n";
}
static void startupReceiptBinding(const fs::path& root) {
    fs::create_directories(root/"A/tavern"); fs::create_directories(root/"B/tavern");
    auto candidate=profile(root/"A"); candidate.instances.front().instance_id="startup-receipt-fixture";
    const auto file=root/"profile.json"; CHECK(ProfileStore(file).save(candidate).ok);
    RunStore store(path_from_utf8(qEnvironmentVariable("STSYNC_RUN_STORE_DIR").toStdString()));
    RunIntentState intent; intent.intent=RunIntent::kRunning; intent.intent_version=2; CHECK(store.save_intent(candidate.active_instance_id(),intent));
    // A crash before launch can leave running intent without any process
    // receipt. Loading the already-persisted startup profile must remain safe
    // and possible; activation itself neither launches nor rewrites intent.
    CHECK(!store.load(candidate.active_instance_id()).record.has_value());
    const auto intentOnlyBytes=read(store.file_for(candidate.active_instance_id()));
    { MainWindow window(nullptr,q(file));
      CHECK(path_from_utf8(window.profile().data_space_root).lexically_normal()==path_from_utf8(candidate.data_space_root).lexically_normal());
      CHECK(window.syncController()->data_space()==q(root/"A"));
      CHECK(!window.tavernRunner()->busy());
      CHECK(read(store.file_for(candidate.active_instance_id()))==intentOnlyBytes); }
    CHECK(read(store.file_for(candidate.active_instance_id()))==intentOnlyBytes);
    RunRecord receipt; receipt.instance_id=candidate.active_instance_id(); receipt.generation=1;
    receipt.intent_version=2; receipt.process=current_process_identity();
    CHECK(probe_managed_process(receipt.process)==ManagedProcessState::MatchingLive);
    receipt.data_directory=path_to_utf8(root/"A/data");
    receipt.entry_relative_path="server.js"; receipt.working_directory=path_to_utf8(root/"B/tavern");
    for(int mismatch=0;mismatch<2;++mismatch) {
        if(mismatch) { receipt.working_directory=path_to_utf8(root/"A/tavern"); receipt.entry_relative_path="other.js"; }
        CHECK(store.save_record(receipt)); const auto saved=read(store.file_for(receipt.instance_id));
        MainWindow window(nullptr,q(file)); CHECK(window.profile().data_space_root.empty());
        CHECK(window.syncController()->data_space().isEmpty()); CHECK(read(store.file_for(receipt.instance_id))==saved);
    }
    receipt.entry_relative_path="server.js"; CHECK(store.save_record(receipt));
    const auto saved=read(store.file_for(receipt.instance_id));
    { MainWindow window(nullptr,q(file)); CHECK(path_from_utf8(window.profile().data_space_root).lexically_normal()==path_from_utf8(candidate.data_space_root).lexically_normal());
      CHECK(window.syncController()->data_space()==q(root/"A")); CHECK(!window.tavernRunner()->busy());
      CHECK(read(store.file_for(receipt.instance_id))==saved); }
    fs::remove(store.file_for(receipt.instance_id));
    std::cout << "PASS startup mismatched working-directory/entry receipt rejected; matching receipt and startup intent-only state load without launch\n";
}
static void receiptDataIdentity(const fs::path& root) {
    fs::create_directories(root/"A/tavern"); fs::create_directories(root/"A/data");
    auto p=profile(root/"A"); p.instances.front().instance_id="data-receipt-fixture";
    const auto file=root/"profile.json"; CHECK(ProfileStore(file).save(p).ok);
    const auto profileBytes=read(file);
    RunStore store(path_from_utf8(qEnvironmentVariable("STSYNC_RUN_STORE_DIR").toStdString()));
    RunIntentState stopped; CHECK(store.save_intent(p.active_instance_id(),stopped));
    RunRecord receipt; receipt.instance_id=p.active_instance_id(); receipt.generation=1;
    receipt.working_directory=path_to_utf8(root/"A/tavern"); receipt.entry_relative_path="server.js";
    // Read-only observation of this test's existing process. No adoption,
    // launch, refresh, stop, closeEvent or service operation is requested.
    const auto live=current_process_identity(); CHECK(probe_managed_process(live)==ManagedProcessState::MatchingLive);
    auto gone=live; gone.creation_time_ticks += 1;
    CHECK(probe_managed_process(gone)==ManagedProcessState::ProvenGone);
    auto unknown=live; unknown.platform="synthetic-unsupported-platform";
    CHECK(probe_managed_process(unknown)==ManagedProcessState::Unknown);
    receipt.process=live;
    const auto startup=[&](bool accepted) {
        CHECK(store.save_record(receipt)); const auto bytes=read(store.file_for(receipt.instance_id));
        { MainWindow window(nullptr,q(file));
          CHECK(!window.tavernRunner()->busy());
          if(accepted) {
              CHECK(path_from_utf8(window.profile().data_space_root).lexically_normal()==path_from_utf8(p.data_space_root).lexically_normal());
              CHECK(window.syncController()->data_space()==q(root/"A")); CHECK(window.tavernRunner()->spec());
          } else {
              CHECK(window.profile().data_space_root.empty()); CHECK(window.syncController()->data_space().isEmpty());
              CHECK(window.syncPage()->profile().data_space_root.empty()); CHECK(!window.tavernRunner()->spec());
          }
          CHECK(read(store.file_for(receipt.instance_id))==bytes && read(file)==profileBytes); }
        CHECK(read(store.file_for(receipt.instance_id))==bytes);
    };
    receipt.data_directory=path_to_utf8(root/"A/other-data"); startup(false);
    receipt.data_directory=path_to_utf8(root/"A/data"); startup(true);
    receipt.data_directory.reset(); startup(false); // Live legacy receipt cannot prove data binding.
    receipt.process=unknown; startup(false);
    receipt.data_directory=path_to_utf8(root/"A/data"); startup(false); // Even a full receipt cannot make Unknown safe.
    receipt.process=gone; receipt.data_directory.reset(); startup(true);

    // Missing means legacy/unknown. An explicitly empty string means the
    // instance's default data location; serialization must not conflate them.
    auto encoded=run_record_to_json(receipt); CHECK(encoded.find("data_directory")==nullptr);
    auto decoded=run_record_from_json(encoded); CHECK(decoded && !decoded->data_directory.has_value());
    receipt.data_directory=std::string(); encoded=run_record_to_json(receipt);
    CHECK(encoded.find("data_directory") && encoded.find("data_directory")->is_string());
    CHECK(encoded.find("data_directory")->as_string().empty());
    decoded=run_record_from_json(encoded); CHECK(decoded && decoded->data_directory && decoded->data_directory->empty());
    receipt.data_directory=path_to_utf8(root/"A/data"); decoded=run_record_from_json(run_record_to_json(receipt));
    CHECK(decoded && decoded->data_directory==receipt.data_directory);
    fs::remove(store.file_for(receipt.instance_id));
    std::cout << "PASS live receipt data identity, legacy/Unknown fail-closed, ProvenGone migration, absent/empty JSON roundtrip\n";
}
static void unknownOldReceipt(const fs::path& root, bool inactive) {
    Fixture f(root); auto initial=profile(f.a);
    if(inactive) {
        auto extra=initial.instances.front(); extra.instance_id="unknown-inactive-fixture";
        extra.relative_path="other-tavern"; extra.data_relative_path="other-data"; extra.active=false;
        initial.instances.push_back(extra); CHECK(f.window->saveProfile(initial));
    }
    const auto& instance=inactive ? initial.instances.back() : initial.instances.front();
    RunStore store(path_from_utf8(qEnvironmentVariable("STSYNC_RUN_STORE_DIR").toStdString()));
    RunIntentState stopped; CHECK(store.save_intent(instance.instance_id,stopped));
    RunRecord receipt; receipt.instance_id=instance.instance_id; receipt.generation=1;
    receipt.process=current_process_identity(); const auto live=receipt.process;
    CHECK(probe_managed_process(live)==ManagedProcessState::MatchingLive);
    receipt.process.platform="synthetic-unsupported-platform";
    receipt.working_directory=path_to_utf8(f.a/instance.relative_path); receipt.entry_relative_path=instance.entry_relative_path;
    receipt.data_directory=path_to_utf8(f.a/instance.data_relative_path); CHECK(store.save_record(receipt));
    CHECK(probe_managed_process(receipt.process)==ManagedProcessState::Unknown);
    const auto oldDisk=read(f.file), oldReceipt=read(store.file_for(instance.instance_id));
    if(!inactive) CHECK(!f.window->tavernRunner()->can_reconfigure());
    auto changed=initial; changed.data_space_root=path_to_utf8(f.b);
    CHECK(!f.window->saveProfile(changed)); f.bound(f.a);
    CHECK(read(f.file)==oldDisk && read(store.file_for(instance.instance_id))==oldReceipt);
    receipt.process=live; receipt.process.creation_time_ticks += 1;
    CHECK(probe_managed_process(receipt.process)==ManagedProcessState::ProvenGone);
    CHECK(store.save_record(receipt)); CHECK(f.window->tavernRunner()->can_reconfigure());
    CHECK(f.window->saveProfile(changed)); f.bound(f.b);
    fs::remove(store.file_for(instance.instance_id));
    std::cout << "PASS old " << (inactive?"inactive":"active") << " stopped Unknown blocks root change; proven gone permits it\n";
}
static void directRunnerReceiptGuards(const fs::path& root) {
    const auto identity=current_process_identity();
    CHECK(probe_managed_process(identity)==ManagedProcessState::MatchingLive);
    for(int mode=0;mode<4;++mode) {
        const auto base=root/std::to_string(mode); fs::create_directories(base/"tavern"); fs::create_directories(base/"data");
        RunStore store(base/"run"); TavernRunner runner(store);
        TavernLaunchSpec spec; spec.instance_id="direct-guard-fixture"; spec.instance_directory=base/"tavern";
        spec.entry_relative_path="server.js"; spec.arguments={"server.js"}; spec.data_directory=base/"data";
        // Not an executable: any unintended launch is also denied by offline policy.
        spec.executable=base/"must-not-launch"; runner.set_spec(spec,true);
        RunIntentState intent; intent.intent=RunIntent::kRunning; intent.intent_version=9; intent.last_generation=3;
        RunRecord receipt; receipt.instance_id=spec.instance_id; receipt.generation=3; receipt.intent_version=9;
        receipt.process=identity; receipt.working_directory=path_to_utf8(spec.instance_directory);
        receipt.entry_relative_path=spec.entry_relative_path;
        if(mode!=0) receipt.data_directory=path_to_utf8(mode==1 ? base/"wrong-data" : spec.data_directory);
        if(mode==2) receipt.process.platform="synthetic-unsupported-platform";
        CHECK(store.save_intent(spec.instance_id,intent)); CHECK(store.save_record(receipt));
        // Install the fake before any API under test. Even a broken receipt
        // guard can reach only the counting fake stop functions, never OS kill.
        const auto handle=ManagedSourcePauseTestAccess::guardProcess(runner,identity,intent,receipt);
        const auto bytes=read(store.file_for(spec.instance_id));
        const auto processAttempts=verification::denied_process.load();
        const auto unchanged=[&] {
            CHECK(ManagedSourcePauseTestAccess::holds(runner,handle));
            CHECK(handle->stopCalls==0 && handle->forceCalls==0);
            CHECK(read(store.file_for(spec.instance_id))==bytes);
            CHECK(runner.intent().intent_version==intent.intent_version && runner.intent().intent==intent.intent);
            CHECK(verification::denied_process.load()==processAttempts);
        };
        const auto startError=runner.start(false);
        if(mode<3) CHECK(!startError.isEmpty()); else CHECK(startError.isEmpty());
        unchanged();
        const auto refreshed=runner.refresh();
        if(mode<3) CHECK(refreshed.state==InstanceState::kFaulted);
        else CHECK(refreshed.state==InstanceState::kStarting || refreshed.state==InstanceState::kRunning);
        unchanged();
        const auto recovered=runner.recover();
        if(mode<3) { CHECK(recovered.action==RunReconcileAction::kStayStopped); CHECK(!recovered.detail.empty()); }
        else CHECK(recovered.action==RunReconcileAction::kAdoptLive);
        unchanged();
        if(mode<3) { CHECK(!runner.stop(true).isEmpty()); unchanged(); }
        // No stop call in the matching case. Release only our fake handle.
        ManagedSourcePauseTestAccess::clearFakeProcess(runner);
        CHECK(handle->stopCalls==0 && handle->forceCalls==0);
    }
    std::cout << "PASS direct runner start/refresh/recover/stop receipt guards retain fake handle and intent; matching observation never launches\n";
}
static void setupAndSettings(const fs::path& root) {
    Fixture f(root); auto& settings=AppSettings::instance();
    settings.setProfilePath(q(f.a)); settings.setProfileName("old-name"); settings.setProfileOrigin("old-origin");
    auto* page=f.window->settingsPage(); QLineEdit* path=nullptr; QLineEdit* name=nullptr;
    for(auto* edit : page->findChildren<QLineEdit*>()) {
        if(edit->accessibleName()==QStringLiteral("资料空间根目录")) path=edit;
        if(edit->accessibleName()==QStringLiteral("档案名称")) name=edit;
    }
    CHECK(path && name); path->setText(q(f.b)); name->setText("candidate-name");
    const auto bytes=read(f.file); CHECK(f.window->taskController()->reserve_external("settings-busy"));
    int saveRequests=0;
    QObject::connect(page,&SettingsPage::profileSaveRequested,f.window.get(),[&] { ++saveRequests; });
    CHECK(validate_profile(page->editedProfile()).ok());
    CHECK(page->blockingIssueCount()==0);
    auto* save=qobject_cast<QAbstractButton*>(page->primaryAction()); CHECK(save && save->isEnabled()); save->click();
    CHECK(saveRequests==1);
    CHECK(!page->profileSaveError().isEmpty()); f.bound(f.a); CHECK(read(f.file)==bytes);
    CHECK(settings.profilePath()==q(f.a) && settings.profileName()=="old-name" && settings.profileOrigin()=="old-origin");
    TaskController::Outcome outcome; f.window->taskController()->finish_external("settings-busy",outcome);
    save->click(); f.bound(f.b); CHECK(settings.profilePath()==q(f.b) && settings.profileName()=="candidate-name");
    const auto folder=root/"setup-source";
    write(folder/"server.js","console.log('synthetic');");
    write(folder/"package.json",R"({"name":"sillytavern","version":"1.19.0"})");
    write(folder/"package-lock.json",R"({"name":"sillytavern","lockfileVersion":3})");
    write(folder/"default/config.yaml","port: 8000\n");
    SetupDialog setup(f.window.get()); const auto setupFile=root/"must-not-write.json";
    setup.setProfileFile(q(setupFile)); int commits=0, stored=0, completed=0;
    setup.setProfileCommitter([&](const Profile& p,QString* error) {
        ++commits; CHECK(!p.instances.empty()); if(error) *error="synthetic activation refusal"; return false;
    });
    QObject::connect(&setup,&SetupDialog::profileStored,[&] { ++stored; });
    QObject::connect(&setup,&SetupDialog::completed,[&] { ++completed; });
    setup.selectBranch(SetupDialog::kExisting); setup.setFolderPath(q(folder)); setup.beginDetection();
    pump([&] { return !setup.detectionScanning(); }); CHECK(setup.candidateCount()>0);
    QAbstractButton* finish=nullptr;
    for(auto* button : setup.findChildren<QAbstractButton*>())
        if(button->text()==QStringLiteral("完成并保存档案")) finish=button;
    CHECK(finish); const auto settingsPath=settings.profilePath(), settingsName=settings.profileName();
    finish->click(); CHECK(commits==1 && stored==0 && completed==0 && !setup.profileSaved());
    CHECK(!setup.profileError().isEmpty() && !fs::exists(setupFile));
    CHECK(settings.profilePath()==settingsPath && settings.profileName()==settingsName); setup.reject();
    std::cout << "PASS Settings busy refusal preserves profile hints; Setup committer refusal has no fallback write/publication\n";
}
static void settingsExplicitProfile(const fs::path& root) {
    const auto file = root/"explicit-profile.json";
    const auto first = root/"first", second = root/"second";
    CHECK(ProfileStore(file).save(profile(first)).ok);
    SettingsPage page(nullptr, q(file));
    page.activate();
    CHECK(path_from_utf8(page.editedProfile().data_space_root).lexically_normal() == first.lexically_normal());
    CHECK(ProfileStore(file).save(profile(second)).ok);
    page.activate();
    CHECK(path_from_utf8(page.editedProfile().data_space_root).lexically_normal() == second.lexically_normal());
    SettingsPage absent(nullptr, q(root/"missing-profile.json"));
    absent.activate();
    CHECK(absent.editedProfile().data_space_root.empty());
    CHECK(absent.editedProfile().instances.empty());
    Fixture missing(root/"window-without-profile", false);
    CHECK(missing.window->settingsPage()->editedProfile().data_space_root.empty());
    CHECK(missing.window->settingsPage()->editedProfile().instances.empty());
    std::cout << "PASS Settings explicit profile load/reload and missing profile never use a default archive\n";
}
static void navigationActivation(const fs::path& root) {
    MainWindow window(nullptr, q(root / "unused-profile.json"));
    window.show();
    QApplication::processEvents();
    window.setProperty("stsyncNavigationProfiling", true);
    QVector<int> activated;
    QObject::connect(&window, &MainWindow::pageActivationProfiled, &window,
                     [&](int index, qint64) { activated.append(index); });
    const auto drain = [&] { for (int i = 0; i < 4; ++i) QApplication::processEvents(); };
    window.switchToPage(4, false);
    window.switchToPage(3, false);
    window.switchToPage(4, false);
    drain();
    std::cout << "navigation A-B-A activation_count=" << activated.size() << std::endl;
    CHECK(activated == QVector<int>{4});
    activated.clear();
    for (int i = 0; i < 100; ++i) window.switchToPage(i % 5, false);
    drain();
    CHECK(activated == QVector<int>{4});
    activated.clear();
    window.switchToPage(3, false); window.switchToPage(-1, false); window.switchToPage(99, false);
    drain(); CHECK(activated == QVector<int>{3});
    activated.clear();
    window.switchToPage(4, false); drain();
    window.switchToPage(3, false); drain();
    window.switchToPage(4, false); drain();
    CHECK(activated == QVector<int>({4, 3, 4}));
    activated.clear();
    for (int i = 0; i < 10; ++i) window.switchToPage(4, false);
    drain(); CHECK(activated == QVector<int>{4});
    auto pending = std::make_unique<MainWindow>(nullptr, q(root / "destroyed-profile.json"));
    pending->switchToPage(4, false); pending.reset(); drain();
    std::cout << "PASS rapid return, burst, invalid index, settled return, repeated request and destruction navigation" << std::endl;
}
int main(int argc,char** argv) {
    try {
        QTemporaryDir temporary; CHECK(temporary.isValid()); const auto root=fs::canonical(path_from_utf8(temporary.path().toStdString()));
        for (const auto* name : {"HOME","USERPROFILE","XDG_CONFIG_HOME","XDG_DATA_HOME","XDG_CACHE_HOME","APPDATA","LOCALAPPDATA"}) {
            const auto directory=root/name; fs::create_directories(directory); qputenv(name,q(directory).toUtf8());
        }
        qputenv("STSYNC_SETTINGS_FILE",q(root/"settings.ini").toUtf8());
        qputenv("STSYNC_NATIVE_IDENTITY_FILE",q(root/"identity").toUtf8());
        qputenv("STSYNC_RUN_STORE_DIR",q(root/"run").toUtf8()); qputenv("STSYNC_DATA_DIR",q(root/"data").toUtf8());
        qputenv("QT_QPA_PLATFORM","offscreen"); verification::enable_offline();
        QApplication app(argc,argv); app.setQuitOnLastWindowClosed(false); AppSettings::instance().setOnboardingCompleted(true);
        std::cout << std::unitbuf;
        navigationActivation(root/"navigation");
        if (app.arguments().contains(QStringLiteral("--navigation-only"))) return 0;
        settingsExplicitProfile(root/"settings-explicit");
        if (app.arguments().contains(QStringLiteral("--settings-profile-only"))) return 0;
        firstSaveAndIsolation(root/"first"); busyReentry(root/"preview",false); busyReentry(root/"execute",true);
        journalRefusal(root/"unfinished",false); journalRefusal(root/"malformed",true);
        unreadableJournalAndFinished(root/"unreadable"); persistenceAndPaths(root/"persistence"); unsafeRunnerDataPath(root/"unsafe-data"); busyOwners(root/"owners"); runnerAndClosing(root/"runner");
        inactiveRunBindings(root/"inactive"); startupReceiptBinding(root/"receipt"); receiptDataIdentity(root/"receipt-data");
        unknownOldReceipt(root/"unknown-active",false); unknownOldReceipt(root/"unknown-inactive",true); directRunnerReceiptGuards(root/"direct-runner"); setupAndSettings(root/"ui-entry");
        std::cout << "PASS all offline profile activation window regressions\n"; return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
