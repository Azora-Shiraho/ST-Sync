#include <test_support.hpp>
#include "bootstrap_test_access.hpp"
#include "runtime/managed_source_pause.hpp"
#include "runtime/native_session.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <functional>

namespace stsync::desktop {
struct BootstrapSourceBridgeTestAccess {
    static protocol::CapabilitySet capabilities(const NativeSession& session) { return session.advertised_capabilities(); }
    static void use_private_copy(NativeSession& session, std::unique_ptr<NativeBootstrapSource> source) {
        session.m_bootstrap = std::move(source);
    }
    static bool publication_allowed(const NativeSession& session, const NativeShareMapping& mapping,
                                    const protocol::BootstrapMessage& request, QString* error) {
        return session.bootstrap_publication_allowed(mapping, request, error);
    }
    static bool prepare(NativeSession& session, const NativeShareMapping& mapping,
                        const protocol::BootstrapMessage& request, QString* error) {
        return session.prepare_bootstrap(mapping, request, error);
    }
    static void receive_request(NativeSession& session, const protocol::BootstrapMessage& request) {
        session.m_state = NativeSession::State::Ready;
        session.m_hello = true; session.m_envelope = request.envelope;
        session.m_remote_capabilities.add(protocol::kBootstrapCapability);
        session.receive(protocol::MessageType::kTaskSubmit, protocol::bootstrap_to_json(request));
    }
    static void poll_stale_pending(NativeSession& session, const protocol::BootstrapMessage& request) {
        session.m_bootstrap_pending = true;
        session.m_bootstrap_prepare = request;
        session.m_bootstrap_ready = request;
        session.m_bootstrap_ready.snapshot_id = "stale-ready";
        session.m_bootstrap_timer.start();
        session.poll_bootstrap();
    }
    static bool idle_without_ready(const NativeSession& session) {
        return !session.m_bootstrap_pending && session.m_bootstrap_ready.snapshot_id.empty() &&
            !session.m_bootstrap_timer.isActive();
    }
};
}
namespace {
using namespace stsync::desktop;
namespace p = stsync::protocol;
template<class T> concept UnleasedPublicStart = requires(T& source, const NativeShareMapping& mapping,
                                                        const QJsonObject& request, QString* error) {
    source.start(mapping, request, error);
};
template<class T> concept BooleanBootstrapEnable = requires(T& session) {
    session.enable_bootstrap_for_frozen_source(true);
};
static_assert(!UnleasedPublicStart<NativeBootstrapSource>);
static_assert(!BooleanBootstrapEnable<NativeSession>);

bool await(const std::function<bool()>& done) {
    QElapsedTimer clock; clock.start();
    while (!done() && clock.elapsed() < 8000) { QCoreApplication::processEvents(); QThread::msleep(1); }
    return done();
}
bool write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(bytes) == bytes.size();
}
QByteArray read(const QString& path) {
    QFile file(path); return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
struct Fixture {
    QTemporaryDir temp;
    RunStore runs{path_from_utf8((temp.path() + "/runs").toStdString())};
    TaskController tasks;
    TavernRunner runner{runs};
    NativeShareStore shares{temp.path() + "/shares"};
    NativeShareMapping mapping;
    TavernLaunchSpec spec;
    QJsonObject request;
    Fixture() {
        QDir().mkpath(source_root() + "/data");
        STSYNC_CHECK(write(source_root() + "/server.js", "fixture-server"));
        STSYNC_CHECK(write(source_root() + "/data/profile.json", "fixture-profile"));
        spec.instance_id = "bridge-instance";
        spec.instance_directory = path_from_utf8(source_root().toStdString());
        spec.data_directory = spec.instance_directory / "data";
        spec.executable = spec.instance_directory / "never-executed";
        spec.entry_relative_path = "server.js"; spec.port = 0;
        runner.set_spec(spec, true);
        QString error; STSYNC_CHECK(shares.grant("fixture-peer", source_root(), &mapping, &error));
        request = {{"job_id", "bridge-job"}, {"source_relative", ""},
            {"mapping_id", mapping.mapping_id}, {"root_id", mapping.root_id},
            {"categories", QJsonArray{"source", "user_data", "plugins", "other"}},
            {"max_bytes", "10000"}, {"max_file_bytes", "10000"}};
    }
    QString source_root() const { return temp.path() + "/source"; }
    QString index_root() const { return temp.path() + "/staging/new-index"; }
    bool hold(ManagedSourcePause& pause) {
        return pause.begin("bridge-job", "bridge-instance", source_root()) &&
            await([&] { return !runner.busy(); }) && pause.phase() == ManagedSourcePause::Phase::ManagedStopped;
    }
    bool drained() { return await([&] { return !runner.busy() && !runner.maintenance() && !tasks.busy(); }); }
    bool source_unchanged() const {
        return read(source_root() + "/server.js") == "fixture-server" &&
            read(source_root() + "/data/profile.json") == "fixture-profile";
    }
    p::BootstrapMessage wire_request(const std::string& op, const QString& snapshot = {}) const {
        p::BootstrapMessage result; result.op = op; result.job_id = "bridge-job";
        result.mapping_id = mapping.mapping_id.toStdString(); result.root_id = mapping.root_id.toStdString();
        result.snapshot_id = snapshot.toStdString(); result.categories = {"source", "user_data", "plugins", "other"};
        result.max_bytes = result.max_file_bytes = 10000;
        result.envelope.task_id = result.job_id; result.envelope.request_id = "request"; result.envelope.session_id = "session";
        return result;
    }
};
}

STSYNC_TEST(source_bridge_stopped_lease_cannot_start_copy_when_external_writers_are_unknown) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks);
    STSYNC_CHECK(f.hold(pause)); const auto receipt = pause.receipt();
    STSYNC_CHECK(receipt.has_value()); if (!receipt) return;
    NativeBootstrapSource source(f.index_root()); QString error;
    STSYNC_CHECK(!source.start(pause, f.mapping, f.request, &error));
    STSYNC_CHECK(error.contains(QStringLiteral("外部写入")));
    STSYNC_CHECK(!source.busy() && source.snapshot().isEmpty());
    STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
    STSYNC_CHECK(f.source_unchanged()); STSYNC_CHECK(receipt->valid());
    STSYNC_CHECK(f.runner.maintenance() && f.tasks.busy());
    STSYNC_CHECK(!f.runner.request_start());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
    STSYNC_CHECK(!receipt->valid()); STSYNC_CHECK(!source.busy());
}

STSYNC_TEST(source_bridge_scope_and_staging_mismatches_fail_before_writes) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    QString error;
    const QStringList expected_errors{QStringLiteral("作业与停止租约不匹配"), QStringLiteral("受控实例目录不匹配"),
        QStringLiteral("路径不可安全核对"), QStringLiteral("共享授权范围不匹配"), QStringLiteral("共享授权范围不匹配"),
        QStringLiteral("临时目录必须"), QStringLiteral("临时目录必须"), QStringLiteral("共享授权范围不匹配")};
    for (int variant = 0; variant != 8; ++variant) {
        auto request = f.request; auto mapping = f.mapping; auto staging = f.index_root();
        if (variant == 0) request["job_id"] = "wrong-job";
        if (variant == 1) request["source_relative"] = "data";
        if (variant == 2) request["source_relative"] = "../outside";
        if (variant == 3) request["mapping_id"] = "wrong-mapping";
        if (variant == 4) mapping.grant_token.clear();
        if (variant == 5) staging = f.source_root() + "/new-temp";
        if (variant == 6) staging = f.temp.path();
        if (variant == 7) mapping.active = false;
        NativeBootstrapSource source(staging);
        error.clear(); STSYNC_CHECK(!source.start(pause, mapping, request, &error));
        STSYNC_CHECK(error.contains(expected_errors[variant]));
        STSYNC_CHECK(!error.contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(!source.busy() && source.snapshot().isEmpty());
        STSYNC_CHECK(!QFileInfo::exists(f.source_root() + "/new-temp"));
        STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
        STSYNC_CHECK(f.source_unchanged()); STSYNC_CHECK(pause.validate());
    }
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_bridge_valid_relative_source_reaches_the_external_writer_gate) {
    Fixture f; QTemporaryDir separate_staging;
    ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    NativeShareMapping parent_mapping; QString error;
    STSYNC_CHECK(f.shares.grant("parent-fixture-peer", f.temp.path(), &parent_mapping, &error));
    auto request = f.request; request["source_relative"] = "source";
    request["mapping_id"] = parent_mapping.mapping_id; request["root_id"] = parent_mapping.root_id;
    const auto staging = separate_staging.path() + "/not-created";
    NativeBootstrapSource source(staging);
    STSYNC_CHECK(!source.start(pause, parent_mapping, request, &error));
    STSYNC_CHECK(error.contains(QStringLiteral("外部写入")));
    STSYNC_CHECK(!QFileInfo::exists(staging)); STSYNC_CHECK(f.source_unchanged());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_bridge_external_or_unresolved_data_root_is_not_silently_omitted) {
    for (bool external : {false, true}) {
        Fixture f;
        if (external) {
            QDir().mkpath(f.temp.path() + "/external-data");
            STSYNC_CHECK(write(f.temp.path() + "/external-data/profile.json", "external-profile"));
            f.spec.data_directory = path_from_utf8((f.temp.path() + "/external-data").toStdString());
        } else f.spec.data_directory.clear();
        f.runner.set_spec(f.spec, true);
        ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
        NativeBootstrapSource source(f.index_root()); QString error;
        STSYNC_CHECK(!source.start(pause, f.mapping, f.request, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("独立资料目录")));
        STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging")); STSYNC_CHECK(f.source_unchanged());
        if (external) STSYNC_CHECK(read(f.temp.path() + "/external-data/profile.json") == "external-profile");
        STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
    }
}

STSYNC_TEST(source_bridge_cancellation_release_and_new_intent_invalidate_requests) {
    for (int variant = 0; variant != 3; ++variant) {
        Fixture f; ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
        if (variant == 0) f.tasks.request_cancel(f.tasks.active_task_id());
        else if (variant == 1) STSYNC_CHECK(pause.release());
        else {
            auto intent = f.runs.load(f.spec.instance_id).intent; ++intent.intent_version;
            STSYNC_CHECK(f.runs.save_intent(f.spec.instance_id, intent));
        }
        NativeBootstrapSource source(f.index_root()); QString error;
        STSYNC_CHECK(!source.start(pause, f.mapping, f.request, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("租约已失效")));
        STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
        STSYNC_CHECK(f.drained()); STSYNC_CHECK(f.source_unchanged());
    }
}

STSYNC_TEST(source_bridge_private_copy_restart_and_forged_metadata_never_grant_publication) {
    Fixture f; QString snapshot; QString error;
    {
        NativeBootstrapSource fixture_copy(f.index_root());
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(fixture_copy, f.mapping, f.request, &error));
        STSYNC_CHECK(await([&] { return !fixture_copy.busy(); })); snapshot = fixture_copy.snapshot();
        QJsonObject page; STSYNC_CHECK(fixture_copy.page(f.mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK(page["state"] == "private_copy" && page["publishable"] == false);
    }
    const auto metadata_path = QDir(f.index_root()).filePath(snapshot + "/complete.json");
    auto metadata = QJsonDocument::fromJson(read(metadata_path)).object();
    metadata["publishable"] = true; metadata["external_writers_excluded"] = true;
    metadata["state"] = "ready"; metadata["source_freeze_proven"] = true;
    metadata["invented_publication_proof"] = "trusted";
    STSYNC_CHECK(write(metadata_path, QJsonDocument(metadata).toJson(QJsonDocument::Compact)));
    const auto before = read(metadata_path);
    NativeBootstrapSource restored(f.index_root()); QJsonObject page;
    STSYNC_CHECK(restored.page(f.mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(page["state"] == "private_copy" && page["publishable"] == false);
    STSYNC_CHECK(!page.contains("external_writers_excluded") && !page.contains("source_freeze_proven"));
    STSYNC_CHECK(!page.contains("invented_publication_proof"));
    const auto summary_path = QDir(f.index_root()).filePath(snapshot + "/summary.json");
    auto summary = QJsonDocument::fromJson(read(summary_path)).object();
    summary["live_transaction_consistency_proven"] = true; summary["publishable"] = true;
    summary["external_writers_excluded"] = true; summary["consistency"] = "forged-live-freeze";
    STSYNC_CHECK(write(summary_path, QJsonDocument(summary).toJson(QJsonDocument::Compact)));
    QJsonObject reported_summary; STSYNC_CHECK(restored.summary(f.mapping, snapshot, &reported_summary, &error));
    STSYNC_CHECK(reported_summary["live_transaction_consistency_proven"] == false && reported_summary["publishable"] == false);
    STSYNC_CHECK(!reported_summary.contains("external_writers_excluded"));
    STSYNC_CHECK(reported_summary["consistency"] == "private_copy_with_rescan_not_live_transaction_snapshot");
    QFile copied; STSYNC_CHECK(restored.open_snapshot(f.mapping, snapshot, 0, &copied, &error));
    STSYNC_CHECK(copied.readAll() == "fixture-profile"); copied.close();
    ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    auto resume = f.request; resume["op"] = "resume"; resume["snapshot_id"] = snapshot;
    STSYNC_CHECK(!restored.authorize_publication(pause, f.mapping, resume, &error));
    STSYNC_CHECK(error.contains(QStringLiteral("外部写入")));
    STSYNC_CHECK(read(metadata_path) == before); STSYNC_CHECK(f.source_unchanged());
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
}

STSYNC_TEST(source_bridge_session_request_preparation_refuses_stopped_lease_without_enabling_capability) {
    Fixture f; ManagedSourcePause pause(f.runner, f.tasks); STSYNC_CHECK(f.hold(pause));
    QSslSocket socket;
    // The policy gate uses the real NativeSession object without claiming TLS
    // pairing coverage. No connection or user identity is created by this test.
    NativeSession session(socket, f.temp.path() + "/missing-fixture-identity", {}, false);
    session.attach_share(&f.shares, nullptr);
    QString missing_error;
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::prepare(session, f.mapping, f.wire_request("prepare"), &missing_error));
    STSYNC_CHECK(missing_error.contains(QStringLiteral("没有绑定")));
    session.attach_bootstrap_pause(&pause);
    BootstrapSourceBridgeTestAccess::use_private_copy(session, std::make_unique<NativeBootstrapSource>(f.index_root()));
    const auto capabilities = BootstrapSourceBridgeTestAccess::capabilities(session);
    STSYNC_CHECK(capabilities.has("file.read.manifest")); STSYNC_CHECK(!capabilities.has(p::kBootstrapCapability));
    for (const auto& op : {std::string("prepare"), std::string("resume")}) {
        auto request = f.wire_request(op, op == "resume" ? "old-snapshot" : QString{}); QString error;
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::publication_allowed(session, f.mapping, request, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::prepare(session, f.mapping, request, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("外部写入")));
        STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    }
    STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging"));
    STSYNC_CHECK(pause.release()); STSYNC_CHECK(f.drained());
    QString error;
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::publication_allowed(session, f.mapping, f.wire_request("prepare"), &error));
    STSYNC_CHECK(f.source_unchanged());
}

STSYNC_TEST(source_bridge_session_dispatch_and_poll_do_not_promote_untrusted_snapshot) {
    Fixture f; QSslSocket socket;
    NativeSession session(socket, f.temp.path() + "/missing-fixture-identity", {}, false);
    session.attach_share(&f.shares, nullptr);
    auto pause = std::make_unique<ManagedSourcePause>(f.runner, f.tasks); STSYNC_CHECK(f.hold(*pause));
    session.attach_bootstrap_pause(pause.get());
    BootstrapSourceBridgeTestAccess::use_private_copy(session, std::make_unique<NativeBootstrapSource>(f.index_root()));
    // Exercise the real control dispatcher, not a TLS peer or a trusted identity.
    // A remote capability cannot enable this local capability.
    BootstrapSourceBridgeTestAccess::receive_request(session, f.wire_request("prepare"));
    STSYNC_CHECK(session.state() == NativeSession::State::Ready);
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    BootstrapSourceBridgeTestAccess::receive_request(session, f.wire_request("resume", "persisted-snapshot"));
    STSYNC_CHECK(session.state() == NativeSession::State::Ready);
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    // A queued stale poll must discard a seeded ready value on authorization failure.
    BootstrapSourceBridgeTestAccess::poll_stale_pending(session, f.wire_request("resume", "persisted-snapshot"));
    STSYNC_CHECK(BootstrapSourceBridgeTestAccess::idle_without_ready(session));
    pause.reset(); STSYNC_CHECK(f.drained());
    QString error;
    STSYNC_CHECK(!BootstrapSourceBridgeTestAccess::prepare(session, f.mapping, f.wire_request("prepare"), &error));
    STSYNC_CHECK(error.contains(QStringLiteral("没有绑定")));
    STSYNC_CHECK(!QFileInfo::exists(f.temp.path() + "/staging")); STSYNC_CHECK(f.source_unchanged());
}
