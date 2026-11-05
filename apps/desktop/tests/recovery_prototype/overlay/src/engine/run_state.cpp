// Run state: user intent, launch generation and process identity.
//
// The decision part of this file is pure: reconcile_run(), next_generation()
// and apply_intent() only transform their arguments, which keeps the rules
// testable without a window or a real process. The identity helpers at the end
// read the operating system, and they are the only platform dependent part.
//
// Identity rule: a process is identified by its identifier together with the
// creation time of that process. An identifier alone is not stable, because
// Windows reuses it after the process exited; the creation time of the new
// process differs, so a stale receipt can never address it.

#include "engine/run_state.hpp"

#include <cstdio>
#include <ctime>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "stsync/core/sha256.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <unistd.h>

#include <fstream>
#include <sstream>
#endif

namespace stsync::desktop {

namespace {

#if defined(_WIN32)
constexpr const char* kPlatformId = "windows";
#elif defined(__APPLE__)
constexpr const char* kPlatformId = "macos";
#else
constexpr const char* kPlatformId = "linux";
#endif

// The stored 64 bit counters are compared with the current intent, so they use
// the same decimal form on every platform.
constexpr std::size_t kCommandLineDigestChars = 16;

std::string now_utc_iso8601() {
    const std::time_t seconds = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    if (gmtime_s(&utc, &seconds) != 0) {
        return {};
    }
#else
    if (gmtime_r(&seconds, &utc) == nullptr) {
        return {};
    }
#endif
    char text[32] = {};
    if (std::strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) return {};
    return std::string(text);
}

// Canonical UTC strings compare chronologically only after strict calendar
// validation. Reject normalization (for example February 30), offsets, fractions
// and leap-second guesses rather than manufacturing stop evidence.
bool valid_run_timestamp(std::string_view text) {
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':' || text[19] != 'Z') return false;
    const auto number = [text](std::size_t offset, std::size_t length) {
        int value = 0;
        for (std::size_t index = 0; index < length; ++index) {
            const char digit = text[offset + index];
            if (digit < '0' || digit > '9') return -1;
            value = value * 10 + (digit - '0');
        }
        return value;
    };
    const int year = number(0, 4);
    const int month = number(5, 2);
    const int day = number(8, 2);
    const int hour = number(11, 2);
    const int minute = number(14, 2);
    const int second = number(17, 2);
    if (year < 1 || month < 1 || month > 12 || day < 1 || hour < 0 || hour > 23 ||
        minute < 0 || minute > 59 || second < 0 || second > 59) return false;
    constexpr int month_days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int last_day = month_days[month - 1] + (month == 2 && leap ? 1 : 0);
    return day <= last_day;
}

// The digest covers exactly the command line the operating system received. An
// unknown command line stays empty instead of pretending to be a value.
std::string digest_of_command_line(std::string_view command_line) {
    if (command_line.empty()) {
        return {};
    }
    const std::string hex = core::sha256_hex(command_line);
    if (hex.size() <= kCommandLineDigestChars) {
        return hex;
    }
    return hex.substr(0, kCommandLineDigestChars);
}

bool platform_matches(const std::string& recorded) {
    return recorded.empty() || recorded == kPlatformId;
}

#if defined(_WIN32)

std::uint64_t filetime_ticks(const FILETIME& time) {
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return static_cast<std::uint64_t>(value.QuadPart);
}

std::string to_utf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::string executable_of_process(HANDLE process) {
    std::wstring buffer(32768, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size());
    if (QueryFullProcessImageNameW(process, 0, buffer.data(), &size) == 0) {
        return {};
    }
    buffer.resize(size);
    return to_utf8(buffer);
}

#elif defined(__linux__)

// Linux reports the start time of a process as field 22 of /proc/<pid>/stat,
// counted in clock ticks since boot. It plays the same role as the Windows
// creation time: two different processes that reused an identifier differ here.
std::string read_file(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

std::uint64_t linux_start_time_ticks(std::uint32_t pid) {
    const std::string stat = read_file("/proc/" + std::to_string(pid) + "/stat");
    if (stat.empty()) {
        return 0;
    }
    const std::size_t close = stat.rfind(')');
    if (close == std::string::npos) {
        return 0;
    }
    std::istringstream fields(stat.substr(close + 1));
    std::string token;
    int index = 3;  // the field after the state character is field 4
    while (fields >> token) {
        if (index == 22) {
            try {
                return static_cast<std::uint64_t>(std::stoull(token));
            } catch (...) {
                return 0;
            }
        }
        ++index;
    }
    return 0;
}

std::string linux_executable(std::uint32_t pid) {
    std::string target = read_file("/proc/" + std::to_string(pid) + "/cmdline");
    if (target.empty()) {
        return {};
    }
    const std::size_t end = target.find('\0');
    if (end != std::string::npos) {
        target.resize(end);
    }
    return target;
}

#endif

}  // namespace

const char* to_string(RunIntent intent) {
    switch (intent) {
        case RunIntent::kStopped:
            return "stopped";
        case RunIntent::kRunning:
            return "running";
    }
    return "stopped";
}

std::optional<RunIntent> parse_run_intent(std::string_view text) {
    if (text == "stopped") {
        return RunIntent::kStopped;
    }
    if (text == "running") {
        return RunIntent::kRunning;
    }
    return std::nullopt;
}

bool RunRecordIdentity::operator==(const RunRecordIdentity& other) const {
    // Only the identifier and the creation time decide identity. The command
    // line digest and the executable record what ran, but the command line of an
    // arbitrary process cannot always be read back, so they never make a live
    // process look unknown.
    return pid == other.pid && creation_time_ticks == other.creation_time_ticks &&
           platform == other.platform;
}

const char* to_string(RunReconcileAction action) {
    switch (action) {
        case RunReconcileAction::kStartFresh:
            return "start_fresh";
        case RunReconcileAction::kAdoptLive:
            return "adopt_live";
        case RunReconcileAction::kExternalLive:
            return "external_live";
        case RunReconcileAction::kStayStopped:
            return "stay_stopped";
        case RunReconcileAction::kStopStale:
            return "stop_stale";
        case RunReconcileAction::kRecordStale:
            return "record_stale";
    }
    return "stay_stopped";
}

ReconciledRun reconcile_run(const RunIntentState& intent, const std::optional<RunRecord>& record,
                            const RunObservation& observation) {
    ReconciledRun result;

    const bool has_record = record.has_value();
    const bool recorded_identity = has_record && record->process.present();
    // A receipt only counts as live when it carries an identity and the probe
    // found exactly that process.
    const bool recorded_live = recorded_identity && observation.recorded_process_live;

    result.process_is_managed = recorded_live;
    if (has_record) {
        result.record_matches_intent = record->intent_version == intent.intent_version;
        // A receipt is stale when the process it describes is gone, or when it
        // belongs to an intent version the user already replaced.
        result.record_is_stale = !recorded_live || !result.record_matches_intent;
    }

    if (recorded_live) {
        // Our own process is alive: adopt it when the user wants it running, and
        // hand it to the stop path when the user asked for a stop.
        result.action = intent.wants_running() ? RunReconcileAction::kAdoptLive
                                               : RunReconcileAction::kStopStale;
    } else if (intent.wants_running()) {
        if (observation.port_in_use) {
            // Nothing of ours runs, but the port is taken: refuse to take over a
            // program this application did not start.
            result.action = RunReconcileAction::kExternalLive;
            result.process_is_managed = false;
        } else {
            result.action = RunReconcileAction::kStartFresh;
        }
    } else if (has_record) {
        result.action = RunReconcileAction::kRecordStale;
    } else {
        result.action = RunReconcileAction::kStayStopped;
    }

    switch (result.action) {
        case RunReconcileAction::kStartFresh:
            result.detail = "实例未在运行，可以启动。";
            break;
        case RunReconcileAction::kAdoptLive:
            result.detail = "已找到本程序启动的实例，直接接管。";
            break;
        case RunReconcileAction::kExternalLive:
            result.detail = "端口已被本程序以外的进程占用，不会结束该进程。";
            break;
        case RunReconcileAction::kStayStopped:
            result.detail = "实例处于停止状态，没有需要处理的进程。";
            break;
        case RunReconcileAction::kStopStale:
            result.detail = "用户已要求停止，但实例进程仍在运行，需要停止。";
            break;
        case RunReconcileAction::kRecordStale:
            result.detail = "运行回执已失效，没有需要处理的进程。";
            break;
    }
    if (!observation.detail.empty()) {
        result.detail += " ";
        result.detail += observation.detail;
    }
    return result;
}

bool stopped_run_record_matches_intent(std::string_view expected_instance_id,
                                       const RunIntentState& intent, const RunRecord& record) {
    // The persisted counters are signed JSON int64 values. Reject wrapped
    // negatives and values that the record format cannot represent faithfully.
    constexpr auto max_counter = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (expected_instance_id.empty() || record.instance_id != expected_instance_id ||
        intent.intent != RunIntent::kStopped || record.generation == 0 ||
        record.generation != intent.last_generation || record.generation > max_counter ||
        record.intent_version == 0 || record.intent_version >= intent.intent_version ||
        intent.intent_version > max_counter || !record.process.present() ||
        record.process.creation_time_ticks == 0 || record.process.creation_time_ticks > max_counter ||
        record.process.platform.empty()) return false;
    return valid_run_timestamp(record.started_utc) && valid_run_timestamp(record.stopped_utc) &&
           valid_run_timestamp(intent.updated_utc) && record.stopped_utc >= record.started_utc &&
           intent.updated_utc >= record.started_utc;
}

std::uint64_t next_generation(const RunIntentState& intent, const std::optional<RunRecord>& record) {
    std::uint64_t highest = intent.last_generation;
    if (record.has_value() && record->generation > highest) {
        highest = record->generation;
    }
    return highest + 1;
}

RunIntentState apply_intent(RunIntentState state, RunIntent intent, bool manual) {
    const bool changed = state.intent != intent;
    state.intent = intent;
    if (manual || changed) {
        // A manual stop must outlive an automatic restart decision that was made
        // before it, and a fresh start replaces the previous intent, so both
        // advance the version.
        ++state.intent_version;
    }
    state.updated_utc = now_utc_iso8601();
    return state;
}

protocol::JsonValue run_intent_to_json(const RunIntentState& state) {
    protocol::JsonObject object;
    object.emplace_back("intent", protocol::JsonValue::string(to_string(state.intent)));
    protocol::set_int64(object, "intent_version",
                        static_cast<std::int64_t>(state.intent_version));
    protocol::set_int64(object, "last_generation",
                        static_cast<std::int64_t>(state.last_generation));
    object.emplace_back("updated_utc", protocol::JsonValue::string(state.updated_utc));
    return protocol::JsonValue::object(std::move(object));
}

std::optional<RunIntentState> run_intent_from_json(const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }
    const protocol::JsonValue* intent = value.find("intent");
    if (intent == nullptr || !intent->is_string()) {
        return std::nullopt;
    }
    const std::optional<RunIntent> parsed = parse_run_intent(intent->as_string());
    if (!parsed.has_value()) {
        return std::nullopt;
    }

    RunIntentState state;
    state.intent = *parsed;
    state.intent_version = static_cast<std::uint64_t>(
        protocol::json_int64(value.find("intent_version"), 0));
    state.last_generation = static_cast<std::uint64_t>(
        protocol::json_int64(value.find("last_generation"), 0));
    if (const protocol::JsonValue* updated = value.find("updated_utc");
        updated != nullptr && updated->is_string()) {
        state.updated_utc = std::string(updated->as_string());
    }
    return state;
}

protocol::JsonValue run_record_to_json(const RunRecord& record) {
    protocol::JsonObject process;
    process.emplace_back("pid", protocol::JsonValue::integer(record.process.pid));
    protocol::set_int64(process, "creation_time_ticks",
                        static_cast<std::int64_t>(record.process.creation_time_ticks));
    process.emplace_back("platform", protocol::JsonValue::string(record.process.platform));
    process.emplace_back("command_line_digest",
                         protocol::JsonValue::string(record.process.command_line_digest));
    process.emplace_back("executable", protocol::JsonValue::string(record.process.executable));

    protocol::JsonObject object;
    object.emplace_back("instance_id", protocol::JsonValue::string(record.instance_id));
    protocol::set_int64(object, "generation", static_cast<std::int64_t>(record.generation));
    object.emplace_back("process", protocol::JsonValue::object(std::move(process)));
    protocol::set_int64(object, "intent_version",
                        static_cast<std::int64_t>(record.intent_version));
    object.emplace_back("started_utc", protocol::JsonValue::string(record.started_utc));
    object.emplace_back("stopped_utc", protocol::JsonValue::string(record.stopped_utc));
    object.emplace_back("entry_relative_path",
                        protocol::JsonValue::string(record.entry_relative_path));
    object.emplace_back("working_directory", protocol::JsonValue::string(record.working_directory));
    object.emplace_back("port", protocol::JsonValue::integer(record.port));
    return protocol::JsonValue::object(std::move(object));
}

std::optional<RunRecord> run_record_from_json(const protocol::JsonValue& value) {
    if (!value.is_object()) {
        return std::nullopt;
    }
    const protocol::JsonValue* instance_id = value.find("instance_id");
    if (instance_id == nullptr || !instance_id->is_string() || instance_id->as_string().empty()) {
        return std::nullopt;
    }

    RunRecord record;
    record.instance_id = std::string(instance_id->as_string());
    record.generation =
        static_cast<std::uint64_t>(protocol::json_int64(value.find("generation"), 0));
    record.intent_version =
        static_cast<std::uint64_t>(protocol::json_int64(value.find("intent_version"), 0));
    if (const protocol::JsonValue* started = value.find("started_utc");
        started != nullptr && started->is_string()) {
        record.started_utc = std::string(started->as_string());
    }
    if (const protocol::JsonValue* stopped = value.find("stopped_utc");
        stopped != nullptr && stopped->is_string()) {
        record.stopped_utc = std::string(stopped->as_string());
    }
    if (const protocol::JsonValue* entry = value.find("entry_relative_path");
        entry != nullptr && entry->is_string()) {
        record.entry_relative_path = std::string(entry->as_string());
    }
    if (const protocol::JsonValue* directory = value.find("working_directory");
        directory != nullptr && directory->is_string()) {
        record.working_directory = std::string(directory->as_string());
    }
    if (const protocol::JsonValue* port = value.find("port"); port != nullptr && port->is_int()) {
        record.port = static_cast<std::uint16_t>(port->as_int(0) & 0xffff);
    }
    if (const protocol::JsonValue* process = value.find("process");
        process != nullptr && process->is_object()) {
        if (const protocol::JsonValue* pid = process->find("pid");
            pid != nullptr && pid->is_int()) {
            record.process.pid = static_cast<std::uint32_t>(pid->as_int(0));
        }
        record.process.creation_time_ticks = static_cast<std::uint64_t>(
            protocol::json_int64(process->find("creation_time_ticks"), 0));
        if (const protocol::JsonValue* platform = process->find("platform");
            platform != nullptr && platform->is_string()) {
            record.process.platform = std::string(platform->as_string());
        }
        if (const protocol::JsonValue* digest = process->find("command_line_digest");
            digest != nullptr && digest->is_string()) {
            record.process.command_line_digest = std::string(digest->as_string());
        }
        if (const protocol::JsonValue* executable = process->find("executable");
            executable != nullptr && executable->is_string()) {
            record.process.executable = std::string(executable->as_string());
        }
    }
    return record;
}

bool process_identity_live(const RunRecordIdentity& identity) {
    if (!identity.present() || !platform_matches(identity.platform)) {
        return false;
    }
    const RunRecordIdentity current = process_identity_of(identity.pid);
    if (!current.present()) {
        return false;
    }
    // The same identifier with a different creation time is a different process.
    return current.creation_time_ticks == identity.creation_time_ticks;
}

RunRecordIdentity current_process_identity() {
    RunRecordIdentity identity;
#if defined(_WIN32)
    const std::uint32_t pid = static_cast<std::uint32_t>(GetCurrentProcessId());
    identity = process_identity_of(pid);
    if (!identity.present()) {
        return identity;
    }
    identity.command_line_digest = digest_of_command_line(to_utf8(GetCommandLineW()));
#elif defined(__linux__)
    const std::uint32_t pid = static_cast<std::uint32_t>(getpid());
    identity = process_identity_of(pid);
    identity.command_line_digest = digest_of_command_line(read_file("/proc/self/cmdline"));
#endif
    return identity;
}

RunRecordIdentity process_identity_of(std::uint32_t pid) {
    RunRecordIdentity identity;
    if (pid == 0) {
        return identity;
    }
#if defined(_WIN32)
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (process == nullptr) {
        return identity;
    }
    FILETIME creation{};
    FILETIME exit{};
    FILETIME kernel{};
    FILETIME user{};
    const bool queried = GetProcessTimes(process, &creation, &exit, &kernel, &user) != 0;
    const bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    if (!queried || !alive) {
        CloseHandle(process);
        return identity;
    }
    identity.pid = pid;
    identity.creation_time_ticks = filetime_ticks(creation);
    identity.platform = kPlatformId;
    identity.executable = executable_of_process(process);
    CloseHandle(process);
#elif defined(__linux__)
    const std::uint64_t start_ticks = linux_start_time_ticks(pid);
    if (start_ticks == 0) {
        return identity;
    }
    identity.pid = pid;
    identity.creation_time_ticks = start_ticks;
    identity.platform = kPlatformId;
    identity.executable = linux_executable(pid);
#else
    // Other platforms report no identity yet; a caller must not treat an empty
    // identity as a live process.
    (void)pid;
#endif
    return identity;
}

}  // namespace stsync::desktop
