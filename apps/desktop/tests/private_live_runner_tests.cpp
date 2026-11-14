#include <test_support.hpp>
#include "runtime/tavern_runner.hpp"
#include "runtime/managed_live_source_hold.hpp"
#include "engine/vss_intent_admission.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <deque>
#include <fstream>
using namespace stsync::desktop;
namespace {
struct FakePrivateProcess final : ProcessHandle {
    std::deque<QJsonObject> incoming;
    std::vector<QString> sent;
    bool open = true;
    int stopped = 0;
    QString fault;
    std::function<void()> on_read;
    QByteArray browser_state;
    FakePrivateProcess() {
        m_child.identity = current_process_identity();
        incoming.push_back(QJsonObject{{"kind","private-page-ready"},{"page",QString(43, QChar('P'))},{"user","alice"},{"productionEligible",false}});
    }
    bool is_running() override { return true; }
    int exit_code() const override { return -1; }
    bool request_stop(std::uint32_t) override { ++stopped; return false; }
    bool force_stop() override { ++stopped; return false; }
    bool has_private_channel() const override { return open; }
    void close_private_channel() override { open = false; }
    bool private_send(const std::string& frame, std::uint32_t, std::string& error) override {
        if (!open) return false;
        if(fault=="pipe-write") { error="pipe-write: 109"; return false; }
        const auto q = QJsonDocument::fromJson(QByteArray::fromStdString(frame)).object();
        const auto kind = q.value("kind").toString(); sent.push_back(kind);
        if(kind=="request-current-page-v1") {
            STSYNC_CHECK(q.size()==3 && q.value("user")=="alice");
            QJsonObject reply{{"kind","private-current-page-v1"},{"user",q.value("user")},
                {"page",QString(43,QChar('Q'))},{"challenge",q.value("challenge")},{"productionEligible",false}};
            if(fault=="current-challenge")reply.insert("challenge","other");
            if(fault=="current-user")reply.insert("user","other");
            if(fault=="current-missing")reply.insert("page",QJsonValue(QJsonValue::Null));
            if(fault=="current-production")reply.insert("productionEligible",true);
            if(fault=="current-missing-gate") {
                reply.remove("productionEligible");reply.insert("unknown",false);
            }
            incoming.push_back(reply);
        } else if (kind == "begin-scoped") {
            STSYNC_CHECK(q.size() == 5 && q.value("instance").toString() == "private-fixture");
            STSYNC_CHECK(q.value("page")==QString(43,QChar('Q')));
            const QByteArray payload = R"({"drafts":[],"storage":{}})";
            QJsonObject binding{{"instance",q.value("instance")},{"bootId","fixture-boot"},
                {"job",q.value("job")},{"user","alice"},{"document",q.value("page")},
                {"chatId","fixture-chat"},{"nonce","fixture-nonce"}};
            if(fault == "browser-binding") binding.insert("instance","other-instance");
            const QJsonObject envelope{{"schema",1},{"kind","stsync-browser-state-v1"},
                {"binding",binding},{"payloadJson",QString::fromUtf8(payload)},
                {"payloadBytes",payload.size()},
                {"sha256",QString::fromLatin1(QCryptographicHash::hash(payload,QCryptographicHash::Sha256).toHex())}};
            browser_state=QJsonDocument(envelope).toJson(QJsonDocument::Compact);
            incoming.push_back(QJsonObject{{"kind","private-command-started"},{"job",q.value("job")},{"productionEligible",false}});
            incoming.push_back(QJsonObject{{"kind","private-command-claimed"},{"job",q.value("job")},{"observation","at-send-only"},{"deadline",12345},
                {"productionEligible",false},{"fullStateComplete",false},{"exportReady",false}});
        } else if (kind == "read-browser-state-v1") {
            STSYNC_CHECK(q.size()==4 && q.value("length").toInt()==16384);
            const auto offset=q.value("offset").toInteger();
            STSYNC_CHECK(offset>=0 && offset<browser_state.size());
            QJsonObject reply{{"kind","private-browser-state-chunk-v1"},{"job",q.value("job")},
                {"offset",offset},{"totalBytes",browser_state.size()},
                {"sha256",QString::fromLatin1(QCryptographicHash::hash(browser_state,QCryptographicHash::Sha256).toHex())},
                {"dataBase64",QString::fromLatin1(browser_state.mid(offset,16384).toBase64())},
                {"productionEligible",false}};
            if(fault == "browser-hash") reply.insert("sha256",QString(64,QChar('0')));
            if(fault == "browser-limit") reply.insert("totalBytes",8*1024*1024+1);
            if(fault == "browser-gate") reply.insert("productionEligible",true);
            incoming.push_back(reply);
        } else if (kind == "observe-scoped-v1") {
            auto reply = q;
            reply.insert("kind", "private-command-observation-v1"); reply.insert("current", true);
            reply.insert("observation", "at-send-only"); reply.insert("productionEligible", false);
            reply.insert("fullStateComplete", false); reply.insert("exportReady", false);
            if (fault == "challenge") reply.insert("challenge", "other");
            if (fault == "sequence") reply.insert("sequence", 999);
            if (fault == "missing-gate") reply.remove("productionEligible");
            if (fault == "production") reply.insert("productionEligible", true);
            incoming.push_back(reply);
        }
        return true;
    }
    bool private_receive(std::string& frame, std::uint32_t, std::string&) override {
        if (on_read) { auto once = std::move(on_read); once(); }
        if (!open || incoming.empty()) return false;
        frame = QJsonDocument(incoming.front()).toJson(QJsonDocument::Compact).toStdString();
        incoming.pop_front(); return true;
    }
};
}
namespace stsync::desktop {
struct PrivateLiveRunnerTestAccess {
    static void prepare(TavernRunner& runner, const std::shared_ptr<FakePrivateProcess>& process) {
        TavernLaunchSpec spec; spec.instance_id = "private-fixture";
        spec.instance_directory = runner.m_store.directory(); spec.private_windows_channel = true;
        spec.data_directory = spec.instance_directory / "data";
        std::filesystem::create_directories(spec.data_directory);
        runner.m_spec = spec; runner.m_process = process;
        RunIntentState intent; intent.intent = RunIntent::kRunning; intent.intent_version = 1; intent.last_generation = 1;
        intent.updated_utc = "2026-11-12T00:00:00Z";
        RunRecord record; record.instance_id = spec.instance_id; record.generation = 1; record.intent_version = 1;
        record.process = process->child().identity; record.started_utc = intent.updated_utc;
        record.entry_relative_path = "server.js"; record.working_directory = path_to_utf8(spec.instance_directory);
        record.data_directory = path_to_utf8(spec.data_directory); record.port = 8000;
        runner.m_record = record; runner.m_intent = intent;
        std::string error;
        STSYNC_CHECK(runner.m_store.save_intent(spec.instance_id, intent, &error));
        STSYNC_CHECK(runner.m_store.save_record(record, &error));
        TavernRunner::PrivateLiveState state;
        state.owner = runner.acquire_maintenance_owner(); state.job = "job"; state.user = "alice"; state.grant_epoch = "grant-one";
        state.generation = 1; state.spec_revision = runner.m_specRevision;
        state.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto stored = runner.m_store.load(spec.instance_id, &error);
        STSYNC_CHECK(error.empty());
        protocol::JsonObject object;
        object.emplace_back("intent", run_intent_to_json(stored.intent));
        object.emplace_back("record", run_record_to_json(*stored.record));
        state.stored = QString::fromStdString(protocol::write_canonical(protocol::JsonValue::object(std::move(object))));
        runner.m_privateLive = state;
    }
    static void bind_grant(TavernRunner& runner, std::shared_ptr<NativeShareStore> store,
                           const NativeShareMapping& grant) {
        // Model the authoritative entry after it has captured the persisted grant.
        runner.m_privateLive->grants = store;
        runner.m_privateLive->grant = grant;
        runner.m_privateLive->grant_epoch = grant.grant_token;
        runner.m_spec->instance_directory = path_from_utf8(grant.root_path.toStdString());
        runner.m_spec->data_directory = runner.m_spec->instance_directory / "data";
        std::filesystem::create_directories(runner.m_spec->data_directory);
        runner.m_privateLive->source_directory = LiveSourceDirectory::capture(runner.m_spec->instance_directory);
        STSYNC_CHECK(runner.m_privateLive->source_directory != nullptr);
    }
    static std::weak_ptr<const LiveSourceDirectory> anchor(TavernRunner& runner) { return runner.m_privateLive->source_directory; }
    static void wrong_root(TavernRunner& runner) { runner.m_spec->data_directory /= "missing"; }
    static void adopt(ManagedLiveSourceHold& hold, TavernRunner& runner, TaskController& tasks) {
        STSYNC_CHECK(tasks.reserve_external("owned-live-test"));
        hold.m_reservation = "owned-live-test";
        hold.m_owner = runner.m_privateLive->owner;
        hold.m_cancel = tasks.cancellation_token();
        hold.m_phase = ManagedLiveSourceHold::Phase::Observed;
    }
    static void busy(TavernRunner& runner, bool value) { runner.m_asyncBusy = value; }
    static void drained(TavernRunner& runner) {
        runner.m_asyncBusy = false;
        emit runner.operation_finished("private-drain", {});
    }
    static QString exchange(TavernRunner& runner, bool begin) { return runner.run_private_live_exchange(begin); }
    static void expire(TavernRunner& runner) { runner.m_privateLive->deadline = std::chrono::steady_clock::now(); }
    static void revoke_store(TavernRunner& runner) {
        auto intent = runner.m_intent; ++intent.intent_version; intent.intent = RunIntent::kStopped;
        STSYNC_CHECK(runner.m_store.save_intent(runner.m_spec->instance_id, intent));
    }
};
}
STSYNC_TEST(private_live_runner_orders_drain_observation_without_stopping_process) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(runner.private_live_observed()); STSYNC_CHECK(runner.maintenance());
    STSYNC_CHECK(process->sent == std::vector<QString>({"request-current-page-v1", "begin-scoped", "read-browser-state-v1", "observe-scoped-v1"}));
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, false).isEmpty());
    STSYNC_CHECK(process->stopped == 0); STSYNC_CHECK(runner.release_private_live_maintenance());
    STSYNC_CHECK(!process->open && !runner.maintenance() && !runner.private_live_observed());
}
STSYNC_TEST(private_live_runner_rejects_wrong_correlation_and_missing_or_enabled_gates) {
    for (const QString& fault : {QString("challenge"), QString("sequence"), QString("missing-gate"), QString("production"), QString("browser-binding"), QString("browser-hash"), QString("browser-limit"), QString("browser-gate")}) {
        QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
        TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
        auto process = std::make_shared<FakePrivateProcess>(); process->fault = fault;
        PrivateLiveRunnerTestAccess::prepare(runner, process);
        STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
        STSYNC_CHECK(!runner.private_live_observed() && !process->open && process->stopped == 0);
    }
}
STSYNC_TEST(private_live_runner_expiry_rejects_before_any_command) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    PrivateLiveRunnerTestAccess::expire(runner);
    STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(process->sent.empty() && !process->open && !runner.private_live_observed());
}
STSYNC_TEST(private_live_runner_requires_current_correlated_page) {
    for(const QString& fault:{QString("current-challenge"),QString("current-user"),
        QString("current-production"),QString("current-missing-gate"),QString("old-production"),QString("old-missing-gate")}) {
        QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
        TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
        auto process=std::make_shared<FakePrivateProcess>();process->fault=fault;
        if(fault=="old-production")process->incoming.front().insert("productionEligible",true);
        if(fault=="old-missing-gate") {
            process->incoming.front().remove("productionEligible");
            process->incoming.front().insert("unknown",false);
        }
        PrivateLiveRunnerTestAccess::prepare(runner,process);
        STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner,true).isEmpty());
        STSYNC_CHECK(process->sent==std::vector<QString>({"request-current-page-v1"}));
        STSYNC_CHECK(!process->open&&!runner.private_live_observed());
    }
}
STSYNC_TEST(private_live_runner_preserves_page_query_transport_failure) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    auto process=std::make_shared<FakePrivateProcess>();process->fault="pipe-write";
    PrivateLiveRunnerTestAccess::prepare(runner,process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner,true).contains("pipe-write: 109"));
    STSYNC_CHECK(!process->open && !runner.private_live_observed());
}
STSYNC_TEST(private_live_runner_current_page_unavailable_can_retry_without_restarting) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    auto process=std::make_shared<FakePrivateProcess>();process->fault="current-missing";
    PrivateLiveRunnerTestAccess::prepare(runner,process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner,true).contains(QStringLiteral("重新登录")));
    STSYNC_CHECK(process->sent==std::vector<QString>({"request-current-page-v1"}));
    STSYNC_CHECK(process->open && !runner.private_live_observed());
    STSYNC_CHECK(runner.release_private_live_maintenance());
    STSYNC_CHECK(process->open && process->stopped==0);
    process->fault.clear();process->sent.clear();
    PrivateLiveRunnerTestAccess::prepare(runner,process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner,true).isEmpty());
    STSYNC_CHECK(runner.private_live_observed());
    STSYNC_CHECK(runner.release_private_live_maintenance());
    STSYNC_CHECK(!process->open && process->stopped==0);
}
STSYNC_TEST(private_live_runner_bounds_stale_page_announcements) {
    for(const int count:{64,65}) {
        QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
        TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
        auto process=std::make_shared<FakePrivateProcess>();
        const auto oldPage=process->incoming.front();
        process->incoming.assign(static_cast<std::size_t>(count),oldPage);
        PrivateLiveRunnerTestAccess::prepare(runner,process);
        STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner,true).isEmpty()==(count==64));
        if(count==65)STSYNC_CHECK(process->sent==std::vector<QString>({"request-current-page-v1"}));
    }
}
STSYNC_TEST(private_live_runner_store_revoke_during_read_prevents_begin) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    process->on_read = [&] { PrivateLiveRunnerTestAccess::revoke_store(runner); };
    STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(process->sent==std::vector<QString>({"request-current-page-v1"}) && !process->open && !runner.private_live_observed());
}


STSYNC_TEST(private_live_runner_real_grant_revoke_during_ipc_denies_hold) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8((temp.path() + "/runs").toStdString())));
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    auto grants = std::make_shared<NativeShareStore>(temp.path() + "/shares");
    NativeShareMapping grant; QString error;
    STSYNC_CHECK(grants->grant("peer", temp.path(), &grant, &error));
    STSYNC_CHECK(!grant.grant_token.isEmpty());
    PrivateLiveRunnerTestAccess::bind_grant(runner, grants, grant);
    process->on_read = [&] { STSYNC_CHECK(grants->revoke("peer", &error)); };
    STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(!runner.private_live_observed() && !process->open &&
        process->sent==std::vector<QString>({"request-current-page-v1"}));
    STSYNC_CHECK(runner.maintenance()); // invalidation never silently opens admission
    STSYNC_CHECK(runner.release_private_live_maintenance());
}
STSYNC_TEST(private_live_runner_real_grant_rotation_invalidates_final_observation) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8((temp.path() + "/runs").toStdString())));
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    auto grants = std::make_shared<NativeShareStore>(temp.path() + "/shares");
    NativeShareMapping grant, replacement; QString error;
    STSYNC_CHECK(grants->grant("peer", temp.path(), &grant, &error));
    PrivateLiveRunnerTestAccess::bind_grant(runner, grants, grant);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(runner.private_live_observed());
    STSYNC_CHECK(grants->revoke("peer", &error));
    STSYNC_CHECK(grants->grant("peer", temp.path(), &replacement, &error));
    STSYNC_CHECK(replacement.grant_token != grant.grant_token);
    STSYNC_CHECK(!runner.private_live_observed());
    STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, false).isEmpty());
    STSYNC_CHECK(process->stopped == 0 && runner.maintenance());
}
STSYNC_TEST(private_live_runner_instance_grant_requires_explicit_contained_data_root) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8((temp.path() + "/runs").toStdString())));
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    auto grants = std::make_shared<NativeShareStore>(temp.path() + "/shares");
    NativeShareMapping grant; QString error;
    STSYNC_CHECK(grants->grant("peer", temp.path(), &grant, &error));
    PrivateLiveRunnerTestAccess::bind_grant(runner, grants, grant);
    PrivateLiveRunnerTestAccess::wrong_root(runner);
    STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(process->sent.empty() && runner.maintenance());
}

STSYNC_TEST(live_source_hold_destruction_releases_runner_and_task_without_publication) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    {
        ManagedLiveSourceHold hold(runner, tasks);
        PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
        STSYNC_CHECK(hold.observed());
        QString error;
        STSYNC_CHECK(!hold.authorize_publication(&error) && !error.isEmpty());
        STSYNC_CHECK(!tasks.reserve_external("competing-task"));
    }
    STSYNC_CHECK(!tasks.busy() && !runner.maintenance() && !process->open);
    STSYNC_CHECK(process->stopped == 0);
}
STSYNC_TEST(live_source_hold_destructor_retains_reservation_until_worker_drains) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    {
        ManagedLiveSourceHold hold(runner, tasks);
        PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
        PrivateLiveRunnerTestAccess::busy(runner, true);
    }
    STSYNC_CHECK(tasks.busy() && runner.maintenance() && process->open);
    PrivateLiveRunnerTestAccess::drained(runner);
    STSYNC_CHECK(!tasks.busy() && !runner.maintenance() && !process->open);
}
STSYNC_TEST(live_source_hold_task_cancellation_invalidates_and_never_grants_publication) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8(temp.path().toStdString())));
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    ManagedLiveSourceHold hold(runner, tasks);
    PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
    tasks.request_cancel(tasks.active_task_id());
    STSYNC_CHECK(!hold.observed());
    STSYNC_CHECK(!hold.recheck());
    STSYNC_CHECK(!tasks.busy() && !runner.maintenance());
    QString error; STSYNC_CHECK(!hold.authorize_publication(&error));
}

STSYNC_TEST(live_source_hold_retains_recovery_admission_until_worker_drains) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto root = path_from_utf8(temp.path().toStdString());
    const auto journal = root / "snapshot-intents";
    std::string error;
    auto guard = detail::VssIntentAdmission::acquire(journal, error);
    STSYNC_CHECK(guard != nullptr);
    TavernRunner runner{RunStore(root)};
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>();
    PrivateLiveRunnerTestAccess::prepare(runner, process);
    {
        ManagedLiveSourceHold hold(runner, tasks, nullptr, std::move(guard));
        PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
        PrivateLiveRunnerTestAccess::busy(runner, true);
    }
    STSYNC_CHECK(!detail::VssIntentAdmission::acquire(journal, error));
    PrivateLiveRunnerTestAccess::drained(runner);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    STSYNC_CHECK(detail::VssIntentAdmission::acquire(journal, error) != nullptr);
}

STSYNC_TEST(private_live_runner_same_path_directory_replacement_invalidates_observation) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto root = path_from_utf8(temp.path().toStdString());
    std::filesystem::create_directory(root / "source");
    TavernRunner runner{RunStore(root / "runs")};
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    auto grants = std::make_shared<NativeShareStore>(temp.path() + "/shares");
    NativeShareMapping grant; QString error;
    STSYNC_CHECK(grants->grant("peer", temp.path() + "/source", &grant, &error));
    PrivateLiveRunnerTestAccess::bind_grant(runner, grants, grant);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    STSYNC_CHECK(runner.private_live_observed());
    std::error_code rename_error;
    std::filesystem::rename(root / "source", root / "old", rename_error);
    if (rename_error) {
        // Some platforms deny rename while the handle is held; this is not a
        // portable guarantee. A failed attempt must leave the original bound.
        STSYNC_CHECK(std::filesystem::exists(root / "source"));
        STSYNC_CHECK(!std::filesystem::exists(root / "old"));
        STSYNC_CHECK(runner.private_live_observed());
        std::cout << "[probe] runner rename denied by OS; original identity retained\n";
        return;
    }
    STSYNC_CHECK(!std::filesystem::exists(root / "source"));
    STSYNC_CHECK(!runner.private_live_observed());
    STSYNC_CHECK(std::filesystem::create_directory(root / "source"));
    STSYNC_CHECK(!runner.private_live_observed());
    std::cout << "[probe] runner rename succeeded; replacement identity rejected\n";
    const auto sent = process->sent.size();
    STSYNC_CHECK(!PrivateLiveRunnerTestAccess::exchange(runner, false).isEmpty());
    STSYNC_CHECK(process->sent.size() == sent && runner.maintenance() && process->stopped == 0);
}

STSYNC_TEST(live_source_directory_rejects_missing_relative_and_regular_file) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto root = path_from_utf8(temp.path().toStdString());
    STSYNC_CHECK(!LiveSourceDirectory::capture("relative"));
    STSYNC_CHECK(!LiveSourceDirectory::capture(root / "missing"));
    { std::ofstream file(root / "file"); file << "fixture"; }
    STSYNC_CHECK(!LiveSourceDirectory::capture(root / "file"));
    const auto anchor = LiveSourceDirectory::capture(root);
    STSYNC_CHECK(anchor && anchor->matches(root));
    STSYNC_CHECK(!anchor->matches(root / "missing"));
}
STSYNC_TEST(live_source_directory_does_not_claim_content_freeze) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto root = path_from_utf8(temp.path().toStdString());
    const auto anchor = LiveSourceDirectory::capture(root);
    STSYNC_CHECK(anchor != nullptr);
    { std::ofstream file(root / "writer"); file << "still writable"; }
    STSYNC_CHECK(anchor->matches(root)); // Identity only, never writer exclusion.
}
#ifdef _WIN32
STSYNC_TEST(live_source_directory_retained_identity_never_accepts_renamed_replacement) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto root = path_from_utf8(temp.path().toStdString());
    std::filesystem::create_directory(root / "source");
    auto anchor = LiveSourceDirectory::capture(root / "source");
    STSYNC_CHECK(anchor != nullptr);
    auto worker = anchor; anchor.reset();
    std::error_code error;
    std::filesystem::rename(root / "source", root / "old", error);
    if (error) {
        STSYNC_CHECK(std::filesystem::exists(root / "source"));
        STSYNC_CHECK(!std::filesystem::exists(root / "old"));
        STSYNC_CHECK(worker->matches(root / "source"));
        worker.reset(); error.clear();
        std::filesystem::rename(root / "source", root / "old", error);
        STSYNC_CHECK(!error);
        std::cout << "[probe] directory rename denied until handle release\n";
    } else {
        STSYNC_CHECK(!std::filesystem::exists(root / "source"));
        STSYNC_CHECK(!worker->matches(root / "source"));
        STSYNC_CHECK(std::filesystem::create_directory(root / "source"));
        STSYNC_CHECK(!worker->matches(root / "source"));
        // A new capture sees the replacement; the retained old object does not.
        const auto replacement = LiveSourceDirectory::capture(root / "source");
        STSYNC_CHECK(replacement && replacement->matches(root / "source"));
        STSYNC_CHECK(!worker->matches(root / "source"));
        std::cout << "[probe] directory rename succeeded; old handle rejects replacement\n";
    }
}
#else
STSYNC_TEST(live_source_directory_rejects_replacement_and_symlink) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto root = path_from_utf8(temp.path().toStdString());
    std::filesystem::create_directory(root / "source");
    const auto anchor = LiveSourceDirectory::capture(root / "source");
    STSYNC_CHECK(anchor != nullptr);
    std::filesystem::rename(root / "source", root / "old");
    STSYNC_CHECK(!anchor->matches(root / "source"));
    std::filesystem::create_directory(root / "source");
    STSYNC_CHECK(!anchor->matches(root / "source"));
    std::filesystem::create_directory_symlink(root / "old", root / "link");
    STSYNC_CHECK(!LiveSourceDirectory::capture(root / "link"));
}
#endif

STSYNC_TEST(live_source_directory_custody_survives_cancel_until_worker_drains) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner{RunStore(path_from_utf8((temp.path() + "/runs").toStdString()))};
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    auto grants = std::make_shared<NativeShareStore>(temp.path() + "/shares");
    NativeShareMapping grant; QString error;
    STSYNC_CHECK(grants->grant("peer", temp.path(), &grant, &error));
    PrivateLiveRunnerTestAccess::bind_grant(runner, grants, grant);
    const auto anchor = PrivateLiveRunnerTestAccess::anchor(runner);
    {
        ManagedLiveSourceHold hold(runner, tasks);
        PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
        PrivateLiveRunnerTestAccess::busy(runner, true);
    }
    STSYNC_CHECK(!anchor.expired());
    PrivateLiveRunnerTestAccess::drained(runner);
    STSYNC_CHECK(anchor.expired());
}

STSYNC_TEST(live_source_hold_helper_binding_requires_real_grant_and_retains_publication_denial) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8((temp.path() + "/runs").toStdString())));
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    ManagedLiveSourceHold hold(runner, tasks);
    PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
    STSYNC_CHECK(hold.observed());
    STSYNC_CHECK(hold.helper_capture_binding().empty());
    STSYNC_CHECK(!hold.helper_capture_current(std::string(64, 'a')));
    QString error;
    STSYNC_CHECK(!hold.authorize_publication(&error));
}
STSYNC_TEST(live_source_hold_helper_binding_rechecks_actual_grant_and_fixed_deadline) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    TavernRunner runner(RunStore(path_from_utf8((temp.path() + "/runs").toStdString())));
    TaskController tasks;
    auto process = std::make_shared<FakePrivateProcess>(); PrivateLiveRunnerTestAccess::prepare(runner, process);
    auto grants = std::make_shared<NativeShareStore>(temp.path() + "/shares");
    NativeShareMapping grant; QString error;
    STSYNC_CHECK(grants->grant("peer", temp.path(), &grant, &error));
    PrivateLiveRunnerTestAccess::bind_grant(runner, grants, grant);
    STSYNC_CHECK(PrivateLiveRunnerTestAccess::exchange(runner, true).isEmpty());
    ManagedLiveSourceHold hold(runner, tasks);
    PrivateLiveRunnerTestAccess::adopt(hold, runner, tasks);
    const auto binding = hold.helper_capture_binding();
    STSYNC_CHECK(binding.size() == 64 && hold.helper_capture_current(binding));
#ifdef _WIN32
    const auto held_identity = hold.helper_source_identity(binding);
    STSYNC_CHECK(held_identity && snapshot::valid_source_directory_identity(*held_identity));
#else
    STSYNC_CHECK(!hold.helper_source_identity(binding));
#endif
    STSYNC_CHECK(!hold.helper_capture_current(binding + "0"));
    auto changed = binding; changed.front() = changed.front() == '0' ? '1' : '0';
    STSYNC_CHECK(!hold.helper_capture_current(changed));
    STSYNC_CHECK(!hold.helper_source_identity(changed));
    PrivateLiveRunnerTestAccess::expire(runner);
    STSYNC_CHECK(!hold.helper_capture_current(binding));
    STSYNC_CHECK(hold.helper_capture_binding().empty());
    STSYNC_CHECK(!hold.helper_source_identity(binding));
    STSYNC_CHECK(!hold.authorize_publication(&error));
}
STSYNC_TEST(live_source_directory_native_identity_is_from_retained_object) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    STSYNC_CHECK(QDir().mkdir(temp.path() + "/other"));
    const auto a = LiveSourceDirectory::capture(path_from_utf8(temp.path().toStdString()));
    const auto b = LiveSourceDirectory::capture(path_from_utf8((temp.path() + "/other").toStdString()));
    STSYNC_CHECK(a && b);
#ifdef _WIN32
    const auto ai = a->native_identity(), again = a->native_identity(), bi = b->native_identity();
    STSYNC_CHECK(ai && again && bi);
    STSYNC_CHECK(ai && again && snapshot::same_source_directory_identity(*ai, *again));
    STSYNC_CHECK(ai && bi && !snapshot::same_source_directory_identity(*ai, *bi));
#else
    STSYNC_CHECK(!a->native_identity() && !b->native_identity());
#endif
}
