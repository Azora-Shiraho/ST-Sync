// Runtime cases: identity, run state, storage, control and the platform layer.
//
// The cases use the same harness as the core tests (tests/unit/test_support.hpp)
// and the Qt free entry point of desktop_test_main.cpp. Everything that starts
// a real process is bounded in time: the process cases start a short system
// program, check the recorded identity and end what they started.

#include <test_support.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include <QEventLoop>
#include <QObject>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include "runtime/native_receive.hpp"
#include "runtime/native_share.hpp"
#include "runtime/native_session.hpp"
#include "runtime/owned_helper_process.hpp"
#include <QPointer>
#include <QJsonObject>
#include "runtime/native_bootstrap.hpp"
#include "bootstrap_test_access.hpp"
#include "test_harness_helpers.hpp"
#include "stsync/core/sha256.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include "runtime/native_task_store.hpp"
#include <QDir>
#include <QString>

#include "engine/install_plan.hpp"
#include "engine/run_state.hpp"
#include "runtime/install_controller.hpp"
#include "runtime/component_prepare.hpp"
#include "runtime/process_handle.hpp"
#include "runtime/run_store.hpp"
#include "runtime/service_probe.hpp"
#include "runtime/task_controller.hpp"
#include "runtime/tavern_runner.hpp"
#include "runtime/verified_managed_candidate.hpp"
#include "stsync/core/content.hpp"
#include "stsync/protocol/json.hpp"

namespace protocol = stsync::protocol;

namespace stsync::desktop {
struct ManagedCandidateTestAccess {
    static ManagedSnapshotVerifier expected() {
        ManagedSnapshotVerifier value;
        value.m_files.insert("server.js",{3,QCryptographicHash::hash("app",QCryptographicHash::Sha256).toHex()});
        value.m_files.insert("node_modules/dependency.js",{3,QCryptographicHash::hash("dep",QCryptographicHash::Sha256).toHex()});
        value.m_directories.insert("node_modules");
        return value;
    }
};
}

STSYNC_TEST(managed_candidate_snapshot_checks_complete_program_and_dependency_content) {
    const auto app=QCryptographicHash::hash("app",QCryptographicHash::Sha256).toHex();
    const auto dep=QCryptographicHash::hash("dep",QCryptographicHash::Sha256).toHex();
    auto valid=stsync::desktop::ManagedCandidateTestAccess::expected();
    STSYNC_CHECK(valid.directory("node_modules")&&valid.directory("data"));
    STSYNC_CHECK(valid.file("server.js",3,app)&&valid.file("node_modules/dependency.js",3,dep));
    STSYNC_CHECK(valid.file("data/chat.json",7,QByteArray(64,'a'))&&valid.finish());
    auto missing=stsync::desktop::ManagedCandidateTestAccess::expected();
    STSYNC_CHECK(missing.directory("node_modules")&&missing.file("server.js",3,app));
    STSYNC_CHECK(!missing.finish());
    auto changed=stsync::desktop::ManagedCandidateTestAccess::expected();
    STSYNC_CHECK(!changed.file("node_modules/dependency.js",3,app));
    STSYNC_CHECK(!changed.finish());
    auto added=stsync::desktop::ManagedCandidateTestAccess::expected();
    STSYNC_CHECK(!added.file("plugin.js",3,app)&&!added.finish());
    auto addedDirectory=stsync::desktop::ManagedCandidateTestAccess::expected();
    STSYNC_CHECK(!addedDirectory.directory("plugins")&&!addedDirectory.finish());
}

STSYNC_TEST(managed_candidate_cancelled_before_source_access) {
    QString error;
    const auto result = stsync::desktop::VerifiedManagedCandidate::verify(
        QString(), QString(), QString(), QString(), &error, [] { return true; });
    STSYNC_CHECK(!result);
    STSYNC_CHECK(error == QStringLiteral("候选核验已取消。"));
}

STSYNC_TEST(managed_candidate_source_root_uses_canonical_native_path) {
    QTemporaryDir temp; STSYNC_CHECK(temp.isValid());
    const auto expected=QFileInfo(temp.path()).canonicalFilePath();
    const auto native=QDir::toNativeSeparators(temp.path());
    STSYNC_CHECK(stsync::desktop::canonical_managed_source_root(native)==expected);
    STSYNC_CHECK(stsync::desktop::canonical_managed_source_root(temp.path())==expected);
    STSYNC_CHECK(stsync::desktop::canonical_managed_source_root(temp.path()+"/missing").isEmpty());
    const auto filePath=temp.path()+"/file";
    QFile file(filePath); STSYNC_CHECK(file.open(QIODevice::WriteOnly));file.close();
    STSYNC_CHECK(stsync::desktop::canonical_managed_source_root(filePath).isEmpty());
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>

#include <ws2tcpip.h>
#include <windows.h>

#include <tlhelp32.h>
#endif

namespace {

namespace fs = std::filesystem;

using namespace stsync::desktop;

constexpr std::uint32_t kShortWaitMs = 15000;

// ---------------------------------------------------------------------------
// Paths and files.
// ---------------------------------------------------------------------------

// The repository and build paths contain non-ASCII characters, so every path is
// built from explicit UTF-8 bytes.
fs::path from_utf8_path(const std::string& text) {
    return fs::path(std::u8string(text.begin(), text.end()));
}

fs::path temp_root() {
#ifdef STSYNC_DESKTOP_TEST_TMP_DIR
    const std::string configured = STSYNC_DESKTOP_TEST_TMP_DIR;
    if (!configured.empty()) {
        const fs::path candidate = from_utf8_path(configured);
        std::error_code code;
        fs::create_directories(candidate, code);
        if (!code) {
            return candidate;
        }
    }
#endif
    std::error_code code;
    const fs::path fallback = fs::temp_directory_path(code) / "stsync-desktop-tests";
    fs::create_directories(fallback, code);
    return fallback;
}

fs::path make_temp_directory(const std::string& name) {
    const fs::path directory = temp_root() / from_utf8_path(name);
    return test_harness::reset_fixture_directory(directory);
}

bool write_text_file(const fs::path& file, const std::string& text) {
    std::error_code code;
    fs::create_directories(file.parent_path(), code);
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream << text;
    return static_cast<bool>(stream);
}

std::string read_text_file(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return {};
    }
    return std::string((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
}

// A stub npm that ignores its arguments and reports success, so an install case
// never reaches the network. It records its arguments, which proves the
// dependency stage ran.
bool write_npm_stub(const fs::path& instance_directory) {
    const fs::path tools = instance_directory / ".stsync-tools";
    std::error_code code;
    fs::create_directories(tools, code);
    if (code) {
        return false;
    }
    // The marker shim is never executed: the production resolver selects this
    // adjacent CLI and the test host's Node, with no network or shell involved.
    return write_text_file(instance_directory / "package.json", "{\"name\":\"fixture\"}") &&
           write_text_file(tools / "npm.cmd", "@exit /b 99\r\n") &&
           write_text_file(tools / "node_modules/npm/bin/npm-cli.js",
                           "const fs = require('fs');\n"
                           "const path = require('path');\n"
                           "fs.writeFileSync(path.resolve(__dirname, '../../../npm-invocation.txt'), "
                           "JSON.stringify(process.argv.slice(2)));\n");
}

// ---------------------------------------------------------------------------
// Qt event loop.
// ---------------------------------------------------------------------------

QCoreApplication& test_application() {
    if (!QCoreApplication::instance())
        throw std::logic_error("Qt runtime tests require the main-scoped QCoreApplication");
    return *QCoreApplication::instance();
}

// Deferred work of the controllers runs on the event loop, so a case that
// starts one has to let the loop turn.
void pump_events(int rounds = 20) {
    for (int index = 0; index < rounds; ++index) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
}

void wait_install_finished(InstallController& controller) {
    QElapsedTimer timer;
    timer.start();
    while (controller.running() && timer.elapsed() < 30000) {
        pump_events(1);
        QThread::msleep(1);
    }
    STSYNC_CHECK(!controller.running());
}

// ---------------------------------------------------------------------------
// Platform helpers for the process cases.
// ---------------------------------------------------------------------------

#if defined(_WIN32)

fs::path system_program(const wchar_t* name) {
    wchar_t directory[MAX_PATH] = {};
    const UINT length = GetSystemDirectoryW(directory, MAX_PATH);
    if (length == 0) {
        return {};
    }
    fs::path path(directory);
    path /= name;
    return path;
}

ProcessStartRequest short_process_request() {
    ProcessStartRequest request;
    request.executable = system_program(L"cmd.exe");
    request.arguments = {"/c", "ping", "-n", "30", "127.0.0.1"};
    request.detached_console = false;
    return request;
}

std::uint32_t find_child_process(std::uint32_t parent, const wchar_t* executable) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    std::uint32_t found = 0;
    if (Process32FirstW(snapshot, &entry) != 0) {
        do {
            if (entry.th32ParentProcessID == parent &&
                _wcsicmp(entry.szExeFile, executable) == 0) {
                found = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry) != 0);
    }
    CloseHandle(snapshot);
    return found;
}

// ---------------------------------------------------------------------------
// A minimal HTTP server on the loopback interface: the service probe and the
// runner cases need a port that is really occupied and a service that answers.
// ---------------------------------------------------------------------------

class MiniHttpServer {
public:
    MiniHttpServer() = default;
    MiniHttpServer(const MiniHttpServer&) = delete;
    MiniHttpServer& operator=(const MiniHttpServer&) = delete;
    ~MiniHttpServer() { stop(); }

    bool start() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            return false;
        }
        m_started = true;
        m_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (m_listen == INVALID_SOCKET) {
            return false;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = 0;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(m_listen, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            return false;
        }
        if (listen(m_listen, 8) != 0) {
            return false;
        }
        int length = sizeof(address);
        if (getsockname(m_listen, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            return false;
        }
        m_port = ntohs(address.sin_port);
        m_thread = std::thread([this]() { serve(); });
        return true;
    }

    void stop() {
        if (!m_started) {
            return;
        }
        m_stopping = true;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        if (m_listen != INVALID_SOCKET) {
            closesocket(m_listen);
            m_listen = INVALID_SOCKET;
        }
        WSACleanup();
        m_started = false;
    }

    std::uint16_t port() const { return m_port; }

private:
    void serve() {
        while (!m_stopping) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(m_listen, &readable);
            timeval timeout{};
            timeout.tv_sec = 0;
            timeout.tv_usec = 50000;
            const int selected = select(0, &readable, nullptr, nullptr, &timeout);
            if (selected <= 0) {
                continue;
            }
            SOCKET client = accept(m_listen, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                continue;
            }
            char request[1024] = {};
            const int received = recv(client, request, static_cast<int>(sizeof(request) - 1), 0);
            if (received <= 0) {
                // A probe that only checks occupancy closes without a request.
                closesocket(client);
                continue;
            }
            const char* response =
                "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 2\r\n"
                "Connection: close\r\n\r\nOK";
            send(client, response, static_cast<int>(std::char_traits<char>::length(response)), 0);
            closesocket(client);
        }
    }

    SOCKET m_listen{INVALID_SOCKET};
    std::thread m_thread;
    std::uint16_t m_port{0};
    bool m_started{false};
    bool m_stopping{false};
};

std::uint16_t find_free_port() {
    static const bool ready = []() {
        WSADATA data{};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    if (!ready) {
        return 0;
    }
    SOCKET handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == INVALID_SOCKET) {
        return 0;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = 0;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::uint16_t port = 0;
    if (bind(handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
        int length = sizeof(address);
        if (getsockname(handle, reinterpret_cast<sockaddr*>(&address), &length) == 0) {
            port = ntohs(address.sin_port);
        }
    }
    closesocket(handle);
    return port;
}

#else

class MiniHttpServer {
public:
    bool start() { return false; }
    void stop() {}
    std::uint16_t port() const { return 0; }
};

std::uint16_t find_free_port() { return 0; }

#endif  // _WIN32

}  // namespace

// ---------------------------------------------------------------------------
// Run state: intent, generation and the pure decision.
// ---------------------------------------------------------------------------

STSYNC_TEST(run_state_intent_version_and_old_generation_stale) {
    STSYNC_CHECK_EQ(std::string(to_string(RunIntent::kStopped)), std::string("stopped"));
    STSYNC_CHECK_EQ(std::string(to_string(RunIntent::kRunning)), std::string("running"));
    STSYNC_CHECK(parse_run_intent("running").has_value());
    STSYNC_CHECK(parse_run_intent("stopped").has_value());
    STSYNC_CHECK(!parse_run_intent("paused").has_value());
    STSYNC_CHECK(!parse_run_intent("").has_value());

    RunIntentState state;
    STSYNC_CHECK(!state.wants_running());
    STSYNC_CHECK_EQ(state.intent_version, 0u);

    // A start request advances the intent version and the intent itself.
    state = apply_intent(state, RunIntent::kRunning, false);
    STSYNC_CHECK(state.wants_running());
    STSYNC_CHECK_EQ(state.intent_version, 1u);
    STSYNC_CHECK(!state.updated_utc.empty());

    // A manual stop advances it again, which is what invalidates an older
    // automatic restart decision.
    state = apply_intent(state, RunIntent::kStopped, true);
    STSYNC_CHECK(!state.wants_running());
    STSYNC_CHECK_EQ(state.intent_version, 2u);

    // Repeating the same intent automatically changes nothing.
    const RunIntentState repeated = apply_intent(state, RunIntent::kStopped, false);
    STSYNC_CHECK_EQ(repeated.intent_version, 2u);

    // The launch generation is one above everything seen so far.
    RunRecord record;
    record.instance_id = "instance-a";
    record.generation = 7;
    record.intent_version = 1;
    record.process.pid = 4242;
    record.process.creation_time_ticks = 99;
    record.process.platform = "windows";
    STSYNC_CHECK_EQ(next_generation(state, record), 8u);
    STSYNC_CHECK_EQ(next_generation(state, std::nullopt), 1u);
    STSYNC_CHECK_EQ(next_generation(repeated, record), 8u);

    // The receipt of the older intent version is stale, so the live process it
    // describes must be stopped rather than adopted.
    RunObservation observation;
    observation.recorded_process_live = true;
    const ReconciledRun reconciled = reconcile_run(state, record, observation);
    STSYNC_CHECK(reconciled.action == RunReconcileAction::kStopStale);
    STSYNC_CHECK(reconciled.record_is_stale);
    STSYNC_CHECK(!reconciled.record_matches_intent);
    STSYNC_CHECK(reconciled.process_is_managed);
}

STSYNC_TEST(run_state_reconcile_covers_every_action) {
    RunIntentState running;
    running.intent = RunIntent::kRunning;
    running.intent_version = 3;
    const RunIntentState stopped;

    RunRecord record;
    record.instance_id = "instance-a";
    record.generation = 2;
    record.intent_version = 3;
    record.process.pid = 100;
    record.process.creation_time_ticks = 5;
    record.process.platform = "windows";

    RunObservation nothing;
    RunObservation live;
    live.recorded_process_live = true;
    RunObservation foreign;
    foreign.port_in_use = true;
    foreign.detail = "端口 8000 已被占用。";

    // 1. Nothing runs and the user wants it running.
    const ReconciledRun fresh = reconcile_run(running, std::nullopt, nothing);
    STSYNC_CHECK(fresh.action == RunReconcileAction::kStartFresh);
    STSYNC_CHECK(!fresh.process_is_managed);
    STSYNC_CHECK(!fresh.record_is_stale);

    // 2. Our recorded process is alive and the user wants it running.
    const ReconciledRun adopt = reconcile_run(running, record, live);
    STSYNC_CHECK(adopt.action == RunReconcileAction::kAdoptLive);
    STSYNC_CHECK(adopt.process_is_managed);
    STSYNC_CHECK(adopt.record_matches_intent);
    STSYNC_CHECK(!adopt.record_is_stale);

    // 3. A process this application did not start holds the port.
    const ReconciledRun external = reconcile_run(running, std::nullopt, foreign);
    STSYNC_CHECK(external.action == RunReconcileAction::kExternalLive);
    STSYNC_CHECK(!external.process_is_managed);
    STSYNC_CHECK(external.detail.find("端口 8000 已被占用。") != std::string::npos);

    // 4. The user wants it stopped and nothing runs.
    const ReconciledRun idle = reconcile_run(stopped, std::nullopt, nothing);
    STSYNC_CHECK(idle.action == RunReconcileAction::kStayStopped);
    STSYNC_CHECK(!idle.process_is_managed);
    STSYNC_CHECK(!idle.record_is_stale);

    // 5. The user wants it stopped but our process is still alive.
    const ReconciledRun stop_stale = reconcile_run(stopped, record, live);
    STSYNC_CHECK(stop_stale.action == RunReconcileAction::kStopStale);
    STSYNC_CHECK(stop_stale.process_is_managed);
    STSYNC_CHECK(stop_stale.record_is_stale);

    // 6. The user wants it stopped and the recorded process is gone.
    const ReconciledRun record_stale = reconcile_run(stopped, record, nothing);
    STSYNC_CHECK(record_stale.action == RunReconcileAction::kRecordStale);
    STSYNC_CHECK(record_stale.record_is_stale);
    STSYNC_CHECK(!record_stale.process_is_managed);

    // Every action is named and every detail is Simplified Chinese prose.
    const RunReconcileAction actions[] = {
        RunReconcileAction::kStartFresh,  RunReconcileAction::kAdoptLive,
        RunReconcileAction::kExternalLive, RunReconcileAction::kStayStopped,
        RunReconcileAction::kStopStale,   RunReconcileAction::kRecordStale};
    for (const RunReconcileAction action : actions) {
        const std::string name = to_string(action);
        STSYNC_CHECK(!name.empty());
        STSYNC_CHECK(name.find(' ') == std::string::npos);
    }
    STSYNC_CHECK(fresh.detail.find("。") != std::string::npos);
    STSYNC_CHECK(adopt.detail.find("。") != std::string::npos);
    STSYNC_CHECK(stop_stale.detail.find("。") != std::string::npos);
}

STSYNC_TEST(run_state_json_round_trip) {
    RunIntentState state;
    state.intent = RunIntent::kRunning;
    state.intent_version = 9007199254740993ull;  // beyond double precision
    state.last_generation = 42;
    state.updated_utc = "2026-10-15T12:00:00Z";

    const std::optional<RunIntentState> intent =
        run_intent_from_json(run_intent_to_json(state));
    STSYNC_CHECK(intent.has_value());
    if (intent.has_value()) {
        STSYNC_CHECK(intent->wants_running());
        STSYNC_CHECK_EQ(intent->intent_version, state.intent_version);
        STSYNC_CHECK_EQ(intent->last_generation, state.last_generation);
        STSYNC_CHECK_EQ(intent->updated_utc, state.updated_utc);
    }
    STSYNC_CHECK(!run_intent_from_json(protocol::JsonValue::null()).has_value());
    STSYNC_CHECK(!run_intent_from_json(protocol::JsonValue::string("running")).has_value());
    STSYNC_CHECK(!run_intent_from_json(protocol::JsonValue::object({})).has_value());

    RunRecord record;
    record.instance_id = "实例-一";
    record.generation = 11;
    record.process.pid = 4321;
    record.process.creation_time_ticks = 132000000000000000ull;
    record.process.platform = "windows";
    record.process.command_line_digest = "0123456789abcdef";
    record.process.executable = "C:\\Program Files\\Node\\node.exe";
    record.intent_version = 3;
    record.started_utc = "2026-10-15T12:00:00Z";
    record.stopped_utc = "2026-10-15T13:00:00Z";
    record.entry_relative_path = "server.js";
    record.working_directory = "C:\\资料\\酒馆";
    record.port = 8000;

    const std::optional<RunRecord> parsed = run_record_from_json(run_record_to_json(record));
    STSYNC_CHECK(parsed.has_value());
    if (parsed.has_value()) {
        STSYNC_CHECK_EQ(parsed->instance_id, record.instance_id);
        STSYNC_CHECK_EQ(parsed->generation, record.generation);
        STSYNC_CHECK_EQ(parsed->intent_version, record.intent_version);
        STSYNC_CHECK(parsed->process == record.process);
        STSYNC_CHECK_EQ(parsed->process.creation_time_ticks, record.process.creation_time_ticks);
        STSYNC_CHECK_EQ(parsed->process.executable, record.process.executable);
        STSYNC_CHECK_EQ(parsed->port, record.port);
        STSYNC_CHECK_EQ(parsed->entry_relative_path, record.entry_relative_path);
        STSYNC_CHECK_EQ(parsed->working_directory, record.working_directory);
        STSYNC_CHECK_EQ(parsed->stopped_utc, record.stopped_utc);
    }
    // A document without an instance identity is not a receipt.
    STSYNC_CHECK(!run_record_from_json(protocol::JsonValue::object({})).has_value());
    STSYNC_CHECK(!run_record_from_json(protocol::JsonValue::null()).has_value());
}

STSYNC_TEST(run_record_data_directory_preserves_legacy_and_explicit_default) {
    RunRecord record;
    record.instance_id = "data-binding";
    const auto legacy_json = run_record_to_json(record);
    STSYNC_CHECK(legacy_json.find("data_directory") == nullptr);
    const auto legacy = run_record_from_json(legacy_json);
    STSYNC_CHECK(legacy.has_value() && !legacy->data_directory.has_value());

    record.data_directory = std::string{};
    const auto default_json = run_record_to_json(record);
    STSYNC_CHECK(default_json.find("data_directory") != nullptr);
    const auto explicit_default = run_record_from_json(default_json);
    STSYNC_CHECK(explicit_default.has_value() && explicit_default->data_directory.has_value());
    if (explicit_default && explicit_default->data_directory)
        STSYNC_CHECK(explicit_default->data_directory->empty());

    record.data_directory = "/data/tavern";
    const auto explicit_path = run_record_from_json(run_record_to_json(record));
    STSYNC_CHECK(explicit_path.has_value() && explicit_path->data_directory == record.data_directory);
    for (const auto& invalid : {protocol::JsonValue::null(), protocol::JsonValue::integer(7),
                                protocol::JsonValue::object({})}) {
        const auto json = protocol::JsonValue::object({
            {"instance_id", protocol::JsonValue::string("data-binding")},
            {"data_directory", invalid}});
        STSYNC_CHECK(!run_record_from_json(json).has_value());
    }
}

STSYNC_TEST(run_state_process_identity_round_trip_and_reuse_guard) {
    const RunRecordIdentity current = current_process_identity();
    STSYNC_CHECK(current.present());
    STSYNC_CHECK(!current.platform.empty());
    STSYNC_CHECK(current.creation_time_ticks != 0);
    STSYNC_CHECK(!current.executable.empty());
    STSYNC_CHECK(!current.command_line_digest.empty());
    STSYNC_CHECK(process_identity_live(current));

    // Reading the identity of the same process again yields the same identity.
    const RunRecordIdentity again = process_identity_of(current.pid);
    STSYNC_CHECK(again.present());
    STSYNC_CHECK(again == current);
    STSYNC_CHECK_EQ(again.creation_time_ticks, current.creation_time_ticks);
    STSYNC_CHECK_EQ(again.platform, current.platform);

    // A reused identifier is a different process: the same identifier with a
    // different creation time is never reported as live.
    RunRecordIdentity reused = current;
    reused.creation_time_ticks = current.creation_time_ticks + 1;
    STSYNC_CHECK(!(reused == current));
    STSYNC_CHECK(!process_identity_live(reused));

    // An empty or unknown identity cannot be a live process.
    const RunRecordIdentity empty;
    STSYNC_CHECK(!empty.present());
    STSYNC_CHECK(!process_identity_live(empty));
    STSYNC_CHECK(!process_identity_of(0).present());
    const RunRecordIdentity impossible = process_identity_of(0xfffffffeu);
    STSYNC_CHECK(!impossible.present());
    STSYNC_CHECK(!process_identity_live(impossible));
    STSYNC_CHECK(!process_identity_live(reused));
}

// ---------------------------------------------------------------------------
// Run store: one file per instance, atomic replacement, pruning.
// ---------------------------------------------------------------------------

STSYNC_TEST(run_store_atomic_replace_and_prune) {
    const fs::path directory = make_temp_directory("run_store");
    RunStore store(directory);
    STSYNC_CHECK(store.instances().empty());

    std::string error;
    const StoredRunState missing = store.load("instance-a", &error);
    STSYNC_CHECK(error.empty());  // a missing file is not an error
    STSYNC_CHECK(!missing.intent_present);
    STSYNC_CHECK(!missing.record_present);

    RunRecord record;
    record.instance_id = "instance-a";
    record.generation = 3;
    record.process.pid = 1234;
    record.process.creation_time_ticks = 5678;
    record.process.platform = "windows";
    record.intent_version = 2;
    record.port = 8000;

    STSYNC_CHECK(store.save_record(record, &error));
    STSYNC_CHECK(error.empty());
    const StoredRunState written = store.load("instance-a", &error);
    STSYNC_CHECK(written.record_present);
    STSYNC_CHECK(!written.intent_present);
    STSYNC_CHECK(written.record.has_value());
    if (written.record.has_value()) {
        STSYNC_CHECK_EQ(written.record->generation, 3u);
    }

    // The intent shares the file with the receipt of its instance.
    RunIntentState intent;
    intent.intent = RunIntent::kRunning;
    intent.intent_version = 2;
    STSYNC_CHECK(store.save_intent("instance-a", intent, &error));
    const StoredRunState both = store.load("instance-a", &error);
    STSYNC_CHECK(both.intent_present);
    STSYNC_CHECK(both.record_present);
    STSYNC_CHECK(both.intent.wants_running());

    // Replacing a file leaves exactly one valid document and no temporary file.
    STSYNC_CHECK(store.save_record(record, &error));
    std::size_t documents = 0;
    std::size_t temporary = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {
        const std::string name = entry.path().filename().string();
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0) {
            ++temporary;
        } else {
            ++documents;
        }
    }
    STSYNC_CHECK_EQ(documents, 1u);
    STSYNC_CHECK_EQ(temporary, 0u);
    const std::optional<protocol::JsonValue> document =
        protocol::parse_json(read_text_file(store.file_for("instance-a")));
    STSYNC_CHECK(document.has_value());
    STSYNC_CHECK(document.has_value() && document->find("record") != nullptr);

    // An identifier that is not a portable file name still maps to one file and
    // is listed back under its own identity.
    RunRecord other = record;
    other.instance_id = "实例 identity/2026";
    other.generation = 1;
    STSYNC_CHECK(store.save_record(other, &error));
    STSYNC_CHECK(error.empty());
    STSYNC_CHECK(store.file_for("instance-a") != store.file_for(other.instance_id));
    const std::vector<std::string> instances = store.instances();
    STSYNC_CHECK_EQ(instances.size(), 2u);
    STSYNC_CHECK(std::find(instances.begin(), instances.end(), other.instance_id) !=
                 instances.end());

    // Pruning drops the instances that no longer exist.
    STSYNC_CHECK_EQ(store.prune({"instance-a"}), 1u);
    const std::vector<std::string> remaining = store.instances();
    STSYNC_CHECK_EQ(remaining.size(), 1u);
    STSYNC_CHECK(!remaining.empty() && remaining.front() == "instance-a");
    STSYNC_CHECK_EQ(store.prune({"instance-a"}), 0u);

    // Clearing the receipt keeps the intent, and clearing twice is harmless.
    STSYNC_CHECK(store.clear_record("instance-a", &error));
    const StoredRunState cleared = store.load("instance-a", &error);
    STSYNC_CHECK(cleared.intent_present);
    STSYNC_CHECK(!cleared.record_present);
    STSYNC_CHECK(store.clear_record("instance-a", &error));
    STSYNC_CHECK(store.clear_record("missing-instance", &error));

    // A receipt without an identity cannot be stored.
    RunRecord nameless;
    nameless.generation = 1;
    STSYNC_CHECK(!store.save_record(nameless, &error));
    STSYNC_CHECK(!error.empty());
}

// ---------------------------------------------------------------------------
// Process layer.
// ---------------------------------------------------------------------------

STSYNC_TEST(process_handle_command_line_quotes_without_shell) {
    const fs::path executable = from_utf8_path("C:\\Program Files\\Node\\node.exe");
    const std::string line = build_command_line(
        executable, {"server.js", "two words", "quote\"inside", "", "trail\\", "a b\\", "a&b|c>d"});
    STSYNC_CHECK(line.rfind("\"C:\\Program Files\\Node\\node.exe\"", 0) == 0);
    // An argument without a space or a quote stays as it is.
    STSYNC_CHECK(line.find(" server.js") != std::string::npos);
    STSYNC_CHECK(line.find("\"two words\"") != std::string::npos);
    STSYNC_CHECK(line.find("\"quote\\\"inside\"") != std::string::npos);
    STSYNC_CHECK(line.find(" \"\"") != std::string::npos);
    // A trailing backslash is only doubled when the argument is quoted.
    STSYNC_CHECK(line.find(" trail\\") != std::string::npos);
    STSYNC_CHECK(line.find("\"a b\\\\\"") != std::string::npos);
    // Shell metacharacters stay literal data: no interpreter is inserted.
    STSYNC_CHECK(line.find("a&b|c>d") != std::string::npos);
    STSYNC_CHECK(line.find("cmd.exe") == std::string::npos);
    STSYNC_CHECK(line.find("cmd /c") == std::string::npos);
    STSYNC_CHECK(line.find(" && ") == std::string::npos);
}

#if defined(_WIN32)

STSYNC_TEST(process_handle_force_stop_ends_the_process_tree) {
    const ProcessStartRequest request = short_process_request();
    if (!fs::exists(request.executable)) {
        return;  // no system shell on this host: nothing to start
    }
    const ProcessStartResult started = start_process(request);
    STSYNC_CHECK(started.ok());
    if (!started.ok()) {
        return;
    }

    const std::uint32_t parent = started.handle->child().identity.pid;
    STSYNC_CHECK(parent != 0);
    STSYNC_CHECK(started.handle->child().started);
    STSYNC_CHECK(!started.handle->child().identity.command_line_digest.empty());
    STSYNC_CHECK(started.handle->is_running());

    // The shell starts the ping as its own child; that child has to die too.
    std::uint32_t child_pid = 0;
    for (int attempt = 0; attempt < 60 && child_pid == 0; ++attempt) {
        child_pid = find_child_process(parent, L"PING.EXE");
        if (child_pid == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    STSYNC_CHECK(child_pid != 0);
    const RunRecordIdentity child_identity = process_identity_of(child_pid);

    STSYNC_CHECK(started.handle->force_stop());
    STSYNC_CHECK(!started.handle->is_running());

    bool child_gone = !child_identity.present();
    for (int attempt = 0; attempt < 40 && !child_gone; ++attempt) {
        child_gone = !process_identity_live(child_identity);
        if (!child_gone) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    STSYNC_CHECK(child_gone);

    // The tree was ended once; a second request has nothing to end.
    STSYNC_CHECK(!started.handle->force_stop());
}

STSYNC_TEST(process_handle_refuses_foreign_identity) {
    ProcessStartRequest request;
    request.executable = system_program(L"cmd.exe");
    request.arguments = {"/c", "exit", "3"};
    if (!fs::exists(request.executable)) {
        return;
    }
    const ProcessStartResult started = start_process(request);
    STSYNC_CHECK(started.ok());
    if (!started.ok()) {
        return;
    }

    const RunRecordIdentity identity = started.handle->child().identity;
    STSYNC_CHECK(process_identity_live(identity));
    STSYNC_CHECK(wait_for_exit(identity, kShortWaitMs));
    STSYNC_CHECK_EQ(started.handle->exit_code(), 3);

    // The process is gone, so the recorded identity no longer addresses it: the
    // stop request must refuse instead of ending a process that reused the
    // identifier.
    STSYNC_CHECK(!process_identity_live(identity));
    STSYNC_CHECK(!started.handle->is_running());
    STSYNC_CHECK(!started.handle->force_stop());
    STSYNC_CHECK(!started.handle->request_stop(100));
}

STSYNC_TEST(process_handle_capture_reports_output_and_exit_code) {
    ProcessStartRequest request;
    request.executable = system_program(L"cmd.exe");
    request.arguments = {"/c", "echo", "stsync-capture"};
    if (!fs::exists(request.executable)) {
        return;
    }
    const CommandResult result = run_process_capture(request);
    STSYNC_CHECK(result.started);
    STSYNC_CHECK(!result.timed_out);
    STSYNC_CHECK_EQ(result.exit_code, 0);
    STSYNC_CHECK(result.standard_output.find("stsync-capture") != std::string::npos);
    STSYNC_CHECK(result.failure.empty());

    // A program that does not exist is reported in Simplified Chinese.
    ProcessStartRequest missing;
    missing.executable = from_utf8_path("C:\\stsync\\no-such-program.exe");
    const CommandResult failed = run_process_capture(missing);
    STSYNC_CHECK(!failed.started);
    STSYNC_CHECK(!failed.failure.empty());
    STSYNC_CHECK(failed.failure.find("。") != std::string::npos);
}

STSYNC_TEST(service_probe_reports_free_and_used_port) {
    MiniHttpServer server;
    if (!server.start()) {
        STSYNC_FAIL("无法在测试中占用一个本地端口。");
        return;
    }
    const PortProbe used = probe_port(server.port(), 1500);
    STSYNC_CHECK(used.state == PortState::kInUse);
    STSYNC_CHECK(used.detail.find("。") != std::string::npos);

    bool saw_free = false;
    for (int attempt = 0; attempt < 5 && !saw_free; ++attempt) {
        const std::uint16_t free_port = find_free_port();
        if (free_port == 0) {
            break;
        }
        // A refused loopback connect can take about two seconds on a host with
        // a filtering driver, so the probe is given enough time to see it.
        const PortProbe probe = probe_port(free_port, 4000);
        saw_free = probe.state == PortState::kFree;
    }
    STSYNC_CHECK(saw_free);
    // With a short timeout the same free port may only report that the state is
    // unknown; it must never be reported as occupied.
    const std::uint16_t short_port = find_free_port();
    const PortProbe short_probe = probe_port(short_port, 100);
    STSYNC_CHECK(short_probe.state != PortState::kInUse);
    STSYNC_CHECK(short_probe.detail.find("。") != std::string::npos);
    STSYNC_CHECK(probe_port(0).state == PortState::kUnknown);
    STSYNC_CHECK_EQ(local_service_url(8000), std::string("http://127.0.0.1:8000/"));
}

STSYNC_TEST(service_probe_reads_http_status) {
    MiniHttpServer server;
    if (!server.start()) {
        STSYNC_FAIL("无法在测试中启动本地 HTTP 服务。");
        return;
    }
    const ServiceProbe probe = probe_http(local_service_url(server.port()), 3000);
    STSYNC_CHECK(probe.reachable);
    STSYNC_CHECK_EQ(probe.status_code, 200);
    STSYNC_CHECK(probe.detail.find("HTTP 200") != std::string::npos);

    // Nothing listens on a port that was free a moment ago.
    const std::uint16_t free_port = find_free_port();
    const ServiceProbe missing =
        probe_http(local_service_url(free_port), 800);
    STSYNC_CHECK(!missing.reachable);
    STSYNC_CHECK(missing.detail.find("。") != std::string::npos);

    const ServiceProbe invalid = probe_http("not a url", 100);
    STSYNC_CHECK(!invalid.reachable);
    STSYNC_CHECK(invalid.detail.find("。") != std::string::npos);
}

#endif  // _WIN32

// ---------------------------------------------------------------------------
// Task controller.
// ---------------------------------------------------------------------------

namespace {

std::vector<TaskStage> three_stages() {
    std::vector<TaskStage> stages;
    for (const char* identifier : {"one", "two", "three"}) {
        TaskStage stage;
        stage.id = QString::fromLatin1(identifier);
        stage.title = QStringLiteral("测试阶段");
        stages.push_back(stage);
    }
    return stages;
}

bool saw_stage(const std::vector<std::pair<std::string, TaskStageState>>& states,
               const char* identifier, TaskStageState state) {
    return std::any_of(states.begin(), states.end(), [identifier, state](const auto& item) {
        return item.first == identifier && item.second == state;
    });
}

}  // namespace

STSYNC_TEST(task_controller_runs_stages_and_refuses_overlap) {
    TaskController controller;
    const std::vector<TaskStage> stages = three_stages();

    std::vector<std::string> executed;
    std::vector<std::string> started_stages;
    int finished_count = 0;
    TaskController::Outcome last;
    QObject::connect(&controller, &TaskController::finished,
                     [&](const QString&, const TaskController::Outcome& outcome) {
                         last = outcome;
                         ++finished_count;
                     });
    QObject::connect(&controller, &TaskController::stage_changed,
                     [&](const QString&, const QString& stage_id, TaskStageState state,
                         const QString&) {
                         if (state == TaskStageState::kRunning) {
                             started_stages.push_back(stage_id.toStdString());
                         }
                     });

    bool overlap_refused = false;
    const TaskController::Outcome outcome =
        controller.run(QStringLiteral("task-a"), QStringLiteral("扫描"), stages,
                       [&](TaskStage& stage) {
                           executed.push_back(stage.id.toStdString());
                           const TaskController::Outcome nested = controller.run(
                               QStringLiteral("task-b"), QStringLiteral("安装"), stages,
                               [](TaskStage&) { return TaskStepResult{}; });
                           overlap_refused = !nested.ok && !nested.error.isEmpty();
                           TaskStepResult result;
                           result.ok = true;
                           result.detail = QStringLiteral("已完成");
                           return result;
                       });

    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK(!outcome.cancelled);
    STSYNC_CHECK(outcome.error.isEmpty());
    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK(overlap_refused);
    STSYNC_CHECK_EQ(executed.size(), 3u);
    STSYNC_CHECK(!executed.empty() && executed.front() == "one");
    STSYNC_CHECK(executed.size() == 3 && executed.back() == "three");
    STSYNC_CHECK_EQ(started_stages.size(), 3u);
    STSYNC_CHECK(!controller.busy());
    STSYNC_CHECK(controller.active_task_id().isEmpty());
    STSYNC_CHECK(last.ok);

    // A task without an identity is refused and announced once.
    TaskController second;
    const TaskController::Outcome unnamed = second.run(
        QString(), QStringLiteral("空任务"), stages, [](TaskStage&) { return TaskStepResult{}; });
    STSYNC_CHECK(!unnamed.ok);
    STSYNC_CHECK(!unnamed.error.isEmpty());
}

STSYNC_TEST(task_controller_cancels_at_stage_boundary) {
    TaskController controller;
    const std::vector<TaskStage> stages = three_stages();

    std::vector<std::pair<std::string, TaskStageState>> states;
    int executed = 0;
    int finished_count = 0;
    TaskController::Outcome last;
    QObject::connect(&controller, &TaskController::stage_changed,
                     [&](const QString&, const QString& stage_id, TaskStageState state,
                         const QString&) {
                         states.emplace_back(stage_id.toStdString(), state);
                     });
    QObject::connect(&controller, &TaskController::finished,
                     [&](const QString&, const TaskController::Outcome& outcome) {
                         last = outcome;
                         ++finished_count;
                     });

    const TaskController::Outcome outcome =
        controller.run(QStringLiteral("task-cancel"), QStringLiteral("安装"), stages,
                       [&](TaskStage&) {
                           ++executed;
                           STSYNC_CHECK(controller.owns(QStringLiteral("task-cancel")));
                           controller.request_cancel(QStringLiteral("task-cancel"));
                           STSYNC_CHECK(controller.cancel_requested());
                           TaskStepResult result;
                           result.ok = true;
                           return result;
                       });

    STSYNC_CHECK(outcome.cancelled);
    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK_EQ(executed, 1);  // the later stages are never entered
    // The first stage finished, the boundary before the second one cancelled it.
    STSYNC_CHECK(saw_stage(states, "one", TaskStageState::kSucceeded));
    STSYNC_CHECK(saw_stage(states, "two", TaskStageState::kCancelled));
    STSYNC_CHECK(saw_stage(states, "three", TaskStageState::kSkipped));
    STSYNC_CHECK(!controller.busy());
    STSYNC_CHECK(!controller.cancel_requested());
    STSYNC_CHECK(last.cancelled);

    // A step that reports its own cancellation stops the task the same way.
    TaskController second;
    int second_executed = 0;
    const TaskController::Outcome second_outcome =
        second.run(QStringLiteral("task-cancel-2"), QStringLiteral("更新"),
                   three_stages(), [&](TaskStage&) {
                       ++second_executed;
                       TaskStepResult result;
                       result.ok = false;
                       result.cancelled = true;
                       return result;
                   });
    STSYNC_CHECK(second_outcome.cancelled);
    STSYNC_CHECK_EQ(second_executed, 1);

    // A cancel request for another task is ignored.
    TaskController third;
    bool foreign_cancel = false;
    const TaskController::Outcome third_outcome =
        third.run(QStringLiteral("task-owner"), QStringLiteral("扫描"), three_stages(),
                  [&](TaskStage&) {
                      third.request_cancel(QStringLiteral("someone-else"));
                      foreign_cancel = third.cancel_requested();
                      return TaskStepResult{};
                  });
    STSYNC_CHECK(!foreign_cancel);
    STSYNC_CHECK(third_outcome.ok);
}

STSYNC_TEST(task_controller_stops_on_first_failure) {
    TaskController controller;
    const std::vector<TaskStage> stages = three_stages();

    std::vector<std::pair<std::string, TaskStageState>> states;
    std::vector<std::string> executed;
    int finished_count = 0;
    QObject::connect(&controller, &TaskController::stage_changed,
                     [&](const QString&, const QString& stage_id, TaskStageState state,
                         const QString&) {
                         states.emplace_back(stage_id.toStdString(), state);
                     });
    QObject::connect(&controller, &TaskController::finished,
                     [&](const QString&, const TaskController::Outcome&) { ++finished_count; });

    const TaskController::Outcome outcome =
        controller.run(QStringLiteral("task-fail"), QStringLiteral("安装"), stages,
                       [&](TaskStage& stage) {
                           executed.push_back(stage.id.toStdString());
                           TaskStepResult result;
                           if (stage.id == QStringLiteral("two")) {
                               result.ok = false;
                               result.error = QStringLiteral("依赖准备失败。");
                           }
                           return result;
                       });

    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK(!outcome.cancelled);
    STSYNC_CHECK(outcome.error == QStringLiteral("依赖准备失败。"));
    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK_EQ(executed.size(), 2u);
    STSYNC_CHECK(saw_stage(states, "two", TaskStageState::kFailed));
    STSYNC_CHECK(saw_stage(states, "three", TaskStageState::kSkipped));
    STSYNC_CHECK(!controller.busy());

    // A step that lets an exception escape is reported instead of crashing.
    TaskController second;
    const TaskController::Outcome thrown =
        second.run_single(QStringLiteral("task-throw"), QStringLiteral("扫描"),
                          []() -> TaskStepResult { throw std::runtime_error("boom"); });
    STSYNC_CHECK(!thrown.ok);
    STSYNC_CHECK(!thrown.error.isEmpty());

    // A single stage task reports its own result.
    TaskController third;
    int calls = 0;
    const TaskController::Outcome single =
        third.run_single(QStringLiteral("task-single"), QStringLiteral("扫描"), [&calls]() {
            ++calls;
            TaskStepResult result;
            result.ok = true;
            return result;
        });
    STSYNC_CHECK(single.ok);
    STSYNC_CHECK_EQ(calls, 1);
}

// ---------------------------------------------------------------------------
// Tavern runner.
// ---------------------------------------------------------------------------

namespace {

TavernLaunchSpec make_spec(const fs::path& root, const std::string& instance_id,
                           std::uint16_t port) {
    TavernLaunchSpec spec;
    spec.instance_id = instance_id;
    spec.instance_directory = root;
    spec.executable = root / from_utf8_path("no-such-node.exe");
    spec.arguments = {"server.js"};
    spec.port = port;
    spec.entry_relative_path = "server.js";
    return spec;
}

}  // namespace

STSYNC_TEST(tavern_runner_reports_launch_failure_and_stores_intent) {
    test_application();
    const fs::path root = make_temp_directory("tavern_launch");
    const RunStore store(root);
    TavernRunner runner(store);
    const std::uint16_t port = find_free_port();
    runner.set_spec(make_spec(root, "tavern-launch", port));
    STSYNC_CHECK(runner.status().state == InstanceState::kStopped);

    const QString error = runner.start(false);
    STSYNC_CHECK(!error.isEmpty());
    STSYNC_CHECK(error.endsWith(QStringLiteral("。")));

    // The intent survives the failed launch, but no receipt is recorded.
    const StoredRunState stored = store.load("tavern-launch");
    STSYNC_CHECK(stored.intent_present);
    STSYNC_CHECK(stored.intent.wants_running());
    STSYNC_CHECK(!stored.record_present);
    STSYNC_CHECK(runner.status().state == InstanceState::kFaulted);
    STSYNC_CHECK(!runner.status().process_live);
    STSYNC_CHECK(!runner.start_pending());
    STSYNC_CHECK(!runner.stop_pending());

    // Stopping again leaves the stored intent stopped.
    STSYNC_CHECK(runner.stop(true, 100).isEmpty());
    const StoredRunState after = store.load("tavern-launch");
    STSYNC_CHECK(after.intent_present);
    STSYNC_CHECK(!after.intent.wants_running());
}

STSYNC_TEST(tavern_runner_manual_stop_invalidates_automatic_restore) {
    test_application();
    const fs::path root = make_temp_directory("tavern_stop");
    const RunStore store(root);

    RunIntentState intent;
    intent.intent = RunIntent::kRunning;
    intent.intent_version = 4;
    intent.last_generation = 2;
    STSYNC_CHECK(store.save_intent("tavern-stop", intent));

    TavernRunner runner(store);
    runner.set_spec(make_spec(root, "tavern-stop", find_free_port()));

    // A manual stop advances the intent version even when no process is found.
    STSYNC_CHECK(runner.stop(true, 100).isEmpty());
    const StoredRunState stopped = store.load("tavern-stop");
    STSYNC_CHECK_EQ(stopped.intent.intent_version, 5u);
    STSYNC_CHECK(!stopped.intent.wants_running());
    STSYNC_CHECK(runner.status().state == InstanceState::kStopped);

    // An automatic restart decided before the manual stop must not start
    // anything: the stored intent wins over the older decision.
    const QString refused = runner.start(true);
    STSYNC_CHECK(!refused.isEmpty());
    STSYNC_CHECK(refused.endsWith(QStringLiteral("。")));
    const StoredRunState unchanged = store.load("tavern-stop");
    STSYNC_CHECK_EQ(unchanged.intent.intent_version, 5u);
    STSYNC_CHECK(!unchanged.intent.wants_running());
    STSYNC_CHECK(!unchanged.record_present);
}

STSYNC_TEST(tavern_runner_reports_external_port_occupancy) {
    MiniHttpServer server;
    if (!server.start()) {
        STSYNC_FAIL("无法在测试中占用实例端口。");
        return;
    }
    const fs::path root = make_temp_directory("tavern_external");
    const RunStore store(root);
    RunIntentState intent;
    intent.intent = RunIntent::kRunning;
    intent.intent_version = 1;
    STSYNC_CHECK(store.save_intent("tavern-external", intent));

    TavernRunner runner(store);
    runner.set_spec(make_spec(root, "tavern-external", server.port()));

    bool attention = false;
    QObject::connect(&runner, &TavernRunner::attention_required,
                     [&attention](const QString& detail) {
                         attention = !detail.isEmpty();
                     });
    const ReconciledRun reconciled = runner.recover();
    STSYNC_CHECK(reconciled.action == RunReconcileAction::kExternalLive);
    STSYNC_CHECK(attention);
    STSYNC_CHECK(runner.status().state == InstanceState::kFaulted);
    // The foreign process is left alone and no receipt is written.
    const StoredRunState stored = store.load("tavern-external");
    STSYNC_CHECK(!stored.record_present);
}

// ---------------------------------------------------------------------------
// Install controller.
// ---------------------------------------------------------------------------

namespace {

InstallRequest make_install_request(const fs::path& root, const fs::path& instance) {
    InstallRequest request;
    request.source = InstallSource::kExistingDirectory;
    request.instance_id = "install-demo";
    request.instance_directory = instance;
    request.data_space_root = root;
    request.entry_relative_path = "server.js";
    return request;
}

}  // namespace

STSYNC_TEST(install_controller_cancel_before_first_stage) {
    test_application();
    const fs::path root = make_temp_directory("install_cancel");
    const fs::path instance = root / from_utf8_path("tavern");
    std::error_code code;
    fs::create_directories(instance, code);
    STSYNC_CHECK(write_text_file(instance / from_utf8_path("server.js"), "// entry\n"));
    STSYNC_CHECK(write_npm_stub(instance));

    TaskController tasks;
    InstallController controller(&tasks);
    int started_stages = 0;
    QObject::connect(&tasks, &TaskController::stage_changed,
                     [&](const QString&, const QString&, TaskStageState state, const QString&) {
                         if (state == TaskStageState::kRunning) {
                             ++started_stages;
                         }
                     });
    int finished_count = 0;
    InstallOutcome outcome;
    QObject::connect(&controller, &InstallController::finished,
                     [&](const InstallOutcome& result) {
                         outcome = result;
                         ++finished_count;
                     });

    STSYNC_CHECK(controller.start(make_install_request(root, instance)));
    STSYNC_CHECK(controller.running());
    // The cancel arrives before the plan runs on the next event loop turn.
    controller.cancel();
    wait_install_finished(controller);

    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK(outcome.cancelled);
    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK_EQ(started_stages, 0);
    STSYNC_CHECK(!controller.running());
    STSYNC_CHECK(!tasks.busy());

    // A second start is refused while no task runs only after the first ended.
    STSYNC_CHECK(controller.start(make_install_request(root, instance)));
    wait_install_finished(controller);
    STSYNC_CHECK(!controller.running());
}

STSYNC_TEST(install_controller_runs_plan_stages_in_order) {
    test_application();
    const fs::path root = make_temp_directory("install_ok");
    const fs::path instance = root / from_utf8_path("tavern");
    std::error_code code;
    fs::create_directories(instance, code);
    STSYNC_CHECK(write_text_file(instance / from_utf8_path("server.js"), "// entry\n"));
    STSYNC_CHECK(write_npm_stub(instance));
    const InstallRequest request = make_install_request(root, instance);

    TaskController tasks;
    InstallController controller(&tasks);
    std::vector<std::string> executed_stages;
    QObject::connect(&tasks, &TaskController::stage_changed,
                     [&](const QString&, const QString& stage_id, TaskStageState state,
                         const QString&) {
                         if (state == TaskStageState::kRunning) {
                             executed_stages.push_back(stage_id.toStdString());
                         }
                     });
    int finished_count = 0;
    InstallOutcome outcome;
    QObject::connect(&controller, &InstallController::finished,
                     [&](const InstallOutcome& result) {
                         outcome = result;
                         ++finished_count;
                     });

    STSYNC_CHECK(controller.start(request));
    STSYNC_CHECK(controller.running());
    STSYNC_CHECK(controller.request().instance_id == "install-demo");
    // A second install is refused while the first one runs.
    STSYNC_CHECK(!controller.start(request));
    wait_install_finished(controller);

    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK(outcome.ok);
    STSYNC_CHECK(!outcome.cancelled);
    STSYNC_CHECK(!controller.running());
    STSYNC_CHECK_EQ(outcome.instance.instance_id, std::string("install-demo"));
    STSYNC_CHECK_EQ(outcome.instance.entry_relative_path, std::string("server.js"));
    STSYNC_CHECK_EQ(outcome.instance.relative_path, std::string("tavern"));
    STSYNC_CHECK(outcome.instance.active);

    // The executed order is exactly the order of the plan for this request.
    const InstallTools tools = locate_install_tools(request);
    const InstallPlan plan = plan_install(request, tools, false, false);
    std::vector<std::string> expected;
    for (const InstallStep& step : plan.steps) {
        expected.push_back(to_string(step.stage));
    }
    STSYNC_CHECK_EQ(executed_stages.size(), expected.size());
    STSYNC_CHECK(executed_stages == expected);

    // The dependency stage really ran once, through the stub npm.
    STSYNC_CHECK(fs::exists(instance / ".stsync-tools" / "npm-invocation.txt"));
}

STSYNC_TEST(install_controller_reports_failed_stage) {
    test_application();
    const fs::path root = make_temp_directory("install_fail");
    const fs::path instance = root / from_utf8_path("tavern");
    std::error_code code;
    fs::create_directories(instance, code);
    // The entry declared by the request is missing, so validation fails after
    // the earlier stages succeeded.
    STSYNC_CHECK(write_npm_stub(instance));
    const InstallRequest request = make_install_request(root, instance);

    TaskController tasks;
    InstallController controller(&tasks);
    std::vector<std::pair<std::string, TaskStageState>> states;
    QObject::connect(&tasks, &TaskController::stage_changed,
                     [&](const QString&, const QString& stage_id, TaskStageState state,
                         const QString&) {
                         states.emplace_back(stage_id.toStdString(), state);
                     });
    int finished_count = 0;
    InstallOutcome outcome;
    QObject::connect(&controller, &InstallController::finished,
                     [&](const InstallOutcome& result) {
                         outcome = result;
                         ++finished_count;
                     });
    bool detail_reported = false;
    QObject::connect(&controller, &InstallController::stage_detail,
                     [&detail_reported](const QString&, const QString& detail) {
                         detail_reported = detail_reported || !detail.isEmpty();
                     });

    STSYNC_CHECK(controller.start(request));
    wait_install_finished(controller);

    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK(!outcome.cancelled);
    STSYNC_CHECK(outcome.failed_stage == InstallStage::kValidate);
    STSYNC_CHECK(outcome.error.endsWith(QStringLiteral("。")));
    STSYNC_CHECK(outcome.error.contains(QStringLiteral("入口")));
    STSYNC_CHECK(outcome.error.contains(QStringLiteral("重新开始")));
    STSYNC_CHECK(detail_reported);
    STSYNC_CHECK(saw_stage(states, "validate", TaskStageState::kFailed));
    STSYNC_CHECK(saw_stage(states, "record_profile", TaskStageState::kSkipped));
    STSYNC_CHECK(!outcome.instance.active);
    STSYNC_CHECK(!controller.running());
}

#if defined(_WIN32)

STSYNC_TEST(install_command_stage_honours_the_cancel_poll) {
    InstallStep step;
    step.stage = InstallStage::kPrepareDependencies;
    step.kind = InstallStepKind::kCommand;
    step.title = "安装依赖";
    step.executable = system_program(L"cmd.exe");
    step.arguments = {"/c", "ping", "-n", "5", "127.0.0.1"};
    step.timeout_ms = 20000;
    if (!fs::exists(step.executable)) {
        return;
    }

    // The controller hands the command stage a poll of the cancel request; a
    // request that is already set must not start the program at all, and it is
    // reported as a cancellation of that stage rather than as a stage that never
    // ran (which is what a caller distinguishes when it resumes work).
    const CommandResult cancelled = run_install_step(step, []() { return true; });
    STSYNC_CHECK(!cancelled.ok());
    STSYNC_CHECK(cancelled.cancelled);
    STSYNC_CHECK(cancelled.started);
    STSYNC_CHECK_EQ(cancelled.exit_code, 0);
    STSYNC_CHECK(cancelled.failure.find("取消") != std::string::npos);

    // Without a cancel request the same stage runs and reports its result.
    step.arguments = {"/c", "exit", "0"};
    const CommandResult normal = run_install_step(step, []() { return false; });
    STSYNC_CHECK(normal.started);
    STSYNC_CHECK(!normal.timed_out);
    STSYNC_CHECK_EQ(normal.exit_code, 0);
}

#endif  // _WIN32

#if defined(_WIN32)

// One session records a launch; the next session must adopt the very same
// process instead of starting a second one, and a manual stop must survive the
// restart so no automatic restore brings the instance back.
STSYNC_TEST(tavern_runner_adopts_the_recorded_process_after_a_restart) {
    test_application();
    MiniHttpServer server;
    if (!server.start()) {
        STSYNC_FAIL("无法在测试中提供实例服务端口。");
        return;
    }
    const fs::path root = make_temp_directory("tavern_adopt");

    const ProcessStartRequest request = short_process_request();
    if (!fs::exists(request.executable)) {
        return;
    }
    const ProcessStartResult started = start_process(request);
    STSYNC_CHECK(started.ok());
    if (!started.ok()) {
        return;
    }
    const RunRecordIdentity identity = started.handle->child().identity;
    STSYNC_CHECK(identity.present());

    // The receipt of the first session, as the runner would have written it.
    const RunStore store(root);
    RunIntentState intent;
    intent.intent = RunIntent::kRunning;
    intent.intent_version = 6;
    intent.last_generation = 3;
    STSYNC_CHECK(store.save_intent("tavern-adopt", intent));
    RunRecord record;
    record.instance_id = "tavern-adopt";
    record.generation = 3;
    record.process = identity;
    record.intent_version = 6;
    record.entry_relative_path = "server.js";
    record.working_directory = path_to_utf8(root);
    record.data_directory = std::string{};
    record.port = server.port();
    STSYNC_CHECK(store.save_record(record));

    {
        // The first session recognises its own process and adopts it.
        TavernRunner first(store);
        first.set_spec(make_spec(root, "tavern-adopt", server.port()));
        STSYNC_CHECK(first.status().process_live);
        STSYNC_CHECK(first.status().process_managed);
        STSYNC_CHECK(first.status().pid == identity.pid);
        STSYNC_CHECK(!first.start_pending());
    }
    {
        // A restart is a new runner on the same store: same adoption, no new
        // launch, and neither the intent version nor the generation moves.
        TavernRunner second(store);
        second.set_spec(make_spec(root, "tavern-adopt", server.port()));
        STSYNC_CHECK(second.status().state == InstanceState::kRunning);
        const ReconciledRun reconciled = second.recover();
        STSYNC_CHECK(reconciled.action == RunReconcileAction::kAdoptLive);
        STSYNC_CHECK(reconciled.process_is_managed);
        STSYNC_CHECK(reconciled.record_matches_intent);
        STSYNC_CHECK(!reconciled.record_is_stale);
        STSYNC_CHECK(second.status().process_live);
        STSYNC_CHECK(process_identity_live(identity));

        const StoredRunState stored = store.load("tavern-adopt");
        STSYNC_CHECK(stored.intent_present);
        STSYNC_CHECK(stored.record_present);
        STSYNC_CHECK_EQ(stored.intent.intent_version, 6u);
        STSYNC_CHECK(second.status().intent_version == 6u);
        if (stored.record.has_value()) {
            STSYNC_CHECK_EQ(stored.record->generation, 3u);
            STSYNC_CHECK_EQ(stored.record->process.pid, identity.pid);
            STSYNC_CHECK_EQ(stored.record->process.creation_time_ticks,
                            identity.creation_time_ticks);
        }
    }
    {
        // A manual stop in the second session ends the adopted process tree.
        TavernRunner third(store);
        third.set_spec(make_spec(root, "tavern-adopt", server.port()));
        STSYNC_CHECK(third.stop(true, 8000).isEmpty());
        STSYNC_CHECK(!process_identity_live(identity));
        STSYNC_CHECK(!started.handle->is_running());
        const StoredRunState stopped = store.load("tavern-adopt");
        STSYNC_CHECK(stopped.intent_present);
        STSYNC_CHECK(!stopped.intent.wants_running());
        STSYNC_CHECK_EQ(stopped.intent.intent_version, 7u);
    }
    {
        // The next session keeps the instance stopped: the automatic restore of
        // an older task finds an intent that says "stopped" and does nothing.
        TavernRunner fourth(store);
        fourth.set_spec(make_spec(root, "tavern-adopt", server.port()));
        const ReconciledRun after_stop = fourth.recover();
        STSYNC_CHECK(after_stop.action != RunReconcileAction::kAdoptLive);
        STSYNC_CHECK(after_stop.action != RunReconcileAction::kStartFresh);
        STSYNC_CHECK(!fourth.status().process_live);
        const QString refused = fourth.start(true);
        STSYNC_CHECK(!refused.isEmpty());
        STSYNC_CHECK(refused.endsWith(QStringLiteral("。")));
        STSYNC_CHECK(fourth.status().state == InstanceState::kStopped);
        const StoredRunState unchanged = store.load("tavern-adopt");
        STSYNC_CHECK_EQ(unchanged.intent.intent_version, 7u);
        STSYNC_CHECK(!unchanged.intent.wants_running());
    }
    started.handle->force_stop();
}

// The identifier is not the identity: a receipt whose creation time belongs to
// another process must never authorize ending the live process that reused the
// identifier.
STSYNC_TEST(tavern_runner_refuses_a_reused_identifier) {
    test_application();
    MiniHttpServer server;
    if (!server.start()) {
        STSYNC_FAIL("无法在测试中提供实例服务端口。");
        return;
    }
    const fs::path root = make_temp_directory("tavern_reuse");

    const ProcessStartRequest request = short_process_request();
    if (!fs::exists(request.executable)) {
        return;
    }
    const ProcessStartResult started = start_process(request);
    STSYNC_CHECK(started.ok());
    if (!started.ok()) {
        return;
    }
    const RunRecordIdentity live = started.handle->child().identity;

    const RunStore store(root);
    RunIntentState intent;
    intent.intent = RunIntent::kRunning;
    intent.intent_version = 2;
    STSYNC_CHECK(store.save_intent("tavern-reuse", intent));
    RunRecord record;
    record.instance_id = "tavern-reuse";
    record.generation = 5;
    record.process = live;
    // Same identifier, different creation time: a different process.
    record.process.creation_time_ticks = live.creation_time_ticks + 1;
    record.intent_version = 2;
    record.port = server.port();
    STSYNC_CHECK(store.save_record(record));

    TavernRunner runner(store);
    runner.set_spec(make_spec(root, "tavern-reuse", server.port()));
    STSYNC_CHECK(!runner.status().process_live);
    STSYNC_CHECK(!runner.status().process_managed);

    bool attention = false;
    QObject::connect(&runner, &TavernRunner::attention_required,
                     [&attention](const QString& detail) { attention = !detail.isEmpty(); });
    const ReconciledRun reconciled = runner.recover();
    STSYNC_CHECK(reconciled.action == RunReconcileAction::kExternalLive);
    STSYNC_CHECK(!reconciled.process_is_managed);
    STSYNC_CHECK(attention);

    // Stopping may not end the process behind the reused identifier.
    STSYNC_CHECK(runner.stop(true, 300).isEmpty());
    STSYNC_CHECK(process_identity_live(live));
    STSYNC_CHECK(started.handle->is_running());

    const StoredRunState stored = store.load("tavern-reuse");
    STSYNC_CHECK(stored.intent_present);
    STSYNC_CHECK(!stored.intent.wants_running());
    STSYNC_CHECK(!stored.record_present);

    started.handle->force_stop();
}

#endif  // _WIN32

STSYNC_TEST(launcher_install_acquires_both_repositories_and_validates_the_result) {
    test_application();
    const fs::path root = make_temp_directory("launcher-install");
    const fs::path source = root / "source";
    const fs::path launcher_source = root / "launcher-source";
    STSYNC_CHECK(write_text_file(source / "server.js", "// fixture\n"));
    STSYNC_CHECK(write_text_file(source / "package.json",
        "{\"name\":\"sillytavern\",\"version\":\"1.0.0\",\"private\":true}"));
    STSYNC_CHECK(write_text_file(launcher_source / "Launcher.bat", "@exit /b 0\n"));
    STSYNC_CHECK(write_text_file(launcher_source / "launcher.sh", "#!/bin/sh\nexit 0\n"));
    ToolQuery query;
    query.kind = ToolKind::kGit;
    const ToolInfo git = locate_tool(query);
    STSYNC_CHECK(git.ok());
    const auto run_git = [&](const fs::path& dir, const std::vector<std::string>& args) {
        Command command;
        command.executable = git.executable;
        command.working_directory = dir;
        command.arguments = args;
        command.environment = {{"GIT_CONFIG_NOSYSTEM", "1"},
                               {"GIT_CONFIG_GLOBAL", path_to_utf8(root / "gitconfig")}};
        return run_command_capture(command).ok();
    };
    for (const auto& dir : {source, launcher_source}) {
        STSYNC_CHECK(run_git(dir, {"init", "-q", "-b", "release"}));
        STSYNC_CHECK(run_git(dir, {"add", "."}));
        STSYNC_CHECK(run_git(dir, {"-c", "user.name=ST-Sync", "-c",
             "user.email=stsync@example.invalid", "commit", "-q", "-m", "安装样本"}));
    }
    InstallRequest request;
    request.source = InstallSource::kLauncherInstall;
    request.install_launcher = true;
    request.instance_id = "launcher-fixture";
    request.data_space_root = root / "destination";
    request.launcher_directory = request.data_space_root / "Launcher";
    request.instance_directory = request.launcher_directory / "SillyTavern";
    request.repository_url = path_to_utf8(source);
    request.launcher_repository_url = path_to_utf8(launcher_source);
    request.entry_relative_path = "server.js";
    TaskController tasks;
    InstallController controller(&tasks);
    InstallOutcome outcome;
    bool finished = false;
    QObject::connect(&controller, &InstallController::finished, [&](const InstallOutcome& result) {
        outcome = result;
        finished = true;
    });
    STSYNC_CHECK(controller.start(request));
    wait_install_finished(controller);
    STSYNC_CHECK(finished && outcome.ok);
    STSYNC_CHECK(!outcome.commit.empty());
    STSYNC_CHECK(outcome.instance.sync_method == SyncMethod::kGitSource);
    STSYNC_CHECK_EQ(outcome.instance.launcher_relative_path, std::string("Launcher"));
    STSYNC_CHECK(fs::exists(request.launcher_directory / "Launcher.bat"));
    STSYNC_CHECK(fs::exists(request.instance_directory / "server.js"));
}

STSYNC_TEST(command_capture_does_not_wait_for_a_descendant_to_close_the_pipe) {
#if defined(_WIN32)
    const fs::path root = make_temp_directory("capture-descendant");
    const auto script = root / "descendant.cmd";
    STSYNC_CHECK(write_text_file(script,
        "@echo off\r\nstart /b \"\" ping.exe -n 8 127.0.0.1\r\nexit /b 0\r\n"));
    Command command;
    command.executable = system_program(L"cmd.exe");
    command.arguments = {"/d", "/c", path_to_utf8(script)};
    command.working_directory = root;
    command.timeout_ms = 1500;
    const auto started = std::chrono::steady_clock::now();
    const auto result = run_command_capture(command);
    const auto elapsed = std::chrono::steady_clock::now() - started;
    STSYNC_CHECK(result.ok());
    STSYNC_CHECK(elapsed < std::chrono::seconds(3));
#endif
}

STSYNC_TEST(install_controller_reports_required_blocker) {
    test_application();
    const fs::path root = make_temp_directory("install_blocker");
    const fs::path instance = root / from_utf8_path("tavern");
    std::error_code code;
    fs::create_directories(instance, code);
    InstallRequest request = make_install_request(root, instance);
    request.instance_id.clear();  // a required blocker: no instance identity

    TaskController tasks;
    InstallController controller(&tasks);
    int started_stages = 0;
    QObject::connect(&tasks, &TaskController::stage_changed,
                     [&](const QString&, const QString&, TaskStageState state, const QString&) {
                         if (state == TaskStageState::kRunning) {
                             ++started_stages;
                         }
                     });
    int finished_count = 0;
    InstallOutcome outcome;
    QObject::connect(&controller, &InstallController::finished,
                     [&](const InstallOutcome& result) {
                         outcome = result;
                         ++finished_count;
                     });

    STSYNC_CHECK(controller.start(request));
    wait_install_finished(controller);

    STSYNC_CHECK_EQ(finished_count, 1);
    STSYNC_CHECK(!outcome.ok);
    STSYNC_CHECK(!outcome.cancelled);
    STSYNC_CHECK_EQ(started_stages, 0);
    STSYNC_CHECK(outcome.failed_stage == InstallStage::kRecordProfile);
    STSYNC_CHECK(outcome.error.endsWith(QStringLiteral("。")));
    STSYNC_CHECK(!controller.running());
}

STSYNC_TEST(native_receive_preserves_content_and_recovers_from_bytes) {
    using namespace stsync::desktop;
    QTemporaryDir root;
    QString error;
    const QByteArray content("native staging data");
    ManifestEntry entry;
    entry.path = "cards/test.png"; entry.size_bytes = static_cast<std::uint64_t>(content.size());
    entry.digest = stsync::core::sha256_hex(content.constData(), static_cast<std::size_t>(content.size()));
    NativeReceive first;
    STSYNC_CHECK(first.begin(root.path(), "peer", "mapping", "grant", entry, &error));
    STSYNC_CHECK(first.append(content, &error)); STSYNC_CHECK(first.finish(&error));
    const auto original = first.path();
    NativeReceive recovered;
    STSYNC_CHECK(recovered.begin(root.path(), "peer", "mapping", "grant", entry, &error));
    STSYNC_CHECK(recovered.complete()); STSYNC_CHECK(recovered.path() == original);
    {
        QFile receipt(QFileInfo(original).absolutePath() + "/task.json");
        STSYNC_CHECK(receipt.open(QIODevice::WriteOnly)); receipt.write("damaged receipt");
    }
    NativeReceive lostAck;
    STSYNC_CHECK(lostAck.begin(root.path(), "peer", "mapping", "grant", entry, &error));
    STSYNC_CHECK(lostAck.complete());
    NativeReceive denied;
    auto invalid = entry; invalid.path = "../escape";
    STSYNC_CHECK(!denied.begin(root.path(), "peer", "mapping", "grant", invalid, &error));
    NativeReceive otherPeer;
    STSYNC_CHECK(otherPeer.begin(root.path(), "other-peer", "mapping", "grant", entry, &error));
    STSYNC_CHECK(!otherPeer.complete()); STSYNC_CHECK(otherPeer.path() != original);
    NativeReceive changedGrant;
    STSYNC_CHECK(changedGrant.begin(root.path(), "peer", "mapping", "new-grant", entry, &error));
    STSYNC_CHECK(!changedGrant.complete()); STSYNC_CHECK(changedGrant.path() != original);
    {
        NativeReceive interrupted;
        STSYNC_CHECK(interrupted.begin(root.path(), "peer", "mapping", "interrupted", entry, &error));
        STSYNC_CHECK(interrupted.append(content.left(4), &error));
    }
    NativeReceive retry;
    STSYNC_CHECK(retry.begin(root.path(), "peer", "mapping", "interrupted", entry, &error));
    STSYNC_CHECK(!retry.complete()); STSYNC_CHECK(retry.bytes() == 0);
    STSYNC_CHECK(retry.append(QByteArray(content.size(), '!'), &error));
    STSYNC_CHECK(!retry.finish(&error));
    QFile verified(original); STSYNC_CHECK(verified.open(QIODevice::ReadOnly));
    STSYNC_CHECK(verified.readAll() == content);
}

namespace {

QString path_text(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return QString::fromUtf8(reinterpret_cast<const char*>(utf8.c_str()),
                             static_cast<int>(utf8.size()));
}

// Qt strings carry the Unicode path directly; building a std::filesystem::path
// from a UTF-8 literal would go through the host code page and throw on a
// non-UTF-8 locale (the repository lives under a Chinese directory name).
bool write_qt(const QString& path, const QByteArray& content) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) == content.size();
}

NativeTaskRecord task_record(const QString& id, const QString& peer, const QString& direction,
                             const QString& state, quint64 updated) {
    NativeTaskRecord record;
    record.task_id = id;
    record.peer = peer;
    record.direction = direction;
    record.mapping_id = QStringLiteral("mapping");
    record.root_id = QStringLiteral("root");
    record.path = QStringLiteral("样本/") + id + QStringLiteral(".txt");
    record.digest = QStringLiteral("sha256:") + QString(64, QLatin1Char('a'));
    record.state = state;
    record.size_bytes = 12;
    record.transferred_bytes = state == QStringLiteral("verified") ? 12 : 0;
    record.generation = 0;
    record.updated_utc = updated;
    return record;
}

}  // namespace

// §14.2: a share record is bound to one paired device. Re-granting the same
// directory keeps mapping and root identity; a different directory rotates the
// root identity while the mapping identity stays; revocation is immediate and
// survives a reload.
STSYNC_TEST(native_share_store_binds_a_device_and_rotates_the_root_identity) {
    test_application();
    const fs::path root = make_temp_directory("native-share-store");
    const fs::path first = root / "first";
    const fs::path second = root / "second";
    STSYNC_CHECK(QDir().mkpath(path_text(first)));
    STSYNC_CHECK(QDir().mkpath(path_text(second)));
    NativeShareStore store(path_text(root / "store"));
    QString error;
    STSYNC_CHECK(store.load(&error));
    STSYNC_CHECK(!store.any_active());
    NativeShareMapping mapping;
    STSYNC_CHECK(store.grant("peer-a", path_text(first), &mapping, &error));
    STSYNC_CHECK(mapping.active);
    STSYNC_CHECK_EQ(mapping.mapping_id.size(), 36);
    STSYNC_CHECK_EQ(mapping.root_id.size(), 36);
    const QString mapping_id = mapping.mapping_id;
    const QString root_id = mapping.root_id;
    STSYNC_CHECK(store.any_active());
    NativeShareMapping other;
    STSYNC_CHECK(store.grant("peer-b", path_text(first), &other, &error));
    STSYNC_CHECK(other.mapping_id != mapping_id);
    STSYNC_CHECK(store.mapping("peer-a", &mapping) && mapping.root_id == root_id);
    STSYNC_CHECK(store.mapping("peer-b", &other));
    STSYNC_CHECK(store.grant("peer-a", path_text(first), &mapping, &error));
    STSYNC_CHECK(mapping.mapping_id == mapping_id && mapping.root_id == root_id);
    STSYNC_CHECK(store.grant("peer-a", path_text(second), &mapping, &error));
    STSYNC_CHECK(mapping.mapping_id == mapping_id && mapping.root_id != root_id);
    STSYNC_CHECK(!store.grant("peer-c", path_text(root / "missing"), &mapping, &error));
    NativeShareStore restored(path_text(root / "store"));
    NativeShareMapping reloaded;
    STSYNC_CHECK(restored.load(&error) && restored.mapping("peer-a", &reloaded));
    STSYNC_CHECK(reloaded.root_id == mapping.root_id &&
                 reloaded.root_path == QFileInfo(path_text(second)).canonicalFilePath());
    STSYNC_CHECK(restored.revoke("peer-a", &error));
    STSYNC_CHECK(!restored.mapping("peer-a", &mapping));
    NativeShareStore after(path_text(root / "store"));
    STSYNC_CHECK(after.load(&error));
    STSYNC_CHECK(!after.mapping("peer-a", &mapping) && after.mapping("peer-b", &other));
}

// §14.2/§14.3: the shared scan reuses the engine walk and the default exclusion
// rules; reads are bounded to the authorized root.
STSYNC_TEST(native_share_source_scans_exclusions_and_bounds_reads) {
    test_application();
    const fs::path root = make_temp_directory("native-share-source");
    const fs::path share = root / "share";
    const QString share_text = path_text(share);
    const QByteArray body = QStringLiteral("角色卡内容").toUtf8();
    STSYNC_CHECK(write_qt(share_text + QStringLiteral("/角色卡/爱丽丝.txt"), body));
    STSYNC_CHECK(write_qt(share_text + QStringLiteral("/空文件.txt"), QByteArray{}));
    QByteArray big(200000, 'x');
    STSYNC_CHECK(write_qt(share_text + QStringLiteral("/大.bin"), big));
    STSYNC_CHECK(write_qt(share_text + QStringLiteral("/.git/config"), QByteArray("ignored")));
    STSYNC_CHECK(write_qt(share_text + QStringLiteral("/node_modules/x.txt"), QByteArray("ignored")));
    NativeShareMapping mapping;
    mapping.peer = QStringLiteral("peer");
    mapping.mapping_id = QStringLiteral("mapping-1");
    mapping.root_id = QStringLiteral("root-1");
    mapping.root_path = path_text(share);
    mapping.active = true;
    Manifest manifest;
    QString error;
    STSYNC_CHECK(NativeShareSource::scan(mapping, &manifest, &error));
    STSYNC_CHECK_EQ(manifest.entries.size(), static_cast<std::size_t>(3));
    STSYNC_CHECK(manifest.find("角色卡/爱丽丝.txt") != nullptr);
    STSYNC_CHECK(manifest.find(".git/config") == nullptr);
    STSYNC_CHECK(manifest.find("node_modules/x.txt") == nullptr);
    const auto* entry = manifest.find("角色卡/爱丽丝.txt");
    STSYNC_CHECK(entry != nullptr && entry->digest ==
        stsync::core::ContentDigest::from_bytes(
            std::string_view(body.constData(), static_cast<std::size_t>(body.size()))).hex);
    const auto* big_entry = manifest.find("大.bin");
    STSYNC_CHECK(big_entry != nullptr && big_entry->size_bytes == 200000);
    QFile file;
    STSYNC_CHECK(NativeShareSource::open(mapping, QStringLiteral("大.bin"), *big_entry, &file, &error));
    QByteArray data;
    STSYNC_CHECK(NativeShareSource::read(&file, 0, 65536, &data, &error) && data.size() == 65536);
    STSYNC_CHECK(NativeShareSource::read(&file, 196608, 65536, &data, &error) && data.size() == 3392);
    STSYNC_CHECK(!NativeShareSource::read(&file, 200000, 65536, &data, &error));
    STSYNC_CHECK(!NativeShareSource::read(&file, 0, 2 * 1024 * 1024, &data, &error));
    file.close();
    QFile escaped;
    ManifestEntry escaped_entry = *big_entry;
    escaped_entry.path = "../escape";
    STSYNC_CHECK(!NativeShareSource::open(mapping, QStringLiteral("../escape"), escaped_entry,
                                          &escaped, &error));
    QFile changed;
    ManifestEntry changed_entry = *big_entry;
    changed_entry.size_bytes = 199999;
    STSYNC_CHECK(!NativeShareSource::open(mapping, QStringLiteral("大.bin"), changed_entry,
                                          &changed, &error));
    mapping.active = false;
    STSYNC_CHECK(!NativeShareSource::scan(mapping, &manifest, &error));
}

// §14.5/§14.7: receipts are atomic, replace by task identity, prune the oldest
// terminal records and are queried read-only by peer, direction and task id.
STSYNC_TEST(native_task_store_is_bounded_and_queried_read_only) {
    test_application();
    const fs::path root = make_temp_directory("native-task-store");
    NativeTaskStore store(path_text(root), 3);
    QString error;
    STSYNC_CHECK(store.load(&error));
    STSYNC_CHECK(store.usable());
    STSYNC_CHECK(store.upsert(task_record("t1", "peer", "serve", "verified", 100), &error));
    STSYNC_CHECK(store.upsert(task_record("t2", "peer", "serve", "verified", 200), &error));
    STSYNC_CHECK(store.upsert(task_record("t3", "peer", "serve", "verified", 300), &error));
    STSYNC_CHECK(store.upsert(task_record("t4", "peer", "serve", "verified", 400), &error));
    STSYNC_CHECK(store.upsert(task_record("t5", "peer", "receive", "pending", 50), &error));
    // The bound drops the oldest terminal record; the pending one is kept.
    STSYNC_CHECK_EQ(store.size(), 3);
    const auto peer_records = store.query("peer", {}, {}, 10);
    STSYNC_CHECK_EQ(peer_records.size(), 3);
    STSYNC_CHECK(peer_records[0].task_id == "t4" && peer_records[1].task_id == "t3" &&
                 peer_records[2].task_id == "t5");
    const auto serve = store.query("peer", {}, QStringLiteral("serve"), 10);
    STSYNC_CHECK_EQ(serve.size(), 2);
    STSYNC_CHECK(serve[0].task_id == "t4" && serve[1].task_id == "t3");
    const auto receive = store.query("peer", {}, QStringLiteral("receive"), 10);
    STSYNC_CHECK_EQ(receive.size(), 1);
    STSYNC_CHECK(receive[0].task_id == "t5" && receive[0].state == QStringLiteral("pending"));
    const auto one = store.query("peer", {QStringLiteral("t3")}, {}, 10);
    STSYNC_CHECK_EQ(one.size(), 1);
    STSYNC_CHECK(store.query("missing", {}, {}, 10).isEmpty());
    STSYNC_CHECK(store.query("peer", {}, {}, 1).size() == 1);
    NativeTaskStore other_store(path_text(root / "other"));
    STSYNC_CHECK(other_store.load(&error) &&
                 other_store.upsert(task_record("t7", "other", "serve", "verified", 900), &error));
    STSYNC_CHECK(other_store.query("peer", {}, {}, 10).isEmpty());
    // Same task identity replaces the receipt instead of adding a duplicate.
    STSYNC_CHECK(store.upsert(task_record("t4", "peer", "serve", "failed", 500), &error));
    NativeTaskRecord found;
    STSYNC_CHECK(store.find("t4", &found) && found.state == QStringLiteral("failed"));
    STSYNC_CHECK_EQ(store.size(), 3);
    NativeTaskStore restored(path_text(root), 3);
    STSYNC_CHECK(restored.load(&error) && restored.size() == 3);
    NativeTaskRecord invalid = task_record("bad", "peer", "sideways", "verified", 1);
    STSYNC_CHECK(!store.upsert(invalid, &error));
}


#ifdef Q_OS_WIN
STSYNC_TEST(component_preparation_without_consent_never_downloads) {
    stsync::desktop::InstallRequest request;
    stsync::desktop::InstallTools tools;
    int reports = 0;
    const auto error = stsync::desktop::prepare_missing_components(request, &tools,
        [] { return false; }, [&](const QString&) { ++reports; });
    STSYNC_CHECK(error.isEmpty());
    STSYNC_CHECK_EQ(reports, 0);
    STSYNC_CHECK(!tools.git.ok());
}

STSYNC_TEST(component_preparation_preserves_complete_existing_tools) {
    stsync::desktop::InstallRequest request;
    request.prepare_missing_tools = true;
    stsync::desktop::InstallTools tools;
    tools.git.executable = stsync::desktop::path_from_utf8("C:/existing/git.exe");
    tools.node.executable = stsync::desktop::path_from_utf8("C:/existing/node.exe");
    tools.npm.executable = stsync::desktop::path_from_utf8("C:/existing/npm.cmd");
    const auto before = tools;
    int reports = 0;
    const auto error = stsync::desktop::prepare_missing_components(request, &tools,
        [] { return false; }, [&](const QString&) { ++reports; });
    STSYNC_CHECK(error.isEmpty());
    STSYNC_CHECK_EQ(reports, 0);
    STSYNC_CHECK(tools.git.executable == before.git.executable);
    STSYNC_CHECK(tools.node.executable == before.node.executable);
    STSYNC_CHECK(tools.npm.executable == before.npm.executable);
}
#endif


STSYNC_TEST(tavern_async_requests_are_serial_and_keep_the_event_loop_live) {
    test_application();
    const fs::path root = make_temp_directory("tavern_async_serial");
    TavernRunner runner{RunStore(root)};
    runner.set_spec(make_spec(root, "async-serial", find_free_port()), true);
    std::vector<QString> operations;
    bool owner_thread_only = true;
    QObject::connect(&runner, &TavernRunner::operation_finished, &runner,
                     [&](const QString& operation, const QString&) {
        owner_thread_only = owner_thread_only && QThread::currentThread() == runner.thread();
        operations.push_back(operation);
    });
    int ticks = 0;
    QTimer heartbeat;
    QObject::connect(&heartbeat, &QTimer::timeout, [&] { ++ticks; });
    heartbeat.start(0);
    QElapsedTimer elapsed;
    elapsed.start();
    STSYNC_CHECK(runner.request_start(false));
    STSYNC_CHECK(elapsed.elapsed() < 500);
    STSYNC_CHECK(runner.busy());
    STSYNC_CHECK(!runner.request_start(false));
    STSYNC_CHECK(!runner.request_recover());
    runner.request_refresh(); // Polling must not append stale work.
    STSYNC_CHECK(runner.request_stop(true, 100));
    STSYNC_CHECK(runner.stop_pending());
    while ((runner.busy() || operations.size() < 2) && elapsed.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    STSYNC_CHECK(!runner.busy());
    STSYNC_CHECK(owner_thread_only);
    STSYNC_CHECK(ticks > 0);
    STSYNC_CHECK_EQ(operations.size(), std::size_t(2));
    if (operations.size() == 2) {
        STSYNC_CHECK(operations[0] == QStringLiteral("start"));
        STSYNC_CHECK(operations[1] == QStringLiteral("stop"));
    }
    STSYNC_CHECK(!runner.intent().wants_running());
    STSYNC_CHECK(!runner.start_pending());
    STSYNC_CHECK(!runner.stop_pending());
    STSYNC_CHECK(!runner.status().process_live);
}

STSYNC_TEST(tavern_async_refresh_coalesces_and_receiver_can_be_destroyed) {
    test_application();
    const fs::path root = make_temp_directory("tavern_async_lifetime");
    int finished = 0;
    {
        TavernRunner runner{RunStore(root)};
        QObject::connect(&runner, &TavernRunner::operation_finished, &runner,
                         [&](const QString&, const QString&) { ++finished; });
        runner.request_refresh();
        runner.request_refresh();
        STSYNC_CHECK(runner.busy());
        // The final lifetime fence joins before QObject removes queued callbacks.
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    STSYNC_CHECK_EQ(finished, 0);
}


STSYNC_TEST(tavern_maintenance_gate_blocks_start_and_configuration_changes) {
    test_application();
    const fs::path root = make_temp_directory("tavern_maintenance_gate");
    TavernRunner runner{RunStore(root)};
    const auto original = make_spec(root, "maintenance-original", 8000);
    runner.set_spec(original, true);
    runner.set_maintenance(true);
    STSYNC_CHECK(!runner.request_start(false));
    STSYNC_CHECK(!runner.request_recover());
    STSYNC_CHECK(!runner.start(false).isEmpty());
    runner.set_spec(make_spec(root, "maintenance-other", 8001), true);
    STSYNC_CHECK(runner.spec()->instance_id == original.instance_id);
    STSYNC_CHECK(!runner.set_service_port(8001).isEmpty());
    STSYNC_CHECK_EQ(runner.spec()->port, original.port);
    STSYNC_CHECK(runner.stop(false, 0).isEmpty());
    runner.set_maintenance(false);
    STSYNC_CHECK(runner.request_recover());
    QElapsedTimer elapsed;
    elapsed.start();
    while (runner.busy() && elapsed.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    STSYNC_CHECK(!runner.busy());
}

// Independent bootstrap never loads the complete index into a daily manifest.
STSYNC_TEST(native_bootstrap_paged_index_exceeds_daily_limit_and_survives_restart) {
    test_application();
    const fs::path root = make_temp_directory("native-bootstrap-index");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "source")));
    for (int i = 5000; i >= 0; --i) {
        QFile file(path_text(root / "source") + QString("/item-%1.txt").arg(i, 5, 10, QLatin1Char('0')));
        STSYNC_CHECK(file.open(QIODevice::WriteOnly)); STSYNC_CHECK(file.write("x") == 1);
    }
    QFile server(path_text(root / "source/server.js")); STSYNC_CHECK(server.open(QIODevice::WriteOnly)); server.close();
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer-one", path_text(root / "source"), &mapping, &error));
    QJsonObject prepare{{"job_id", "bootstrap-job"}, {"source_relative", ""},
        {"categories", QJsonArray{"source", "other"}}, {"max_bytes", "10000"}, {"max_file_bytes", "10000"}};
    QString snapshot;
    {
        NativeBootstrapSource source(path_text(root / "index"));
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error)); snapshot = source.snapshot();
        QElapsedTimer timeout; timeout.start();
        while (source.busy() && timeout.elapsed() < 60000) QThread::msleep(10);
        STSYNC_CHECK(!source.busy());
        QJsonObject page; quint64 count = 0; stsync::core::Sha256 hash; std::string previous;
        do {
            STSYNC_CHECK(source.page(mapping, snapshot, count, &page, &error));
            for (const auto& value : page["entries"].toArray()) {
                const auto item = value.toObject();
                STSYNC_CHECK_EQ(item["entry_id"].toString().toULongLong(), count++);
                const auto path = item["path"].toString().toStdString(); STSYNC_CHECK(previous.empty() || previous < path); previous = path;
                const auto bytes = QJsonDocument(item).toJson(QJsonDocument::Compact);
                const auto parsed = protocol::parse_json(bytes.toStdString()); STSYNC_CHECK(parsed.has_value());
                hash.update(protocol::write_canonical(*parsed) + "\n");
            }
        } while (page["more"].toBool());
        STSYNC_CHECK_EQ(count, static_cast<quint64>(5002));
        STSYNC_CHECK_EQ(page["index_digest"].toString().toStdString(), "sha256:" + stsync::core::to_lower_hex(hash.finish()));
        // Cancelling a transfer must not invalidate an already complete index.
        source.cancel();
        STSYNC_CHECK(source.page(mapping, snapshot, 0, &page, &error));
        NativeShareMapping stranger = mapping; stranger.peer = "different-peer";
        STSYNC_CHECK(!source.page(stranger, snapshot, 0, &page, &error));
        stranger = mapping; stranger.authorized_ns += 1;
        STSYNC_CHECK(!source.page(stranger, snapshot, 0, &page, &error));
        STSYNC_CHECK(!source.page(mapping, "../escape", 0, &page, &error));
        STSYNC_CHECK(!source.page(mapping, snapshot, 1, &page, &error));
    }
    NativeBootstrapSource restored(path_text(root / "index")); QJsonObject page;
    STSYNC_CHECK(restored.page(mapping, snapshot, 0, &page, &error));
    ManifestEntry entry; STSYNC_CHECK(restored.entry(mapping, snapshot, 0, &entry, &error));
    STSYNC_CHECK(NativeBootstrapSource::unchanged(mapping, entry));
    QFile changed(QDir(mapping.root_path).filePath(QString::fromStdString(entry.path)));
    STSYNC_CHECK(changed.open(QIODevice::WriteOnly | QIODevice::Append)); STSYNC_CHECK(changed.write("changed") == 7); changed.close();
    STSYNC_CHECK(!NativeBootstrapSource::unchanged(mapping, entry));
    QFile frozen;
    STSYNC_CHECK(restored.open_snapshot(mapping, snapshot, 0, &frozen, &error));
    STSYNC_CHECK_EQ(frozen.readAll().toStdString(), std::string("x"));
    QJsonObject summary;
    STSYNC_CHECK(restored.summary(mapping, snapshot, &summary, &error));
    STSYNC_CHECK_EQ(summary["source_snapshot_bytes"].toString().toStdString(), std::string("5001"));
    STSYNC_CHECK_EQ(summary["plugin_activation"].toString().toStdString(), std::string("never"));
}

STSYNC_TEST(native_bootstrap_nested_utf8_paths_round_trip_as_generic_index_paths) {
    test_application(); const auto root = make_temp_directory("bootstrap-nested-utf8-paths");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "server"));
    STSYNC_CHECK(write_text_file(root / from_utf8_path("source/data/角色/profile.json"), "profile"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""},
        {"categories", QJsonArray{"source", "user_data"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    NativeBootstrapSource source(path_text(root / "index"));
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 15000) QThread::msleep(5);
    STSYNC_CHECK(!source.busy());
    if (source.busy()) { source.cancel(); return; }
    QJsonObject page; STSYNC_CHECK(source.page(mapping, source.snapshot(), 0, &page, &error));
    STSYNC_CHECK(page["state"] == "private_copy" && page["publishable"] == false);
    const auto entries = page["entries"].toArray();
    STSYNC_CHECK_EQ(entries.size(), qsizetype{2});
    if (entries.size() != 2) return;
    STSYNC_CHECK(entries[0].toObject()["path"] == QStringLiteral("data/角色/profile.json"));
    STSYNC_CHECK(entries[0].toObject()["category"] == "user_data");
    ManifestEntry entry; STSYNC_CHECK(source.entry(mapping, source.snapshot(), 0, &entry, &error));
    STSYNC_CHECK(NativeBootstrapSource::unchanged(mapping, entry));
    NativeBootstrapSource restored(path_text(root / "index"));
    QFile copied; STSYNC_CHECK(restored.open_snapshot(mapping, source.snapshot(), 0, &copied, &error));
    STSYNC_CHECK_EQ(copied.readAll().toStdString(), std::string("profile"));
}

#ifdef _WIN32
STSYNC_TEST(helper_capture_permission_preflight_matches_enabled_native_groups) {
    HANDLE token{};STSYNC_CHECK(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token));if(!token)return;
    DWORD size=0;GetTokenInformation(token,TokenGroups,nullptr,0,&size);
    std::vector<unsigned char> bytes(size);STSYNC_CHECK(GetTokenInformation(token,TokenGroups,bytes.data(),size,&size));
    TOKEN_ELEVATION before{},after{};DWORD received=0;
    STSYNC_CHECK(GetTokenInformation(token,TokenElevation,&before,sizeof(before),&received));
    const auto* groups=reinterpret_cast<const TOKEN_GROUPS*>(bytes.data());bool allowed=false;
    for(DWORD i=0;i<groups->GroupCount;++i){const auto& group=groups->Groups[i];
        if((group.Attributes&SE_GROUP_ENABLED)&&!(group.Attributes&SE_GROUP_USE_FOR_DENY_ONLY)&&
           (IsWellKnownSid(group.Sid,WinBuiltinAdministratorsSid)||IsWellKnownSid(group.Sid,WinBuiltinBackupOperatorsSid)))allowed=true;
    }
    std::string error;const bool actual=OwnedHelperProcess::capture_permissions_available(error);
    STSYNC_CHECK(actual==allowed);STSYNC_CHECK(allowed?error.empty():error=="snapshot-permission-required");
    STSYNC_CHECK(GetTokenInformation(token,TokenElevation,&after,sizeof(after),&received));
    STSYNC_CHECK(before.TokenIsElevated==after.TokenIsElevated);CloseHandle(token);
}
#endif

STSYNC_TEST(native_bootstrap_resource_failure_preserves_safe_detail) {
    test_application();const auto root=make_temp_directory("native-resource-failure-detail");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "source")));
    NativeShareStore shares(path_text(root / "shares"));NativeShareMapping mapping;QString error;
    STSYNC_CHECK(shares.grant("peer-one",path_text(root / "source"),&mapping,&error));
    const QJsonObject prepare{{"job_id","job"},{"source_relative",""},
        {"categories",QJsonArray{"source","user_data","plugins","other"}},{"max_bytes","100"},{"max_file_bytes","100"}};
    NativeBootstrapSource source(path_text(root / "index"));
    const QString detail="capture-resource-channel; helper-exit=0x80070005";
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::failed_resource_feed(source,mapping,prepare,detail,&error));
    QElapsedTimer timer;timer.start();while(source.busy()&&timer.elapsed()<10000)QThread::msleep(5);
    STSYNC_CHECK(!source.busy());QJsonObject page;
    STSYNC_CHECK(!source.page(mapping,source.snapshot(),0,&page,&error));
    STSYNC_CHECK(error.contains(detail));
}

STSYNC_TEST(native_bootstrap_budget_cancel_and_unselected_categories_fail_closed) {
    test_application(); const fs::path root = make_temp_directory("native-bootstrap-budget");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "source/data")));
    for (const auto& name : {"server.js", "unknown.custom", "data/profile.json"}) {
        QFile file(QDir(path_text(root / "source")).filePath(QString::fromLatin1(name)));
        STSYNC_CHECK(file.open(QIODevice::WriteOnly)); STSYNC_CHECK(file.write("12345678") == 8);
    }
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer-one", path_text(root / "source"), &mapping, &error));
    QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""}, {"categories", QJsonArray{"source"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    NativeBootstrapSource source(path_text(root / "index")); QJsonObject page;
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    STSYNC_CHECK(!source.page(mapping, source.snapshot(), 0, &page, &error));
    STSYNC_CHECK(error.contains(QStringLiteral("完整范围")));
    prepare["categories"] = QJsonArray{"source", "user_data", "plugins", "other"};
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    timer.restart(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    STSYNC_CHECK(source.page(mapping, source.snapshot(), 0, &page, &error));
    STSYNC_CHECK_EQ(page["total_files"].toString().toStdString(), std::string("3"));
    STSYNC_CHECK_EQ(page["excluded_entries"].toString().toStdString(), std::string("0"));
    prepare["max_bytes"] = "1";
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    timer.restart(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    STSYNC_CHECK(!source.page(mapping, source.snapshot(), 0, &page, &error));
    prepare["max_bytes"] = "100";
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error)); source.cancel();
    timer.restart(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    STSYNC_CHECK(!source.page(mapping, source.snapshot(), 0, &page, &error));
}


STSYNC_TEST(tavern_manual_stop_during_maintenance_survives_profile_reconfiguration) {
    test_application();
    const fs::path root = make_temp_directory("tavern_maintenance_manual_stop");
    RunStore store(root);
    RunIntentState running;
    running.intent = RunIntent::kRunning;
    running.intent_version = 7;
    STSYNC_CHECK(store.save_intent("maintenance-stop", running));
    TavernRunner runner(store);
    const auto spec = make_spec(root, "maintenance-stop", find_free_port());
    runner.set_spec(spec);
    const auto expected = apply_intent(runner.intent(), RunIntent::kStopped, false).intent_version;
    runner.set_maintenance(true);
    STSYNC_CHECK(runner.request_stop(false, 0));
    // The user changes their mind before the maintenance stop completes.
    STSYNC_CHECK(runner.request_stop(true, 0));
    QElapsedTimer elapsed;
    elapsed.start();
    while (runner.busy() && elapsed.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    STSYNC_CHECK(!runner.busy());
    STSYNC_CHECK(runner.intent().intent_version > expected);
    const auto manual_version = runner.intent().intent_version;
    runner.set_maintenance(false);
    // Successful profile save reconfigures the same instance before deciding
    // whether to restore it. This must not erase the intervening manual stop.
    runner.set_spec(spec, true);
    STSYNC_CHECK_EQ(runner.intent().intent_version, manual_version);
    STSYNC_CHECK(!runner.intent().wants_running());
    STSYNC_CHECK(runner.intent().intent_version != expected);
}

STSYNC_TEST(tavern_failed_stop_still_requires_shutdown_on_every_close_attempt) {
    TavernStatus failed;
    failed.state = InstanceState::kFaulted;
    failed.process_live = true;
    failed.process_managed = true;
    RunIntentState stopped;
    stopped.intent = RunIntent::kStopped;
    // Saving stopped intent is not proof that process termination succeeded.
    STSYNC_CHECK(run_requires_shutdown(failed, stopped, false));
    STSYNC_CHECK(run_requires_shutdown(failed, stopped, false));
    failed.process_live = false;
    STSYNC_CHECK(!run_requires_shutdown(failed, stopped, false));
    STSYNC_CHECK(run_requires_shutdown(failed, stopped, true));
    failed.process_live = true;
    failed.process_managed = false;
    STSYNC_CHECK(!run_requires_shutdown(failed, stopped, false));
}


STSYNC_TEST(native_bootstrap_paths_obey_wire_utf8_byte_limit) {
    QString path;
    for (int i = 0; i < 16; ++i) path += QString(250, QLatin1Char('a')) + QLatin1Char('/');
    path += QString(80, QLatin1Char('b'));
    STSYNC_CHECK_EQ(path.toUtf8().size(), static_cast<qsizetype>(4096));
    STSYNC_CHECK(NativeBootstrapSource::valid_relative_path(path));
    STSYNC_CHECK(!NativeBootstrapSource::valid_relative_path(path + QLatin1Char('b')));
    const auto unicode = path.left(4094) + QStringLiteral("中");
    STSYNC_CHECK_EQ(unicode.toUtf8().size(), static_cast<qsizetype>(4097));
    STSYNC_CHECK(!NativeBootstrapSource::valid_relative_path(unicode));
    STSYNC_CHECK(!NativeBootstrapSource::valid_relative_path(QStringLiteral("../outside")));
    STSYNC_CHECK(!NativeBootstrapSource::valid_relative_path(QStringLiteral("data\\outside")));
}


STSYNC_TEST(native_bootstrap_cleanup_removes_only_owned_inactive_incomplete_jobs) {
    test_application(); const fs::path root = make_temp_directory("bootstrap-owned-cleanup");
    const QString index = path_text(root / "index"); STSYNC_CHECK(QDir().mkpath(index));
    const QString abandoned = QStringLiteral("11111111-1111-4111-8111-111111111111");
    const QString active = QStringLiteral("22222222-2222-4222-8222-222222222222");
    const QString unknown = QStringLiteral("33333333-3333-4333-8333-333333333333");
    for (const auto& id : {abandoned, active, unknown}) {
        STSYNC_CHECK(QDir().mkpath(QDir(index).filePath(id)));
        QFile blob(QDir(index).filePath(id + "/blob")); STSYNC_CHECK(blob.open(QIODevice::WriteOnly));
        STSYNC_CHECK(blob.write("retained content") == 16); blob.close();
        STSYNC_CHECK(blob.setPermissions(QFile::ReadOwner));
        if (id == unknown) continue;
        QFile owner(QDir(index).filePath(id + "/owner.json")); STSYNC_CHECK(owner.open(QIODevice::WriteOnly));
        const auto bytes = QJsonDocument(QJsonObject{{"kind", "stsync-bootstrap-private-copy-v2"}, {"snapshot_id", id}}).toJson(QJsonDocument::Compact);
        STSYNC_CHECK(owner.write(bytes) == bytes.size());
    }
    QLockFile active_lease(QDir(index).filePath("lease-" + active + ".lock"));
    STSYNC_CHECK(active_lease.tryLock(0));
    NativeBootstrapSource source(index); QString error;
    STSYNC_CHECK(source.cleanup_incomplete(&error));
    STSYNC_CHECK(!QFileInfo::exists(QDir(index).filePath(abandoned)));
    STSYNC_CHECK(QFileInfo::exists(QDir(index).filePath(active + "/blob")));
    STSYNC_CHECK(QFileInfo::exists(QDir(index).filePath(unknown + "/blob")));
    active_lease.unlock();
    STSYNC_CHECK(source.cleanup_incomplete(&error));
    STSYNC_CHECK(!QFileInfo::exists(QDir(index).filePath(active)));
    STSYNC_CHECK(QFileInfo::exists(QDir(index).filePath(unknown + "/blob")));
}

STSYNC_TEST(native_bootstrap_cleanup_removes_owned_readonly_payload_beyond_windows_max_path) {
    test_application(); QTemporaryDir root; STSYNC_CHECK(root.isValid());
    const auto padding = std::max<qsizetype>(1, 180 - root.path().size() - 8);
    const auto index = root.path() + '/' + QString(padding, QLatin1Char('a')) + "/index";
    const QString id = QStringLiteral("11111111-1111-4111-8111-111111111111");
    const auto directory = QDir(index).filePath(id);
    const auto objects = QDir(directory).filePath("objects/aa");
    STSYNC_CHECK(QDir().mkpath(objects));
    const auto blob_path = QDir(objects).filePath(QString(64, QLatin1Char('a')));
    STSYNC_CHECK(blob_path.size() > 260);
    QFile blob(blob_path); STSYNC_CHECK(blob.open(QIODevice::WriteOnly));
    STSYNC_CHECK(blob.write("fixture") == 7); blob.close();
    STSYNC_CHECK(blob.setPermissions(QFile::ReadOwner));
    QFile owner(QDir(directory).filePath("owner.json")); STSYNC_CHECK(owner.open(QIODevice::WriteOnly));
    const auto bytes = QJsonDocument(QJsonObject{{"kind", "stsync-bootstrap-private-copy-v2"}, {"snapshot_id", id}}).toJson(QJsonDocument::Compact);
    STSYNC_CHECK(owner.write(bytes) == bytes.size()); owner.close();
    NativeBootstrapSource source(index); QString error;
    STSYNC_CHECK(source.cleanup_incomplete(&error));
    STSYNC_CHECK(!QFileInfo::exists(directory));
}

STSYNC_TEST(native_bootstrap_index_must_stay_outside_source_even_through_alias) {
    test_application(); const fs::path root = make_temp_directory("bootstrap-index-alias");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "source")));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""}, {"categories", QJsonArray{"source", "other"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    NativeBootstrapSource direct(path_text(root / "source/new-index"));
    STSYNC_CHECK(!NativeBootstrapSourceTestAccess::build_validation_copy(direct, mapping, prepare, &error));
    STSYNC_CHECK(!QFileInfo::exists(path_text(root / "source/new-index")));
    std::error_code ec; fs::create_directory_symlink(root / "source", root / "alias", ec);
    if (!ec) {
        NativeBootstrapSource aliased(path_text(root / "alias/new-index"));
        STSYNC_CHECK(!NativeBootstrapSourceTestAccess::build_validation_copy(aliased, mapping, prepare, &error));
        STSYNC_CHECK(!QFileInfo::exists(path_text(root / "source/new-index")));
    }
}

STSYNC_TEST(native_bootstrap_snapshot_space_budget_keeps_metadata_reserve) {
    constexpr qint64 reserve = 64ll * 1024 * 1024;
    STSYNC_CHECK(NativeBootstrapSource::snapshot_space_sufficient(reserve + 10, 10));
    STSYNC_CHECK(!NativeBootstrapSource::snapshot_space_sufficient(reserve + 9, 10));
    STSYNC_CHECK(!NativeBootstrapSource::snapshot_space_sufficient(-1, 0));
    STSYNC_CHECK(!NativeBootstrapSource::snapshot_space_sufficient(0, 1));
    STSYNC_CHECK(!NativeBootstrapSource::snapshot_space_sufficient(reserve, ~quint64{0}));
}


STSYNC_TEST(native_bootstrap_unrepresented_empty_directory_pauses_instead_of_omitting) {
    test_application(); const fs::path root = make_temp_directory("bootstrap-empty-directory");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "source/empty-custom-folder")));
    QFile server(path_text(root / "source/server.js")); STSYNC_CHECK(server.open(QIODevice::WriteOnly)); server.close();
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""}, {"categories", QJsonArray{"source", "user_data", "plugins", "other"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    NativeBootstrapSource source(path_text(root / "index")); STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    QJsonObject page; STSYNC_CHECK(!source.page(mapping, source.snapshot(), 0, &page, &error));
    STSYNC_CHECK(error.contains(QStringLiteral("空目录")));
}


STSYNC_TEST(native_share_background_scan_publishes_only_complete_results) {
    test_application();
    const auto root = make_temp_directory("background_share_scan");
    STSYNC_CHECK(write_text_file(root / "one.txt", "fixture"));
    NativeShareMapping mapping;
    mapping.active = true; mapping.peer = QStringLiteral("test-peer");
    mapping.mapping_id = QStringLiteral("test-map"); mapping.root_id = QStringLiteral("test-root");
    mapping.root_path = QString::fromStdString(path_to_utf8(root));
    NativeShareScan scan;
    QString error;
    QElapsedTimer clock; clock.start();
    STSYNC_CHECK(scan.start(mapping, &error));
    STSYNC_CHECK(clock.elapsed() < 500);
    while (!scan.done() && clock.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    STSYNC_CHECK(scan.done());
    Manifest result;
    STSYNC_CHECK(scan.take_result(&result, &error));
    STSYNC_CHECK_EQ(result.entries.size(), std::size_t(1));
    STSYNC_CHECK(result.ok());
    scan.cancel();
    Manifest unchanged; unchanged.mapping_id = "not-published";
    STSYNC_CHECK(!scan.take_result(&unchanged, &error));
    STSYNC_CHECK_EQ(unchanged.mapping_id, std::string("not-published"));
}

STSYNC_TEST(native_share_cancelled_scan_never_returns_partial_manifest) {
    test_application();
    const auto root = make_temp_directory("cancelled_share_scan");
    STSYNC_CHECK(write_text_file(root / "large.bin", std::string(8 * 1024 * 1024, 'x')));
    NativeShareMapping mapping;
    mapping.active = true; mapping.mapping_id = QStringLiteral("cancel-map");
    mapping.root_path = QString::fromStdString(path_to_utf8(root));
    NativeShareScan scan;
    QString error;
    STSYNC_CHECK(scan.start(mapping, &error));
    scan.cancel();
    QElapsedTimer clock; clock.start();
    while (!scan.done() && clock.elapsed() < 10000) QThread::msleep(1);
    STSYNC_CHECK(scan.done());
    Manifest result; result.mapping_id = "unchanged";
    STSYNC_CHECK(!scan.take_result(&result, &error));
    STSYNC_CHECK_EQ(result.mapping_id, std::string("unchanged"));
}

// The event handler is deliberately allowed to synchronously destroy its owner.
namespace stsync::desktop {
struct NativeSessionTestAccess {
    static void pending_unauthorized_scan(NativeSession& session) {
        session.m_state = NativeSession::State::Ready;
        session.m_share_scan = std::make_unique<NativeShareScan>();
    }
};
}

STSYNC_TEST(native_session_capability_revocation_callback_can_destroy_session) {
    test_application();
    QSslSocket socket;
    const auto root = make_temp_directory("native-session-delete-on-revoke");
    auto* session = new stsync::desktop::NativeSession(socket, path_text(root / "identity"), {}, false);
    QPointer<stsync::desktop::NativeSession> guard(session);
    stsync::desktop::NativeSessionTestAccess::pending_unauthorized_scan(*session);
    session->set_event_handler([session](const QString&) { delete session; });
    STSYNC_CHECK(!session->report_capabilities());
    STSYNC_CHECK(guard.isNull());
}

STSYNC_TEST(native_share_grant_epochs_rotate_and_load_legacy_records) {
    test_application();
    const auto root = make_temp_directory("native-share-grant-epoch");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "shared")));
    NativeShareStore store(path_text(root / "store"));
    QString error;
    NativeShareMapping first, second;
    STSYNC_CHECK(store.grant("peer", path_text(root / "shared"), &first, &error));
    STSYNC_CHECK(!first.grant_token.isEmpty());
    STSYNC_CHECK(store.revoke("peer", &error));
    STSYNC_CHECK(store.grant("peer", path_text(root / "shared"), &second, &error));
    STSYNC_CHECK(first.mapping_id == second.mapping_id && first.root_id == second.root_id);
    STSYNC_CHECK(first.grant_token != second.grant_token);
    NativeShareStore restored(path_text(root / "store"));
    NativeShareMapping loaded;
    STSYNC_CHECK(restored.load(&error) && restored.mapping("peer", &loaded));
    STSYNC_CHECK(loaded.grant_token == second.grant_token);
    // Version-1 files without the new optional field keep their original identity.
    QFile file(store.record_path());
    STSYNC_CHECK(file.open(QIODevice::ReadOnly));
    auto document = QJsonDocument::fromJson(file.readAll()); file.close();
    auto object = document.object();
    auto shares = object.value("shares").toArray();
    auto legacy = shares[0].toObject(); legacy.remove("grant_token");
    shares[0] = legacy; object["shares"] = shares;
    STSYNC_CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const auto bytes = QJsonDocument(object).toJson();
    STSYNC_CHECK(file.write(bytes) == bytes.size()); file.close();
    NativeShareStore old(path_text(root / "store"));
    STSYNC_CHECK(old.load(&error) && old.mapping("peer", &loaded));
    STSYNC_CHECK(loaded.grant_token.isEmpty() && loaded.root_id == second.root_id);
    STSYNC_CHECK(old.grant("peer", path_text(root / "shared"), &loaded, &error));
    STSYNC_CHECK(!loaded.grant_token.isEmpty() && loaded.grant_token != second.grant_token);
}

STSYNC_TEST(native_bootstrap_grant_epoch_binds_memory_and_restored_snapshot) {
    test_application(); const auto root = make_temp_directory("bootstrap-grant-epoch");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "source")));
    QFile server(path_text(root / "source/server.js"));
    STSYNC_CHECK(server.open(QIODevice::WriteOnly)); STSYNC_CHECK(server.write("source") == 6); server.close();
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""}, {"categories", QJsonArray{"source"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    for (bool legacy : {false, true}) {
        auto original = mapping;
        if (legacy) original.grant_token.clear();
        NativeBootstrapSource source(path_text(root / "index"));
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, original, prepare, &error));
        QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
        const auto snapshot = source.snapshot(); QJsonObject page;
        STSYNC_CHECK(source.page(original, snapshot, 0, &page, &error));
        STSYNC_CHECK(!page.contains("grant_token"));
        auto renewed = original;
        renewed.grant_token = QStringLiteral("new-grant-with-identical-timestamp");
        STSYNC_CHECK_EQ(renewed.authorized_ns, original.authorized_ns);
        STSYNC_CHECK(!source.page(renewed, snapshot, 0, &page, &error));
        if (legacy) {
            // A historical snapshot has no optional grant_token field at all.
            QFile metadata(QDir(path_text(root / "index")).filePath(snapshot + "/complete.json"));
            STSYNC_CHECK(metadata.open(QIODevice::ReadOnly));
            auto object = QJsonDocument::fromJson(metadata.readAll()).object(); metadata.close();
            object.remove("grant_token");
            STSYNC_CHECK(metadata.open(QIODevice::WriteOnly | QIODevice::Truncate));
            const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
            STSYNC_CHECK(metadata.write(bytes) == bytes.size()); metadata.close();
        }
        NativeBootstrapSource restored(path_text(root / "index"));
        STSYNC_CHECK(restored.page(original, snapshot, 0, &page, &error));
        STSYNC_CHECK(!page.contains("grant_token"));
        STSYNC_CHECK(!restored.page(renewed, snapshot, 0, &page, &error));
        QFile denied;
        STSYNC_CHECK(!restored.open_snapshot(renewed, snapshot, 0, &denied, &error));
        STSYNC_CHECK(!denied.isOpen());
    }
}

STSYNC_TEST(native_share_rejects_explicit_nonstring_grant_epochs) {
    test_application();
    const auto root = make_temp_directory("native-share-malformed-epoch");
    STSYNC_CHECK(QDir().mkpath(path_text(root / "shared")));
    NativeShareStore store(path_text(root / "store"));
    QString error;
    NativeShareMapping mapping;
    STSYNC_CHECK(store.grant("peer", path_text(root / "shared"), &mapping, &error));
    QFile file(store.record_path());
    STSYNC_CHECK(file.open(QIODevice::ReadOnly));
    const auto original = QJsonDocument::fromJson(file.readAll()).object(); file.close();
    const std::vector<QJsonValue> malformed = {
        QJsonValue(QJsonValue::Null), QJsonValue(42), QJsonValue(false),
        QJsonValue(QJsonArray{}), QJsonValue(QJsonObject{})
    };
    for (const auto& value : malformed) {
        auto object = original;
        auto shares = object.value("shares").toArray();
        auto record = shares[0].toObject(); record["grant_token"] = value;
        shares[0] = record; object["shares"] = shares;
        STSYNC_CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const auto bytes = QJsonDocument(object).toJson();
        STSYNC_CHECK(file.write(bytes) == bytes.size()); file.close();
        // Reload the same object, to also verify no formerly valid grants survive.
        error.clear();
        STSYNC_CHECK(!store.load(&error));
        STSYNC_CHECK(!error.isEmpty());
        STSYNC_CHECK(!store.any_active() && !store.mapping("peer", &mapping));
    }
}


STSYNC_TEST(native_bootstrap_source_directory_changes_never_publish_partial_snapshots) {
    test_application();
    // Each mutation runs after capture, on the worker itself, before the final
    // source verification. No timing-dependent polling or shared global hook.
    for (const std::string mutation : {"add_empty", "add_excluded_only", "remove", "rename", "empty", "replace_with_file"}) {
        const auto root = make_temp_directory("bootstrap-directory-change-" + mutation);
        STSYNC_CHECK(QDir().mkpath(path_text(root / "source/cache-parent/node_modules")));
        STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
        STSYNC_CHECK(write_text_file(root / "source/cache-parent/node_modules/local.txt", "excluded"));
        NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
        STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
        const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""},
            {"categories", QJsonArray{"source", "other"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
        bool mutated = false;
        NativeBootstrapSource source(path_text(root / "index"));
        NativeBootstrapSourceTestAccess::before_source_verification(source, [&](const QString&) {
            std::error_code ec;
            if (mutation == "add_empty") mutated = fs::create_directory(root / "source/new-empty", ec);
            else if (mutation == "add_excluded_only") mutated = fs::create_directories(root / "source/new-parent/node_modules", ec);
            else if (mutation == "remove") mutated = fs::remove_all(root / "source/cache-parent", ec) > 0;
            else if (mutation == "rename") {
                fs::rename(root / "source/cache-parent", root / "source/renamed-parent", ec); mutated = !ec;
            } else if (mutation == "replace_with_file") {
                mutated = fs::remove_all(root / "source/cache-parent", ec) > 0 && !ec &&
                    write_text_file(root / "source/cache-parent", "replacement");
            } else mutated = fs::remove_all(root / "source/cache-parent/node_modules", ec) > 0;
            mutated = mutated && !ec;
        });
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
        const auto snapshot = source.snapshot();
        QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
        STSYNC_CHECK(!source.busy());
        if (source.busy()) { source.cancel(); continue; }
        STSYNC_CHECK(mutated);
        QJsonObject page;
        STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("源树变化")));
        STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot + "/complete.json")));
        STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
        STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
        NativeBootstrapSource restored(path_text(root / "index"));
        STSYNC_CHECK(!restored.page(mapping, snapshot, 0, &page, &error));
    }
}

STSYNC_TEST(native_bootstrap_source_verification_preserves_exclusion_boundary) {
    test_application();
    const auto root = make_temp_directory("bootstrap-directory-unchanged");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    STSYNC_CHECK(write_text_file(root / "source/src/nested/code.js", "nested"));
    STSYNC_CHECK(write_text_file(root / "source/cache-parent/node_modules/local.txt", "excluded"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""},
        {"categories", QJsonArray{"source", "other"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    bool changed_excluded = false;
    NativeBootstrapSource source(path_text(root / "index"));
    NativeBootstrapSourceTestAccess::before_source_verification(source, [&](const QString&) {
        changed_excluded = write_text_file(root / "source/cache-parent/node_modules/local.txt", "changed") &&
            write_text_file(root / "source/cache-parent/node_modules/new/cache.bin", "rebuildable");
    });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    STSYNC_CHECK(!source.busy());
    if (source.busy()) { source.cancel(); return; }
    STSYNC_CHECK(changed_excluded);
    QJsonObject page, summary;
    STSYNC_CHECK(source.page(mapping, source.snapshot(), 0, &page, &error));
    STSYNC_CHECK_EQ(page["total_files"].toString().toStdString(), std::string("2"));
    STSYNC_CHECK(source.summary(mapping, source.snapshot(), &summary, &error));
    STSYNC_CHECK_EQ(summary["source_directories_verified"].toString().toStdString(), std::string("3"));
    STSYNC_CHECK(!summary["live_transaction_consistency_proven"].toBool(true));
    STSYNC_CHECK_EQ(read_text_file(root / "source/src/nested/code.js"), std::string("nested"));
    NativeBootstrapSource restored(path_text(root / "index"));
    STSYNC_CHECK(restored.page(mapping, source.snapshot(), 0, &page, &error));
}

STSYNC_TEST(native_bootstrap_source_directory_stamp_corruption_fails_closed) {
    test_application();
    for (const std::string mutation : {"missing", "malformed", "wrong_kind", "wrong_case"}) {
        const auto root = make_temp_directory("bootstrap-directory-stamp-" + mutation);
        STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
        STSYNC_CHECK(write_text_file(root / "source/data/profile.txt", "profile"));
        NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
        STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
        const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""},
            {"categories", QJsonArray{"source", "user_data"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
        bool mutated = false;
        NativeBootstrapSource source(path_text(root / "index"));
        NativeBootstrapSourceTestAccess::before_source_verification(source, [&](const QString& directory) {
            const auto key = QString::fromStdString(stsync::core::sha256_hex("data"));
            const auto path = QDir(directory).filePath("keys/" + key.left(2) + "/" + key);
            if (mutation == "missing") { mutated = QFile::remove(path); return; }
            QFile stamp(path);
            if (!stamp.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
            const auto bytes = mutation == "malformed" ? QByteArray("{broken") :
                QJsonDocument(QJsonObject{{"kind", mutation == "wrong_kind" ? "file" : "directory"},
                    {"path", mutation == "wrong_case" ? "DATA" : "data"}}).toJson(QJsonDocument::Compact);
            mutated = stamp.write(bytes) == bytes.size() && stamp.flush();
        });
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
        const auto snapshot = source.snapshot();
        QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
        STSYNC_CHECK(!source.busy());
        if (source.busy()) { source.cancel(); continue; }
        STSYNC_CHECK(mutated);
        QJsonObject page;
        STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("源树变化")));
        STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
        STSYNC_CHECK_EQ(read_text_file(root / "source/data/profile.txt"), std::string("profile"));
    }
}

STSYNC_TEST(native_bootstrap_cancel_at_source_verification_never_publishes) {
    test_application();
    const auto root = make_temp_directory("bootstrap-cancel-at-verification");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""},
        {"categories", QJsonArray{"source"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
    bool cancelled_at_verification = false;
    NativeBootstrapSource source(path_text(root / "index"));
    NativeBootstrapSourceTestAccess::before_source_verification(source, [&](const QString&) {
        cancelled_at_verification = true;
        source.cancel();
    });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
    const auto snapshot = source.snapshot();
    QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
    STSYNC_CHECK(!source.busy());
    if (source.busy()) { source.cancel(); return; }
    STSYNC_CHECK(cancelled_at_verification);
    QJsonObject page;
    STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
}

STSYNC_TEST(native_bootstrap_source_file_stamp_errors_release_before_cleanup) {
    test_application();
    // Runs unchanged against QFile and the explicitly enabled Windows reader.
    // Parsing/revalidation failures occur after a real metadata leaf read; the
    // outer cleanup must not retain any candidate directory pins.
    for (const std::string mutation : {"missing", "empty", "malformed", "oversized", "wrong_path", "wrong_kind", "wrong_size", "wrong_digest"}) {
        const auto root = make_temp_directory("bootstrap-file-stamp-" + mutation);
        STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
        STSYNC_CHECK(write_text_file(root / "source/data/profile.txt", "profile"));
        NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
        STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
        const QJsonObject prepare{{"job_id", "job"}, {"source_relative", ""},
            {"categories", QJsonArray{"source", "user_data"}}, {"max_bytes", "100"}, {"max_file_bytes", "100"}};
        bool mutated = false;
        NativeBootstrapSource source(path_text(root / "index"));
        NativeBootstrapSourceTestAccess::before_source_verification(source, [&](const QString& directory) {
            const auto key = QString::fromStdString(stsync::core::sha256_hex("data/profile.txt"));
            QFile stamp(QDir(directory).filePath("keys/" + key.left(2) + "/" + key));
            if (mutation == "missing") { mutated = stamp.remove(); return; }
            if (!stamp.open(QIODevice::ReadOnly)) return;
            auto expected = QJsonDocument::fromJson(stamp.readAll()).object(); stamp.close();
            QByteArray bytes;
            if (mutation == "malformed") bytes = "{broken";
            else if (mutation == "oversized") bytes = QByteArray(32769, ' ');
            else if (mutation != "empty") {
                if (mutation == "wrong_path") expected["path"] = "data/other.txt";
                if (mutation == "wrong_kind") expected["kind"] = "directory";
                if (mutation == "wrong_size") expected["size_bytes"] = "8";
                if (mutation == "wrong_digest") expected["digest"] = "sha256:" + QString(64, QLatin1Char('0'));
                bytes = QJsonDocument(expected).toJson(QJsonDocument::Compact);
            }
            if (!stamp.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
            mutated = stamp.write(bytes) == bytes.size() && stamp.flush();
        });
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, prepare, &error));
        const auto snapshot = source.snapshot();
        QElapsedTimer timer; timer.start(); while (source.busy() && timer.elapsed() < 10000) QThread::msleep(5);
        STSYNC_CHECK(!source.busy());
        if (source.busy()) { source.cancel(); continue; }
        STSYNC_CHECK(mutated);
        QJsonObject page;
        STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK(error.contains(QStringLiteral("源树变化")));
        STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
        STSYNC_CHECK_EQ(read_text_file(root / "source/data/profile.txt"), std::string("profile"));
    }
}

namespace {
struct BootstrapCompletionBarrier {
    std::mutex mutex;
    std::condition_variable changed;
    bool entered{false}, proceed{false}, timed_out{false};
    void pause() {
        std::unique_lock lock(mutex); entered = true; changed.notify_all();
        if (!changed.wait_for(lock, std::chrono::seconds(10), [&] { return proceed; })) timed_out = true;
    }
    bool wait_entered() {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(10), [&] { return entered; });
    }
    void release() { std::lock_guard lock(mutex); proceed = true; changed.notify_all(); }
};
struct BootstrapBarrierRelease {
    BootstrapCompletionBarrier& barrier;
    ~BootstrapBarrierRelease() { barrier.release(); }
};
bool bootstrap_wait_done(NativeBootstrapSource& source) {
    QElapsedTimer timeout; timeout.start();
    while (source.busy() && timeout.elapsed() < 15000) QThread::msleep(1);
    return !source.busy();
}
QJsonObject bootstrap_cold_prepare() {
    return QJsonObject{{"job_id", "cold-fixture-job"}, {"source_relative", ""},
        {"categories", QJsonArray{"source", "user_data", "plugins", "other"}},
        {"max_bytes", "1048576"}, {"max_file_bytes", "1048576"}};
}
}

STSYNC_TEST(native_bootstrap_cancellation_before_completion_claim_drains_then_removes_owned_copy) {
    test_application();
    const auto root = make_temp_directory("bootstrap-cancel-before-claim");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    STSYNC_CHECK(write_text_file(root / "source/data/profile.json", "retained"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    BootstrapCompletionBarrier barrier;
    NativeBootstrapSource source(path_text(root / "index"));
    BootstrapBarrierRelease release{barrier};
    NativeBootstrapSourceTestAccess::completion_boundaries(source, [&](const QString&) { barrier.pause(); });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
    const auto snapshot = source.snapshot();
    STSYNC_CHECK(barrier.wait_entered());
    QElapsedTimer cancellation; cancellation.start(); source.cancel();
    STSYNC_CHECK(cancellation.elapsed() < 500);
    STSYNC_CHECK(source.busy());
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot + "/complete.json")));
    QLockFile lease(QDir(path_text(root / "index")).filePath("lease-" + snapshot + ".lock"));
    lease.setStaleLockTime(0); STSYNC_CHECK(!lease.tryLock(0));
    QJsonObject page; STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
    barrier.release(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(!barrier.timed_out);
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
    STSYNC_CHECK(lease.tryLock(0)); lease.unlock();
    NativeBootstrapSource reopened(path_text(root / "index"));
    STSYNC_CHECK(!reopened.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
    STSYNC_CHECK_EQ(read_text_file(root / "source/data/profile.json"), std::string("retained"));
}

STSYNC_TEST(native_bootstrap_completion_claim_wins_without_blocking_cancel_or_granting_publication) {
    test_application();
    const auto root = make_temp_directory("bootstrap-completion-claim-wins");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    BootstrapCompletionBarrier barrier;
    NativeBootstrapSource source(path_text(root / "index"));
    BootstrapBarrierRelease release{barrier};
    NativeBootstrapSourceTestAccess::completion_boundaries(source, {}, [&](const QString&) { barrier.pause(); });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
    const auto snapshot = source.snapshot();
    STSYNC_CHECK(barrier.wait_entered());
    QElapsedTimer cancellation; cancellation.start(); source.cancel();
    STSYNC_CHECK(cancellation.elapsed() < 500); STSYNC_CHECK(source.busy());
    QJsonObject page; STSYNC_CHECK(source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(page["state"] == "scanning");
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot + "/complete.json")));
    QLockFile lease(QDir(path_text(root / "index")).filePath("lease-" + snapshot + ".lock"));
    lease.setStaleLockTime(0); STSYNC_CHECK(!lease.tryLock(0));
    barrier.release(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(!barrier.timed_out);
    STSYNC_CHECK(source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(page["state"] == "private_copy" && page["publishable"] == false);
    STSYNC_CHECK(lease.tryLock(0)); lease.unlock();
    NativeBootstrapSource reopened(path_text(root / "index"));
    QJsonObject summary;
    STSYNC_CHECK(reopened.summary(mapping, snapshot, &summary, &error));
    STSYNC_CHECK(summary["publishable"] == false && summary["live_transaction_consistency_proven"] == false);
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
}

STSYNC_TEST(native_bootstrap_space_refusal_at_each_writer_phase_never_leaves_a_complete_copy) {
    test_application();
    for (const QString& phase : {QStringLiteral("initial_metadata"), QStringLiteral("payload"),
            QStringLiteral("file_metadata"), QStringLiteral("directory_metadata"), QStringLiteral("exclusion_metadata"), QStringLiteral("sort_run"),
            QStringLiteral("sort_merge"), QStringLiteral("sort_merge_progress"), QStringLiteral("index_output"), QStringLiteral("summary"), QStringLiteral("completion")}) {
        const auto root = make_temp_directory("bootstrap-space-" + phase.toStdString());
        STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
        STSYNC_CHECK(write_text_file(root / "source/src/code.js", "source retained"));
        STSYNC_CHECK(write_text_file(root / "source/node_modules/local/index.js", "excluded but retained"));
        if (phase.startsWith("sort_merge")) {
            for (int i = 0; i < 1030; ++i)
                STSYNC_CHECK(write_text_file(root / "source/src" / ("entry-" + std::to_string(i) + ".js"), "x"));
        }
        NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
        STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
        bool denied = false;
        NativeBootstrapSource source(path_text(root / "index"));
        NativeBootstrapSourceTestAccess::storage_checkpoint(source, [&](const QString& stage, const QString&, quint64) {
            if (stage != phase) return true;
            denied = true; return false;
        });
        STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
        const auto snapshot = source.snapshot(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(denied);
        QJsonObject page;
        STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
        NativeBootstrapSource reopened(path_text(root / "index"));
        STSYNC_CHECK(!reopened.page(mapping, snapshot, 0, &page, &error));
        STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
        STSYNC_CHECK_EQ(read_text_file(root / "source/src/code.js"), std::string("source retained"));
        STSYNC_CHECK_EQ(read_text_file(root / "source/node_modules/local/index.js"), std::string("excluded but retained"));
        if (phase.startsWith("sort_merge")) {
            for (int i = 0; i < 1030; ++i)
                STSYNC_CHECK_EQ(read_text_file(root / "source/src" / ("entry-" + std::to_string(i) + ".js")), std::string("x"));
        }
    }
}

STSYNC_TEST(native_bootstrap_cancel_during_index_merge_retains_source_and_removes_incomplete_copy) {
    test_application();
    const auto root = make_temp_directory("bootstrap-cancel-merge");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    for (int i = 0; i < 1030; ++i)
        STSYNC_CHECK(write_text_file(root / "source" / ("entry-" + std::to_string(i) + ".txt"), "x"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    bool cancelled = false, partial_merge = false;
    NativeBootstrapSource source(path_text(root / "index"));
    NativeBootstrapSourceTestAccess::storage_checkpoint(source, [&](const QString& stage, const QString& directory, quint64) {
        if (stage == "sort_merge_progress") {
            partial_merge = QFileInfo(QDir(directory).filePath("sort-1-0")).size() > 0;
            cancelled = true; source.cancel();
        }
        return true;
    });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
    const auto snapshot = source.snapshot(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(cancelled && partial_merge);
    QJsonObject page; STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
    for (int i = 0; i < 1030; ++i)
        STSYNC_CHECK_EQ(read_text_file(root / "source" / ("entry-" + std::to_string(i) + ".txt")), std::string("x"));
}

STSYNC_TEST(native_bootstrap_completion_write_failure_after_claim_cannot_leave_readable_result) {
    test_application();
    const auto root = make_temp_directory("bootstrap-completion-write-failure");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    bool blocked = false;
    NativeBootstrapSource source(path_text(root / "index"));
    NativeBootstrapSourceTestAccess::completion_boundaries(source, {}, [&](const QString& directory) {
        blocked = QDir().mkdir(QDir(directory).filePath("complete.json"));
        source.cancel();
    });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
    const auto snapshot = source.snapshot(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(blocked);
    QJsonObject page; STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
    NativeBootstrapSource reopened(path_text(root / "index"));
    STSYNC_CHECK(!reopened.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
}

STSYNC_TEST(native_bootstrap_cleanup_diagnostics_preserve_retry_state_and_ownership_refusal) {
    test_application();
    const auto root = make_temp_directory("bootstrap-cleanup-diagnostics");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "fixture"));
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    bool blocked = false;
    NativeBootstrapSource source(path_text(root / "index"));
    NativeBootstrapSourceTestAccess::completion_boundaries(source, {}, [&](const QString& directory) {
        QFile owner(QDir(directory).filePath("owner.json"));
        const QByteArray foreign_owner("{\"kind\":\"foreign-owner\"}");
        blocked = QDir().mkdir(QDir(directory).filePath("complete.json")) &&
            owner.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
            owner.write(foreign_owner) == foreign_owner.size() && owner.flush();
    });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
    const auto snapshot = source.snapshot(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(blocked);
    const auto directory = QDir(path_text(root / "index")).filePath(snapshot);
    QFile marker(QDir(directory).filePath("cleanup-pending.json"));
    STSYNC_CHECK(marker.open(QIODevice::ReadOnly));
    const auto failure = QJsonDocument::fromJson(marker.readAll()).object();
    STSYNC_CHECK(failure["state"] == "retry_cleanup");
    STSYNC_CHECK(failure["cleanup_stage"] == "owner_record");
    STSYNC_CHECK(!failure.contains("cleanup_error_category") && !failure.contains("cleanup_error_code"));
    STSYNC_CHECK(QFileInfo::exists(QDir(directory).filePath("owner.json")));
    QJsonObject page; STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("fixture"));
}

STSYNC_TEST(native_bootstrap_external_same_size_write_with_restored_mtime_is_not_a_consistent_candidate) {
    test_application();
    const auto root = make_temp_directory("bootstrap-restored-mtime-write");
    STSYNC_CHECK(write_text_file(root / "source/server.js", "original"));
    STSYNC_CHECK(write_text_file(root / "outside/sentinel.txt", "outside retained"));
    const auto path = path_text(root / "source/server.js");
    const auto original_time = QFileInfo(path).lastModified();
    NativeShareStore shares(path_text(root / "shares")); NativeShareMapping mapping; QString error;
    STSYNC_CHECK(shares.grant("peer", path_text(root / "source"), &mapping, &error));
    bool mutated = false;
    NativeBootstrapSource source(path_text(root / "index"));
    NativeBootstrapSourceTestAccess::before_source_verification(source, [&](const QString&) {
        QFile file(path);
        mutated = file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write("modified") == 8 &&
            file.flush() && file.setFileTime(original_time, QFileDevice::FileModificationTime);
    });
    STSYNC_CHECK(NativeBootstrapSourceTestAccess::build_validation_copy(source, mapping, bootstrap_cold_prepare(), &error));
    const auto snapshot = source.snapshot(); STSYNC_CHECK(bootstrap_wait_done(source)); STSYNC_CHECK(mutated);
    STSYNC_CHECK(QFileInfo(path).lastModified() == original_time); STSYNC_CHECK_EQ(QFileInfo(path).size(), qint64{8});
    QJsonObject page; STSYNC_CHECK(!source.page(mapping, snapshot, 0, &page, &error));
    STSYNC_CHECK(error.contains(QStringLiteral("源树变化")));
    STSYNC_CHECK(!QFileInfo::exists(QDir(path_text(root / "index")).filePath(snapshot)));
    STSYNC_CHECK_EQ(read_text_file(root / "source/server.js"), std::string("modified"));
    STSYNC_CHECK_EQ(read_text_file(root / "outside/sentinel.txt"), std::string("outside retained"));
}

namespace {
bool receive_wait(const std::function<bool()>& predicate, int limit_ms = 15000) {
    QElapsedTimer elapsed; elapsed.start();
    while (!predicate() && elapsed.elapsed() < limit_ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return predicate();
}
NativeReceiveWorker::Request receive_request(const QString& space, const QByteArray& content,
                                             const QString& grant = QStringLiteral("grant")) {
    ManifestEntry entry;
    entry.path = "cards/worker.bin";
    entry.size_bytes = static_cast<std::uint64_t>(content.size());
    entry.digest = stsync::core::sha256_hex(content.constData(), static_cast<std::size_t>(content.size()));
    return {space, "fixture-peer", "fixture-mapping", grant, entry, 17};
}
QString receive_seed(const NativeReceiveWorker::Request& request, const QByteArray& content) {
    NativeReceive receive; QString error;
    STSYNC_CHECK(receive.begin(request.space, request.peer, request.mapping, request.root, request.entry, &error));
    STSYNC_CHECK(receive.append(content, &error));
    STSYNC_CHECK(receive.finish(&error));
    return receive.path();
}
}

STSYNC_TEST(native_receive_worker_large_retry_keeps_event_loop_alive) {
    test_application();
    QTemporaryDir root;
    const QByteArray content(64 * 1024 * 1024, 'r');
    const auto request = receive_request(root.path(), content);
    const auto path = receive_seed(request, content);
    QElapsedTimer elapsed; elapsed.start();
    qint64 last = 0, max_gap = 0; int heartbeats = 0;
    QTimer heartbeat; heartbeat.setInterval(1);
    QObject::connect(&heartbeat, &QTimer::timeout, [&] {
        const auto now = elapsed.elapsed(); max_gap = std::max(max_gap, now - last); last = now; ++heartbeats;
    });
    heartbeat.start();
    NativeReceiveWorker worker(request);
    STSYNC_CHECK(elapsed.elapsed() < 250);
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
    const auto result = worker.snapshot();
    STSYNC_CHECK(result.phase == NativeReceiveWorker::Phase::Complete);
    STSYNC_CHECK(result.path == path && result.bytes == request.entry.size_bytes);
    STSYNC_CHECK(result.checked_bytes == request.entry.size_bytes && result.generation == 17);
    STSYNC_CHECK(heartbeats >= 2 && max_gap < 250);
    std::cout << "  receive retry: bytes=" << result.bytes << " heartbeat=" << heartbeats
              << " max_gap_ms=" << max_gap << " elapsed_ms=" << elapsed.elapsed() << '\n';
}

STSYNC_TEST(native_receive_worker_cancel_hash_preserves_content_and_releases_lock) {
    test_application(); QTemporaryDir root;
    const QByteArray content(32 * 1024 * 1024, 'c');
    const auto request = receive_request(root.path(), content);
    const auto path = receive_seed(request, content);
    NativeReceiveWorker worker(request);
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().checked_bytes > 0; }));
    worker.cancel();
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
    STSYNC_CHECK(worker.snapshot().phase == NativeReceiveWorker::Phase::Cancelled);
    QFile file(path); STSYNC_CHECK(file.open(QIODevice::ReadOnly)); STSYNC_CHECK(file.readAll() == content); file.close();
    NativeReceiveWorker retry(request);
    STSYNC_CHECK(receive_wait([&] { return retry.snapshot().drained; }));
    STSYNC_CHECK(retry.snapshot().phase == NativeReceiveWorker::Phase::Complete);
}

STSYNC_TEST(native_receive_worker_serial_chunks_lock_content_and_finish) {
    test_application(); QTemporaryDir root;
    const QByteArray content(128 * 1024, 's');
    const auto request = receive_request(root.path(), content);
    NativeReceiveWorker worker(request);
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().phase == NativeReceiveWorker::Phase::Ready; }));
    NativeReceiveWorker duplicate(request);
    STSYNC_CHECK(receive_wait([&] { return duplicate.snapshot().drained; }));
    STSYNC_CHECK(duplicate.snapshot().phase == NativeReceiveWorker::Phase::Failed);
    STSYNC_CHECK(!worker.append(QByteArray(4 * 1024 * 1024 + 1, 'x')));
    STSYNC_CHECK(worker.append(content.left(64 * 1024)));
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().written_chunks == 1; }));
    STSYNC_CHECK(worker.snapshot().bytes == 64 * 1024 && !worker.snapshot().drained);
    STSYNC_CHECK(worker.append(content.mid(64 * 1024)));
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().written_chunks == 2; }));
    STSYNC_CHECK(worker.finish());
    STSYNC_CHECK(!worker.append("late"));
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
    STSYNC_CHECK(worker.snapshot().phase == NativeReceiveWorker::Phase::Complete);
    QFile file(worker.snapshot().path); STSYNC_CHECK(file.open(QIODevice::ReadOnly)); STSYNC_CHECK(file.readAll() == content);
}

STSYNC_TEST(native_receive_worker_bad_hash_and_cancelled_partial_are_not_completed) {
    test_application(); QTemporaryDir root;
    const QByteArray content(64 * 1024, 'v');
    const auto request = receive_request(root.path(), content);
    {
        NativeReceiveWorker worker(request);
        STSYNC_CHECK(receive_wait([&] { return worker.snapshot().phase == NativeReceiveWorker::Phase::Ready; }));
        STSYNC_CHECK(worker.append(QByteArray(content.size(), '!')));
        STSYNC_CHECK(receive_wait([&] { return worker.snapshot().written_chunks == 1; }));
        STSYNC_CHECK(worker.finish());
        STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
        STSYNC_CHECK(worker.snapshot().phase == NativeReceiveWorker::Phase::Failed);
        STSYNC_CHECK(!QFile::exists(worker.snapshot().path));
    }
    {
        NativeReceiveWorker worker(request);
        STSYNC_CHECK(receive_wait([&] { return worker.snapshot().phase == NativeReceiveWorker::Phase::Ready; }));
        STSYNC_CHECK(worker.append(content.left(1024)));
        worker.cancel();
        STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
        STSYNC_CHECK(worker.snapshot().phase == NativeReceiveWorker::Phase::Cancelled);
        STSYNC_CHECK(!QFile::exists(worker.snapshot().path));
    }
    NativeReceiveWorker worker(request);
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().phase == NativeReceiveWorker::Phase::Ready; }));
    STSYNC_CHECK(worker.snapshot().bytes == 0);
    STSYNC_CHECK(worker.append(content));
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().written_chunks == 1; }));
    STSYNC_CHECK(worker.finish());
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
    STSYNC_CHECK(worker.snapshot().phase == NativeReceiveWorker::Phase::Complete);
}

STSYNC_TEST(native_receive_cancel_checked_each_chunk_and_never_trusts_receipt) {
    test_application(); QTemporaryDir root;
    const QByteArray content(2 * 1024 * 1024, 'k');
    const auto request = receive_request(root.path(), content);
    const auto path = receive_seed(request, content);
    const auto receipt_path = QFileInfo(path).absolutePath() + "/task.json";
    QByteArray receipt;
    { QFile file(receipt_path); STSYNC_CHECK(file.open(QIODevice::ReadOnly)); receipt = file.readAll(); }
    {
        NativeReceive receive; QString error; quint64 checked = 0;
        STSYNC_CHECK(!receive.begin(request.space, request.peer, request.mapping, request.root,
            request.entry, &error, [&] { return checked >= 256 * 1024; },
            [&](quint64 bytes, quint64) { checked = bytes; }));
        STSYNC_CHECK(checked == 256 * 1024 && !receive.complete());
    }
    { QFile file(receipt_path); STSYNC_CHECK(file.open(QIODevice::ReadOnly)); STSYNC_CHECK(file.readAll() == receipt); }
    { QFile file(path); STSYNC_CHECK(file.open(QIODevice::WriteOnly)); STSYNC_CHECK(file.write(QByteArray(content.size(), '!')) == content.size()); }
    NativeReceiveWorker worker(request);
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().phase == NativeReceiveWorker::Phase::Ready; }));
    STSYNC_CHECK(!worker.snapshot().drained && worker.snapshot().bytes == 0);
    worker.cancel(); STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
    QFile preserved(path); STSYNC_CHECK(preserved.open(QIODevice::ReadOnly));
    STSYNC_CHECK(preserved.readAll() == QByteArray(content.size(), '!'));
}

STSYNC_TEST(native_receive_worker_zero_size_and_invalid_destination) {
    test_application(); QTemporaryDir root;
    const auto request = receive_request(root.path(), {});
    NativeReceiveWorker worker(request);
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().phase == NativeReceiveWorker::Phase::Ready; }));
    STSYNC_CHECK(!worker.append({})); STSYNC_CHECK(worker.finish());
    STSYNC_CHECK(receive_wait([&] { return worker.snapshot().drained; }));
    STSYNC_CHECK(worker.snapshot().phase == NativeReceiveWorker::Phase::Complete);
    STSYNC_CHECK(QFileInfo(worker.snapshot().path).size() == 0);
    auto invalid = request; invalid.entry.path = "../outside";
    NativeReceiveWorker rejected(invalid);
    STSYNC_CHECK(receive_wait([&] { return rejected.snapshot().drained; }));
    STSYNC_CHECK(rejected.snapshot().phase == NativeReceiveWorker::Phase::Failed);
    invalid = request; invalid.space = root.path()+"/missing";
    NativeReceiveWorker missing(invalid);
    STSYNC_CHECK(receive_wait([&] { return missing.snapshot().drained; }));
    STSYNC_CHECK(missing.snapshot().phase == NativeReceiveWorker::Phase::Failed);
}

namespace {
class CaptureCompletionFixture final : public ProcessHandle {
public:
    int force_calls{0};
    mutable int exit_reads{0};
    bool acknowledge_stop{false};
    explicit CaptureCompletionFixture(RunRecordIdentity identity) { m_child.identity = std::move(identity); }
    bool is_running() override { return true; }
    int exit_code() const override { ++exit_reads; return 0; }
    bool request_stop(std::uint32_t) override { return false; }
    bool force_stop() override { ++force_calls; return acknowledge_stop; }
};
}

STSYNC_TEST(process_capture_unknown_exit_never_reports_success_or_signals) {
    auto identity = current_process_identity();
    identity.platform = "unsupported-capture-fixture";
    CaptureCompletionFixture process(identity);
    const auto result = process.wait_for_completion(0);
    STSYNC_CHECK(result.started && !result.ok());
    STSYNC_CHECK_EQ(result.exit_code, -1);
    STSYNC_CHECK(result.failure.find("无法确认") != std::string::npos);
    STSYNC_CHECK_EQ(process.force_calls, 0);
    STSYNC_CHECK_EQ(process.exit_reads, 0);
}

STSYNC_TEST(process_capture_timeout_failed_stop_never_claims_exit) {
    CaptureCompletionFixture process(current_process_identity());
    const auto result = process.wait_for_completion(0);
    STSYNC_CHECK(result.started && result.timed_out && !result.ok());
    STSYNC_CHECK_EQ(result.exit_code, -1);
    STSYNC_CHECK(result.failure.find("可能仍在运行") != std::string::npos);
    STSYNC_CHECK_EQ(process.force_calls, 1);
    STSYNC_CHECK_EQ(process.exit_reads, 0);
}

STSYNC_TEST(process_capture_stop_acknowledgement_requires_independent_exit_proof) {
    CaptureCompletionFixture process(current_process_identity());
    process.acknowledge_stop = true;
    const auto result = process.wait_for_completion(0);
    STSYNC_CHECK(result.started && result.timed_out && !result.ok());
    STSYNC_CHECK_EQ(result.exit_code, -1);
    STSYNC_CHECK(result.failure.find("返回成功，但无法确认") != std::string::npos);
    STSYNC_CHECK_EQ(process.force_calls, 1);
    STSYNC_CHECK_EQ(process.exit_reads, 0);
}

STSYNC_TEST(process_capture_proven_exit_reports_code_without_stop_request) {
    auto identity = current_process_identity();
    ++identity.creation_time_ticks;
    CaptureCompletionFixture process(identity);
    const auto result = process.wait_for_completion(0);
    STSYNC_CHECK(result.ok() && !result.timed_out && result.failure.empty());
    STSYNC_CHECK_EQ(result.exit_code, 0);
    STSYNC_CHECK_EQ(process.force_calls, 0);
    STSYNC_CHECK_EQ(process.exit_reads, 1);
}
