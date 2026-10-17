// DG3 acceptance runner: the end-to-end evidence of the P3 sync core.
//
// The run builds two real directories per scenario below a dedicated run
// directory, drives the same engine the application uses and reports every
// checked item line by line:
//
//   collect_manifest            both ends observe real files
//   build_sync_session          the shared core judges the three states
//   decide / suggest_renamed_target   a human resolves a conflict
//   verify_preview              a changed file is detected after the preview
//   plan_execution / execute_plan     the plan is applied to the two ends
//   transaction journal + recover_transaction   an interrupted run is recovered
//   record_execution + BaselineStore      the consensus is persisted and reloaded
//
// A must-pass item prints a [通过]/[失败] line; the run exits non-zero when any
// must-pass item failed, so a broken scenario cannot pass unnoticed. The
// conclusion fingerprint covers the ordered statuses only, so two runs over the
// same input agree even when timestamps and paths differ.
//
// Usage:
//   stsync_dg3_acceptance [--work <directory>] [--keep] [--verbose] [--help]
//
//   --work     run directory, default <repo>/build/evidence/dg3-<stamp>
//   --keep     keep the run directory after a successful run (a failing run is
//              always kept, so the evidence of the failing scenario survives)
//   --verbose  print the evidence lines of passing items too
//   --help     print this usage
//
// Every relative path is UTF-8 with '/' separators; every conversion to a
// filesystem path goes through path_from_utf8 / path_to_utf8.

#include "dg3_acceptance.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "engine/baseline_store.hpp"
#include "engine/executor.hpp"
#include "engine/manifest.hpp"
#include "engine/sync_session.hpp"
#include "engine/toolchain.hpp"
#include "engine/transaction.hpp"
#include "stsync/core/content.hpp"
#include "stsync/core/judgement.hpp"
#include "stsync/core/plan.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/sync_mapping.hpp"

#if defined(_WIN32)
// windows.h defines min/max as macros, which would break std::min/std::max here.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace stsync::desktop {
namespace {

using core::Baseline;
using core::BaselineEntry;
using core::ContentDigest;
using core::ContentId;
using core::DecisionChoice;
using core::EntrySnapshot;
using core::EntryState;
using core::JudgeOptions;
using core::MappingRange;
using core::PathRules;
using core::PlanEntry;
using core::SyncAction;
using core::SyncPlan;

// ---------------------------------------------------------------------------
// Fixed identity of the acceptance mapping
// ---------------------------------------------------------------------------

// One mapping between the two ends. Both relative roots are empty, so the
// mapping root is the material space root itself and every relative path in the
// scenarios is directly comparable.
constexpr const char* kMappingId = "dg3-mapping";
constexpr const char* kDevicePair = "dg3-pc|dg3-phone";

// A fixed UTC stamp so the report never depends on the wall clock.
constexpr const char* kAppliedUtc = "2026-01-01T00:00:00Z";

// The two ends live below one material space root; the sync metadata of that
// material space is <space>/.stsync, which no mapping contains.
constexpr const char* kSpaceName = "资料空间";
constexpr const char* kLocalEndName = "电脑端";
constexpr const char* kRemoteEndName = "手机端";
constexpr const char* kMetadataName = ".stsync";

// ---------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------

class Report {
public:
    void raw(const std::string& line) { m_body << line << "\n"; }

    void section(const std::string& title) { m_body << "\n== " << title << " ==\n"; }

    // A must-pass check: the DG3 gate depends on it.
    void required(const std::string& id, const std::string& title, bool passed,
                  const std::vector<std::string>& evidence) {
        ++m_required_total;
        if (passed) {
            ++m_required_passed;
        } else {
            ++m_required_failed;
        }
        m_body << "[" << id << "][必过][" << (passed ? "通过" : "失败") << "] " << title << "\n";
        for (const std::string& line : evidence) {
            m_body << "    " << line << "\n";
        }
        m_conclusions.push_back(id + "|required|" + (passed ? "pass" : "fail"));
    }

    // A recorded observation: it is reported and fingerprinted, but it does not
    // gate the run.
    void record(const std::string& id, const std::string& title, bool as_expected,
                const std::vector<std::string>& evidence) {
        ++m_record_total;
        if (as_expected) {
            ++m_record_expected;
        } else {
            ++m_record_notable;
        }
        m_body << "[" << id << "][记录][" << (as_expected ? "符合预期" : "注意") << "] " << title
               << "\n";
        for (const std::string& line : evidence) {
            m_body << "    " << line << "\n";
        }
        m_conclusions.push_back(id + "|record|" + (as_expected ? "expected" : "notable"));
    }

    std::size_t required_passed() const { return m_required_passed; }
    std::size_t required_failed() const { return m_required_failed; }
    std::size_t record_notable() const { return m_record_notable; }
    std::size_t conclusions() const { return m_conclusions.size(); }

    // Digest over the ordered conclusion statuses only: two runs over the same
    // input agree even when timestamps inside the evidence differ.
    std::string fingerprint() const {
        std::string text;
        for (const std::string& line : m_conclusions) {
            text += line;
            text += "\n";
        }
        return core::sha256_hex(text);
    }

    std::string text() const {
        std::ostringstream stream;
        stream << m_body.str();
        stream << "\n== 合计 ==\n";
        stream << "必过项：" << m_required_total << "，通过 " << m_required_passed << "，失败 "
               << m_required_failed << "。\n";
        stream << "仅记录项：" << m_record_total << "，符合预期 " << m_record_expected << "，注意 "
               << m_record_notable << "。\n";
        stream << "结论指纹=" << fingerprint() << "\n";
        stream << "结论=" << (m_required_failed == 0 ? "DG3 通过" : "DG3 未通过") << "\n";
        return stream.str();
    }

private:
    std::ostringstream m_body;
    std::vector<std::string> m_conclusions;
    std::size_t m_required_total{0};
    std::size_t m_required_passed{0};
    std::size_t m_required_failed{0};
    std::size_t m_record_total{0};
    std::size_t m_record_expected{0};
    std::size_t m_record_notable{0};
};

using ScenarioBody = std::function<void()>;

// The result of one checked item. `gates` decides whether a failure stops the
// run (a must-pass item) or is only reported (a recorded observation).
struct ScenarioResult {
    std::vector<std::string> evidence;
    bool passed{true};
};

struct ScenarioRun {
    std::string id;
    std::string title;
    ScenarioBody body;
    bool gates{true};
};

// The current item and its result: a failed check throws, so the failing
// scenario stops at its first broken step and the report keeps the evidence
// collected up to that point.
ScenarioResult* g_result = nullptr;
const char* g_current_id = "DG3-0";

[[noreturn]] void scenario_fail() {
    throw std::runtime_error(std::string("场景失败于 ") + g_current_id);
}

void check(bool condition, std::vector<std::string>& evidence, const std::string& detail) {
    evidence.push_back(std::string(condition ? "  ok  " : "  FAIL") + " " + detail);
    if (!condition) {
        g_result->passed = false;
        scenario_fail();
    }
}

void run_scenario(Report& report, const ScenarioRun& run) {
    ScenarioResult result;
    g_result = &result;
    g_current_id = run.id.c_str();
    try {
        run.body();
    } catch (const std::exception& error) {
        result.evidence.push_back(std::string("异常：") + error.what());
        result.passed = false;
    } catch (...) {
        result.evidence.push_back("异常：未知异常");
        result.passed = false;
    }
    g_result = nullptr;
    if (run.gates) {
        report.required(run.id, run.title, result.passed, result.evidence);
    } else {
        report.record(run.id, run.title, result.passed, result.evidence);
    }
}

// ---------------------------------------------------------------------------
// Filesystem helpers
// ---------------------------------------------------------------------------

bool write_text(const fs::path& file, const std::string& text) {
    std::error_code code;
    if (!file.parent_path().empty()) {
        fs::create_directories(file.parent_path(), code);
        code.clear();
    }
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.flush();
    return static_cast<bool>(stream);
}

bool write_file(const std::string& root, const std::string& relative, const std::string& text) {
    return write_text(path_from_utf8(root) / path_from_utf8(relative), text);
}

bool file_exists(const std::string& root, const std::string& relative) {
    std::error_code code;
    return fs::is_regular_file(path_from_utf8(root) / path_from_utf8(relative), code);
}

bool is_regular(const fs::path& file) {
    std::error_code code;
    return fs::is_regular_file(file, code);
}

// `fs::exists` is always written qualified: an unqualified helper with that name
// would be ambiguous against the std::filesystem overload found by ADL.
bool path_exists(const fs::path& path) {
    std::error_code code;
    return fs::exists(path, code);
}

std::optional<std::string> read_path(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return std::nullopt;
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    if (stream.bad()) {
        return std::nullopt;
    }
    return buffer.str();
}

std::optional<std::string> read_file(const std::string& root, const std::string& relative) {
    return read_path(path_from_utf8(root) / path_from_utf8(relative));
}

bool remove_file(const std::string& root, const std::string& relative) {
    std::error_code code;
    const fs::path target = path_from_utf8(root) / path_from_utf8(relative);
    const bool removed = fs::remove(target, code);
    return !code && removed;
}

// Sorted relative paths of every regular file below one end.
std::vector<std::string> list_files(const std::string& root) {
    std::vector<std::string> paths;
    std::error_code code;
    const fs::path base = path_from_utf8(root);
    if (!fs::is_directory(base, code)) {
        return paths;
    }
    for (fs::recursive_directory_iterator iterator(base, code), end; iterator != end;
         iterator.increment(code)) {
        if (code) {
            break;
        }
        std::error_code status_code;
        if (!iterator->is_regular_file(status_code) || status_code) {
            continue;
        }
        std::error_code relative_code;
        const fs::path relative = fs::relative(iterator->path(), base, relative_code);
        if (relative_code) {
            continue;
        }
        std::string text = path_to_utf8(relative);
        std::replace(text.begin(), text.end(), '\\', '/');
        paths.push_back(text);
    }
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    return paths;
}

bool has_file(const std::vector<std::string>& paths, const std::string& relative) {
    return std::find(paths.begin(), paths.end(), relative) != paths.end();
}

std::string digest_of_text(const std::string& text) { return core::sha256_hex(text); }

// The manifest keeps the bare lowercase digest; a qualified "sha256:<hex>"
// spelling is accepted too so a comparison always compares digests.
std::string bare_digest(std::string digest) {
    const std::string prefix = "sha256:";
    if (digest.size() > prefix.size() && digest.compare(0, prefix.size(), prefix) == 0) {
        digest = digest.substr(prefix.size());
    }
    return digest;
}

std::string normalize_slashes(std::string text) {
    std::replace(text.begin(), text.end(), '\\', '/');
    return text;
}

// True when `path` equals `root` or sits below it (both '/'-separated).
bool path_under(std::string_view path, std::string_view root) {
    if (root.empty()) {
        return true;
    }
    if (path == root) {
        return true;
    }
    return path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
           path[root.size()] == '/';
}

std::string join_text(const std::vector<std::string>& values, const std::string& separator) {
    std::string text;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index != 0) {
            text += separator;
        }
        text += values[index];
    }
    return text;
}

std::string quote(const std::string& text) { return "\"" + text + "\""; }

bool same_string_set(std::vector<std::string> left, std::vector<std::string> right) {
    std::sort(left.begin(), left.end());
    std::sort(right.begin(), right.end());
    return left == right;
}

// ---------------------------------------------------------------------------
// Engine helpers
// ---------------------------------------------------------------------------

MappingRange mapping_range() {
    MappingRange range;
    range.mapping_id = kMappingId;
    range.source_relative.clear();
    range.target_relative.clear();
    range.enabled = true;
    return range;
}

// Manifest of one end. The mapping range carries no exclusions, so this is the
// plain walk of the end's directory with the default exclusion rules applied.
Manifest manifest_of(const std::string& root, const ManifestScanLimits& limits = {},
                     const ManifestProgressFn& progress = {}, const ScanCancelFn& cancelled = {}) {
    return collect_mapping_manifest(mapping_range(), root, {}, PathRules::windows(), limits, progress,
                                    cancelled);
}

// The exact set of files the scan reports below one end, with the digest it
// observed for each. Every comparison of "the content of both ends" goes through
// this instead of a raw directory walk, so a directory the scan excludes
// (node_modules, .git and the like) can never be mistaken for a lost file.
std::map<std::string, std::string> manifest_digests(const std::string& root) {
    std::map<std::string, std::string> digests;
    for (const ManifestEntry& entry : manifest_of(root).entries) {
        digests[entry.path] = bare_digest(entry.digest);
    }
    return digests;
}

// True when the manifest carries exactly the listed relative paths.
bool manifest_paths_equal(const Manifest& manifest, const std::vector<std::string>& expected,
                          std::vector<std::string>* actual) {
    std::vector<std::string> paths;
    paths.reserve(manifest.entries.size());
    for (const ManifestEntry& entry : manifest.entries) {
        paths.push_back(entry.path);
    }
    std::sort(paths.begin(), paths.end());
    if (actual != nullptr) {
        *actual = paths;
    }
    return paths == expected;
}

Baseline empty_baseline() {
    Baseline baseline;
    baseline.mapping_id = kMappingId;
    baseline.device_pair = kDevicePair;
    baseline.revision = 0;
    return baseline;
}

// The confirmed common history the scenarios assume: relative path -> literal
// content, turned into the baseline entries the core reads.
Baseline baseline_from_content(const std::map<std::string, std::string>& content) {
    Baseline baseline = empty_baseline();
    baseline.revision = 1;
    for (const auto& item : content) {
        BaselineEntry entry;
        entry.state = EntryState::kPresent;
        entry.content.size_bytes = item.second.size();
        entry.content.digest = ContentDigest::from_bytes(item.second);
        entry.last_task_id = "dg3-baseline";
        baseline.entries[item.first] = entry;
    }
    return baseline;
}

std::optional<BaselineEntry> baseline_entry(const Baseline& baseline, const std::string& relative) {
    const BaselineEntry* found = baseline.find(relative);
    if (found == nullptr) {
        return std::nullopt;
    }
    return *found;
}

SyncSessionOptions session_options() {
    SyncSessionOptions options;
    options.judge = JudgeOptions{};
    options.plan = core::PlanOptions{};
    options.target_rules = PathRules::windows();
    options.block_on_path_advisories = false;
    return options;
}

const SyncItem* item_of(const SyncSession& session, const std::string& relative) {
    return session.find(relative);
}

const PlanEntry* entry_of(const SyncPlan& plan, const std::string& relative) {
    for (const PlanEntry& entry : plan.entries) {
        if (entry.path == relative) {
            return &entry;
        }
    }
    return nullptr;
}

const ExecuteOp* op_of(const ExecutePlan& plan, const std::string& relative) {
    for (const ExecuteOp& op : plan.ops) {
        if (op.path == relative) {
            return &op;
        }
    }
    return nullptr;
}

std::vector<std::string> op_paths(const ExecutePlan& plan, ExecuteOpKind kind) {
    std::vector<std::string> paths;
    for (const ExecuteOp& op : plan.ops) {
        if (op.kind == kind) {
            paths.push_back(op.path);
        }
    }
    return paths;
}

std::string describe_action(SyncAction action) { return core::to_string(action); }

std::string describe_change(core::ChangeKind change) { return core::to_string(change); }

std::string describe_choice(DecisionChoice choice) { return core::to_string(choice); }

std::string describe_op(ExecuteOpKind kind) { return to_string(kind); }

std::string describe_failure(ExecuteFailure failure) { return to_string(failure); }

// One end of the acceptance run and the material space around it. `local_root`
// is the end that runs the sync and `remote_root` is the peer.
struct Scenario {
    fs::path directory;
    std::string space_root;
    std::string local_root;
    std::string remote_root;
    std::string metadata_root;
    std::string name;

    std::string display() const { return path_to_utf8(directory); }

    // The same material space with the two ends exchanged.
    Scenario swapped() const {
        Scenario other = *this;
        other.local_root = remote_root;
        other.remote_root = local_root;
        other.name = name + "-swapped";
        return other;
    }
};

Scenario make_scenario(const fs::path& work_directory, const std::string& name) {
    Scenario scenario;
    scenario.name = name;
    scenario.directory = work_directory / path_from_utf8(name);
    std::error_code code;
    fs::create_directories(scenario.directory, code);
    const fs::path space = scenario.directory / path_from_utf8(kSpaceName);
    // Every stored path is '/'-separated: path_to_utf8 keeps the platform
    // separator, while the layout checks compare '/'-separated prefixes.
    scenario.space_root = normalize_slashes(path_to_utf8(space));
    scenario.local_root = normalize_slashes(path_to_utf8(space / path_from_utf8(kLocalEndName)));
    scenario.remote_root = normalize_slashes(path_to_utf8(space / path_from_utf8(kRemoteEndName)));
    scenario.metadata_root = normalize_slashes(path_to_utf8(space / path_from_utf8(kMetadataName)));
    fs::create_directories(path_from_utf8(scenario.local_root), code);
    fs::create_directories(path_from_utf8(scenario.remote_root), code);
    return scenario;
}

// Builds the preview for one scenario. The local end runs the sync, the remote
// end is the peer.
SyncSession build_session(const Scenario& scenario, const Baseline& baseline) {
    const Manifest local = manifest_of(scenario.local_root);
    const Manifest remote = manifest_of(scenario.remote_root);
    return build_sync_session(kMappingId, kDevicePair, baseline, local, remote, scenario.remote_root,
                              session_options());
}

// The operation list of one session against the peer directory.
ExecutePlan build_execution(const SyncSession& session, const std::string& task_id) {
    return plan_execution(session, task_id, session.source_root, session.target_root);
}

// Plans are applied in a deterministic order: copies before deletions, then by
// path. The engine's own order groups the same way, which makes a cancellation
// scenario depend on an implementation detail unless the tool fixes it here.
void order_operations(ExecutePlan& plan) {
    const auto rank = [](ExecuteOpKind kind) {
        switch (kind) {
            case ExecuteOpKind::kCopy:
                return 0;
            case ExecuteOpKind::kDelete:
                return 1;
            case ExecuteOpKind::kConfirm:
                return 2;
            case ExecuteOpKind::kSkip:
                return 3;
            case ExecuteOpKind::kNone:
                return 4;
        }
        return 5;
    };
    std::stable_sort(plan.ops.begin(), plan.ops.end(),
                     [&rank](const ExecuteOp& left, const ExecuteOp& right) {
                         if (rank(left.kind) != rank(right.kind)) {
                             return rank(left.kind) < rank(right.kind);
                         }
                         return left.path < right.path;
                     });
}

ExecutePlan ordered_copy(const ExecutePlan& plan) {
    ExecutePlan copy = plan;
    order_operations(copy);
    return copy;
}

// Moves one path to the front of the operation list, so a cancellation point is
// a property of the run and not of the order the plan happened to have.
ExecutePlan with_first(const ExecutePlan& plan, const std::string& path) {
    ExecutePlan copy = ordered_copy(plan);
    std::stable_partition(copy.ops.begin(), copy.ops.end(),
                          [&path](const ExecuteOp& op) { return op.path == path; });
    return copy;
}

ExecuteOutcome run_execution(const ExecutePlan& plan, const std::string& space_root,
                             bool dry_run = false, const ScanCancelFn& cancelled = {},
                             const ExecuteProgressFn& progress = {}) {
    ExecuteOptions options;
    options.limits = ExecutorLimits{};
    options.dry_run = dry_run;
    options.generation = 1;
    const ExecutePlan ordered = ordered_copy(plan);
    return execute_plan(ordered, path_from_utf8(space_root), options, progress, cancelled);
}

// Applies a plan in exactly the order it already carries. A caller that fixed the
// order itself (the cancellation scenario) uses this, because run_execution sorts
// the operations again and would undo that fix.
ExecuteOutcome run_execution_as_given(const ExecutePlan& plan, const std::string& space_root,
                                      const ScanCancelFn& cancelled = {},
                                      const ExecuteProgressFn& progress = {}) {
    ExecuteOptions options;
    options.limits = ExecutorLimits{};
    options.dry_run = false;
    options.generation = 1;
    return execute_plan(plan, path_from_utf8(space_root), options, progress, cancelled);
}

// Everything below <space>/.stsync, as relative-to-metadata '/'-separated paths.
std::vector<std::string> metadata_files(const Scenario& scenario) {
    return list_files(scenario.metadata_root);
}

// The block every scenario ends with: the sync metadata must sit under
// <space>/.stsync and never inside a mapping, and the journal must be there too.
void check_space_layout(const Scenario& scenario, const ExecuteOutcome& outcome,
                        std::vector<std::string>& evidence) {
    const std::string metadata = normalize_slashes(scenario.metadata_root);
    check(path_under(metadata, scenario.space_root), evidence,
          "同步元数据目录位于资料空间内：" + metadata);
    check(!path_under(metadata, scenario.local_root), evidence, "同步元数据不在本端映射目录内");
    check(!path_under(metadata, scenario.remote_root), evidence, "同步元数据不在对端映射目录内");
    if (!outcome.journal.empty()) {
        const std::string journal = normalize_slashes(outcome.journal);
        check(path_under(journal, metadata), evidence,
              "事务日志位于 <space>/.stsync 下：" + journal);
    }
    const std::vector<std::string> metadata_paths = metadata_files(scenario);
    check(!metadata_paths.empty(), evidence,
          "资料空间存在同步元数据文件 " + std::to_string(metadata_paths.size()) + " 个：" +
              join_text(metadata_paths, ","));
}

// The state both ends have to reach when the whole session runs: each end holds
// the union of what both ends observed before, with the local content winning
// where both had the same path (otherwise the path would be a conflict).
struct UnionExpectation {
    std::map<std::string, std::string> both_ends;
    std::vector<std::string> expect_copied;  // paths that had to travel
};

UnionExpectation union_expectation(const Scenario& scenario) {
    UnionExpectation expectation;
    const std::map<std::string, std::string> local = manifest_digests(scenario.local_root);
    const std::map<std::string, std::string> remote = manifest_digests(scenario.remote_root);
    expectation.both_ends = remote;
    for (const auto& item : local) {
        expectation.both_ends[item.first] = item.second;
        if (remote.find(item.first) == remote.end()) {
            expectation.expect_copied.push_back(item.first);
        }
    }
    // A peer-only path also has to travel, to the local end.
    for (const auto& item : remote) {
        if (local.find(item.first) == local.end()) {
            expectation.expect_copied.push_back(item.first);
        }
    }
    return expectation;
}

// Asserts the whole contract of one executed session: the run is a clean
// success, exactly the paths that were missing on either end travelled, and both
// ends hold the expected union afterwards.
void check_union_result(const Scenario& scenario, const UnionExpectation& expectation,
                        const ExecuteOutcome& outcome, std::vector<std::string>& evidence) {
    evidence.push_back("执行：ok=" + std::string(outcome.ok ? "true" : "false") + "，复制=" +
                       std::to_string(outcome.copied) + "，删除=" + std::to_string(outcome.deleted) +
                       "，跳过=" + std::to_string(outcome.skipped) + "，失败=" +
                       std::to_string(outcome.failed) + "，日志=" +
                       normalize_slashes(outcome.journal));
    for (const ExecuteItemResult& item : outcome.items) {
        if (!item.ok) {
            evidence.push_back("  未成功项 " + item.path + " " + describe_op(item.kind) + "/" +
                               describe_failure(item.failure) + " " +
                               normalize_slashes(item.detail));
        }
    }
    check(outcome.ok, evidence,
          "执行成功" + (outcome.ok ? std::string{} : "：" + normalize_slashes(outcome.failure)));
    check(!outcome.cancelled, evidence, "执行未被取消");
    check(outcome.copied == expectation.expect_copied.size(), evidence,
          "复制 " + std::to_string(expectation.expect_copied.size()) + " 项，实际 " +
              std::to_string(outcome.copied));
    check(outcome.failed == 0, evidence, "执行没有失败项，实际 " + std::to_string(outcome.failed));
    check(manifest_digests(scenario.remote_root) == expectation.both_ends, evidence,
          "对端内容与预期一致：实际 " + std::to_string(manifest_digests(scenario.remote_root).size()) +
              " 项，预期 " + std::to_string(expectation.both_ends.size()) + " 项");
    check(manifest_digests(scenario.local_root) == expectation.both_ends, evidence,
          "本端内容与预期一致：实际 " + std::to_string(manifest_digests(scenario.local_root).size()) +
              " 项，预期 " + std::to_string(expectation.both_ends.size()) + " 项");
    check_space_layout(scenario, outcome, evidence);
}

// ---------------------------------------------------------------------------
// Scenario 1: independent additions
// ---------------------------------------------------------------------------

void scenario_independent_additions(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario base = make_scenario(work_directory, "s1-independent-additions");
    const std::string kLocalFile = "角色卡/本地新增甲.json";
    const std::string kRemoteFile = "世界书/对端新增乙.json";
    const std::string kChinese = "角色卡/中文名字😀.json";
    const std::string kLocalContent = "{\"name\":\"甲\",\"from\":\"pc\"}\n";
    const std::string kRemoteContent = "{\"name\":\"乙\",\"from\":\"phone\"}\n";
    const std::string kChineseContent = "{\"name\":\"中文😀\"}\n";

    check(write_file(base.local_root, kLocalFile, kLocalContent), evidence,
          "本端新增 " + kLocalFile);
    check(write_file(base.local_root, kChinese, kChineseContent), evidence,
          "本端新增 " + kChinese);
    check(write_file(base.remote_root, kRemoteFile, kRemoteContent), evidence,
          "对端新增 " + kRemoteFile);
    check(write_file(base.remote_root, "node_modules/依赖/忽略.js", "ignored\n"), evidence,
          "对端存在默认排除目录 node_modules");
    check(write_file(base.remote_root, ".git/config", "[core]\n"), evidence,
          "对端存在默认排除目录 .git");

    std::vector<std::string> actual;
    const std::vector<std::string> expected{kChinese, kLocalFile};
    check(manifest_paths_equal(manifest_of(base.local_root), expected, &actual), evidence,
          "本端清单为 " + join_text(expected, ",") + "，实际 " + join_text(actual, ","));

    const Baseline baseline = empty_baseline();
    SyncSession session = build_session(base, baseline);
    evidence.push_back("运行目录=" + base.display() + "，预览条目=" +
                       std::to_string(session.items.size()) + "，可执行=" +
                       std::to_string(session.executable_count()) + "，问题=" +
                       std::to_string(session.problems.size()));
    const PlanEntry* local_entry = entry_of(session.plan, kLocalFile);
    const PlanEntry* remote_entry = entry_of(session.plan, kRemoteFile);
    check(local_entry != nullptr && remote_entry != nullptr, evidence,
          "预览同时包含两端新增的路径");
    check(local_entry->judgement.action == SyncAction::kCopyLocalToRemote, evidence,
          "本端新增判定为向对端复制，实际 " + describe_action(local_entry->judgement.action));
    check(remote_entry->judgement.action == SyncAction::kCopyRemoteToLocal, evidence,
          "对端新增判定为向本端复制，实际 " + describe_action(remote_entry->judgement.action));
    check(!local_entry->judgement.requires_decision && !remote_entry->judgement.requires_decision,
          evidence, "独立新增无需裁决");
    check(session.ok(), evidence, "预览没有问题项");

    ExecutePlan plan = build_execution(session, "dg3-s1");
    check(plan.count(ExecuteOpKind::kCopy) == 3, evidence,
          "执行计划含 3 个复制操作（本端两项推送到对端、对端一项拉回本端），实际 " +
              std::to_string(plan.count(ExecuteOpKind::kCopy)));

    // Dry run: the plan is described, nothing is written.
    const std::map<std::string, std::string> before_local = manifest_digests(base.local_root);
    const std::map<std::string, std::string> before_remote = manifest_digests(base.remote_root);
    const std::vector<std::string> before_metadata = metadata_files(base);
    const ExecuteOutcome dry = run_execution(plan, base.space_root, true);
    check(manifest_digests(base.local_root) == before_local, evidence, "dry_run 未改变本端内容");
    check(manifest_digests(base.remote_root) == before_remote, evidence, "dry_run 未改变对端内容");
    check(metadata_files(base) == before_metadata, evidence, "dry_run 未写入同步元数据");
    check(dry.copied == 0 && dry.deleted == 0 && dry.failed == 0, evidence,
          "dry_run 报告复制 0、删除 0、失败 0，实际 " + std::to_string(dry.copied) + "/" +
              std::to_string(dry.deleted) + "/" + std::to_string(dry.failed));

    // One run of the whole session: the two local additions travel to the peer
    // and the peer's own addition travels back.
    const UnionExpectation expectation = union_expectation(base);
    evidence.push_back("需要传输的项=" + join_text(expectation.expect_copied, ","));
    plan = build_execution(session, "dg3-s1");
    const ExecuteOutcome outcome = run_execution(plan, base.space_root);
    check_union_result(base, expectation, outcome, evidence);
    check(outcome.copied == 3, evidence,
          "三项都完成传输，实际 " + std::to_string(outcome.copied));
    check(file_exists(base.remote_root, kLocalFile) && file_exists(base.remote_root, kChinese),
          evidence, "对端获得本端新增的两项");
    check(file_exists(base.local_root, kRemoteFile), evidence, "本端获得对端新增的一项");
    check(read_file(base.remote_root, kLocalFile) == std::optional<std::string>(kLocalContent),
          evidence, "对端 " + kLocalFile + " 内容正确");
    check(read_file(base.remote_root, kChinese) == std::optional<std::string>(kChineseContent),
          evidence, "对端中文与表情文件名内容正确");
    check(read_file(base.local_root, kRemoteFile) == std::optional<std::string>(kRemoteContent),
          evidence, "本端 " + kRemoteFile + " 内容正确");
    check(!file_exists(base.local_root, "node_modules/依赖/忽略.js"), evidence,
          "默认排除目录 node_modules 未被拉回本端");
    check(!file_exists(base.local_root, ".git/config"), evidence, "对端 .git 未被同步到本端");

    const std::vector<std::string> remote_paths = list_files(base.remote_root);
    const std::vector<std::string> local_paths = list_files(base.local_root);
    evidence.push_back("执行后本端=" + join_text(local_paths, ","));
    evidence.push_back("执行后对端=" + join_text(remote_paths, ","));
    check(has_file(remote_paths, kLocalFile) && has_file(remote_paths, kChinese) &&
              has_file(remote_paths, kRemoteFile),
          evidence, "执行后对端包含全部三项用户内容");
    check(has_file(local_paths, kLocalFile) && has_file(local_paths, kChinese) &&
              has_file(local_paths, kRemoteFile),
          evidence, "执行后本端包含全部三项用户内容");

    // The other direction: the same material space with the ends exchanged, so
    // both push directions are covered.
    const Scenario swapped = base.swapped();
    const UnionExpectation swapped_expectation = union_expectation(swapped);
    const SyncSession swapped_session = build_session(swapped, empty_baseline());
    const ExecutePlan swapped_plan = build_execution(swapped_session, "dg3-s1-swapped");
    const ExecuteOutcome swapped_outcome = run_execution(swapped_plan, swapped.space_root);
    evidence.push_back("反向执行：复制=" + std::to_string(swapped_outcome.copied) + "，失败=" +
                       std::to_string(swapped_outcome.failed) + "，ok=" +
                       std::string(swapped_outcome.ok ? "true" : "false"));
    check(swapped_outcome.ok && swapped_outcome.failed == 0, evidence,
          "反向执行成功，失败 " + std::to_string(swapped_outcome.failed));
    check(manifest_digests(swapped.remote_root) == swapped_expectation.both_ends, evidence,
          "反向执行后对端内容与预期一致");
    check(true, evidence, "场景 1 结论：两端各自保留新增内容并互相复制，双向都可执行");
}

// ---------------------------------------------------------------------------
// Scenario 2: the same name added on both ends
// ---------------------------------------------------------------------------

void scenario_same_name_conflict(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s2-same-name-conflict");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kPath = "角色卡/同名.json";
    const std::string kLocalContent = "{\"name\":\"同名\",\"side\":\"pc\"}\n";
    const std::string kRemoteContent = "{\"name\":\"同名\",\"side\":\"phone\"}\n";
    check(write_file(scenario.local_root, kPath, kLocalContent), evidence, "本端新增 " + kPath);
    check(write_file(scenario.remote_root, kPath, kRemoteContent), evidence,
          "对端以同一路径新增不同内容");

    const Baseline baseline = empty_baseline();
    SyncSession session = build_session(scenario, baseline);
    const PlanEntry* entry = entry_of(session.plan, kPath);
    check(entry != nullptr, evidence, "预览包含 " + kPath);
    check(entry->judgement.action == SyncAction::kConflictSameName, evidence,
          "判定为同名新增冲突，实际 " + describe_action(entry->judgement.action));
    check(entry->judgement.requires_decision, evidence, "同名冲突需要裁决");
    check(entry->decision == DecisionChoice::kUnresolved, evidence, "冲突初始为未裁决");
    const SyncItem* item = item_of(session, kPath);
    check(item != nullptr && item->needs_target_name, evidence, "冲突项需要目标名称");
    check(session.executable_count() == 0, evidence,
          "未裁决时无可执行项，实际 " + std::to_string(session.executable_count()));

    const ExecutePlan unresolved_plan = build_execution(session, "dg3-s2-unresolved");
    check(unresolved_plan.count(ExecuteOpKind::kCopy) == 0 &&
              unresolved_plan.count(ExecuteOpKind::kDelete) == 0,
          evidence, "未裁决的冲突不产生复制或删除操作");

    const std::string target_name = suggest_renamed_target(session, kPath);
    evidence.push_back("改名方案=" + quote(target_name));
    check(!target_name.empty() && target_name != kPath, evidence,
          "改名方案给出与原路径不同的名称");
    check(!has_file(list_files(scenario.remote_root), target_name) &&
              !has_file(list_files(scenario.local_root), target_name),
          evidence, "改名方案在两端都不冲突");

    check(decide(session, kPath, DecisionChoice::kKeepBothRenamed, target_name), evidence,
          "应用保留双方（改名）裁决");
    const PlanEntry* decided = entry_of(session.plan, kPath);
    check(decided != nullptr && decided->decision == DecisionChoice::kKeepBothRenamed, evidence,
          "裁决已记录为 " + describe_choice(DecisionChoice::kKeepBothRenamed));
    evidence.push_back("裁决后 peer_path=" + quote(decided->peer_path));
    check(decided->peer_path == target_name, evidence,
          "计划记录了目标名称 " + quote(target_name));
    check(session.executable_count() >= 1, evidence,
          "裁决后可执行项 " + std::to_string(session.executable_count()));

    ExecutePlan plan = build_execution(session, "dg3-s2");
    const ExecuteOp* op = op_of(plan, kPath);
    check(op != nullptr && op->kind == ExecuteOpKind::kCopy, evidence,
          "裁决产生复制操作，实际 " +
              (op == nullptr ? std::string("无操作") : describe_op(op->kind)));
    check(op->target_relative_path == target_name, evidence,
          "复制写入改名后的路径 " + quote(target_name) + "，实际 " + quote(op->target_relative_path));
    check(normalize_slashes(op->read_from) == scenario.local_root + "/" + kPath, evidence,
          "复制以本端原路径为源：" + normalize_slashes(op->read_from));
    check(!op->observed_target_present, evidence,
          "改名目标在预览时不存在，因此不要求写入位置已有内容；实际 observed_target_present=" +
              std::string(op->observed_target_present ? "true" : "false") + "，观测摘要=" +
              bare_digest(op->observed_target_digest));

    const ExecuteOutcome outcome = run_execution(plan, scenario.space_root);
    for (const ExecuteItemResult& item_result : outcome.items) {
        evidence.push_back("  结果 " + item_result.path + " ok=" +
                           std::string(item_result.ok ? "true" : "false") + " " +
                           describe_failure(item_result.failure) + " " +
                           normalize_slashes(item_result.detail));
    }
    check(outcome.ok, evidence,
          "执行成功" + (outcome.ok ? std::string{} : "：" + normalize_slashes(outcome.failure)));

    const std::vector<std::string> local_paths = list_files(scenario.local_root);
    const std::vector<std::string> remote_paths = list_files(scenario.remote_root);
    evidence.push_back("执行后本端=" + join_text(local_paths, ","));
    evidence.push_back("执行后对端=" + join_text(remote_paths, ","));
    check(has_file(local_paths, kPath) && has_file(remote_paths, kPath), evidence,
          "两端都保留原路径 " + kPath);
    check(read_file(scenario.local_root, kPath) == std::optional<std::string>(kLocalContent), evidence,
          "本端 " + kPath + " 内容仍为本端版本");
    check(read_file(scenario.remote_root, kPath) == std::optional<std::string>(kRemoteContent),
          evidence, "对端 " + kPath + " 内容仍为对端版本");
    check(has_file(remote_paths, target_name), evidence, "对端获得改名副本 " + quote(target_name));
    check(read_file(scenario.remote_root, target_name) ==
              std::optional<std::string>(kLocalContent),
          evidence, "对端 " + quote(target_name) + " 内容为本端版本");
    check_space_layout(scenario, outcome, evidence);
    check(true, evidence, "场景 2 结论：保留双方副本，两端各两份且内容正确");
}

// ---------------------------------------------------------------------------
// Scenario 3: one end deletes while the other modifies
// ---------------------------------------------------------------------------

void scenario_delete_vs_modify(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s3-delete-vs-modify");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kPath = "世界书/删除与修改.json";
    const std::string kBase = "{\"name\":\"共同基础\",\"rev\":1}\n";
    const std::string kRemoteModified = "{\"name\":\"共同基础\",\"rev\":2,\"side\":\"phone\"}\n";

    // The local end deletes, the peer keeps a modified version. Both decisions
    // must be offered; each is then run in its own material space.
    check(write_file(scenario.local_root, kPath, kBase), evidence, "本端初始为基线内容");
    check(write_file(scenario.remote_root, kPath, kBase), evidence, "对端初始为基线内容");
    const Baseline baseline = baseline_from_content({{kPath, kBase}});
    check(remove_file(scenario.local_root, kPath), evidence, "本端删除 " + kPath);
    check(write_file(scenario.remote_root, kPath, kRemoteModified), evidence, "对端修改 " + kPath);

    SyncSession session = build_session(scenario, baseline);
    const PlanEntry* entry = entry_of(session.plan, kPath);
    check(entry != nullptr, evidence, "预览包含 " + kPath);
    evidence.push_back("判定=" + describe_action(entry->judgement.action) + "，本端变化=" +
                       describe_change(entry->judgement.local_change) + "，对端变化=" +
                       describe_change(entry->judgement.remote_change));
    check(entry->judgement.action == SyncAction::kConflictDeleteModify, evidence,
          "判定为删除与修改冲突，实际 " + describe_action(entry->judgement.action));
    check(entry->judgement.requires_decision, evidence, "删除与修改冲突需要裁决");

    ExecutePlan plan = build_execution(session, "dg3-s3-unresolved");
    check(plan.count(ExecuteOpKind::kCopy) == 0 && plan.count(ExecuteOpKind::kDelete) == 0, evidence,
          "未裁决时不产生复制或删除操作");

    // Decision A: keep the local deletion, so the peer copy moves into the
    // recycle area and the path disappears on the peer.
    check(decide(session, kPath, DecisionChoice::kKeepLocal), evidence, "裁决 A：保留本端（删除）");
    plan = build_execution(session, "dg3-s3-a");
    const ExecuteOp* delete_op = op_of(plan, kPath);
    evidence.push_back("裁决 A 计划=" +
                       (delete_op == nullptr
                            ? std::string("无操作")
                            : describe_op(delete_op->kind) + " 读自=" +
                                  normalize_slashes(delete_op->read_from)));
    check(delete_op != nullptr && delete_op->kind == ExecuteOpKind::kDelete, evidence,
          "裁决 A（保留本端的删除）必须向对端传播删除；实际 " +
              (delete_op == nullptr
                   ? std::string("无操作")
                   : describe_op(delete_op->kind) + "，读自=" +
                         normalize_slashes(delete_op->read_from)));
    check(delete_op->recycle_before_delete, evidence, "删除操作要求先进入回收站");

    const ExecuteOutcome outcome_a = run_execution(plan, scenario.space_root);
    check(outcome_a.ok, evidence,
          "裁决 A 执行成功" +
              (outcome_a.ok ? std::string{} : "：" + normalize_slashes(outcome_a.failure)));
    check(outcome_a.deleted == 1, evidence,
          "裁决 A 删除 1 项，实际 " + std::to_string(outcome_a.deleted));
    check(!file_exists(scenario.remote_root, kPath), evidence, "裁决 A 后对端原位置消失");

    std::string recycle_path;
    for (const ExecuteItemResult& item_result : outcome_a.items) {
        if (item_result.path == kPath && !item_result.recycle_path.empty()) {
            recycle_path = normalize_slashes(item_result.recycle_path);
        }
    }
    check(!recycle_path.empty(), evidence, "裁决 A 报告了回收站路径");
    check(path_under(recycle_path, scenario.metadata_root), evidence,
          "裁决 A 回收站路径位于 <space>/.stsync 下：" + recycle_path);
    check(is_regular(path_from_utf8(recycle_path)), evidence, "裁决 A 回收站中存在被删除的内容");
    check(read_path(path_from_utf8(recycle_path)) == std::optional<std::string>(kRemoteModified),
          evidence, "裁决 A 回收站内容为对端修改版本");
    check_space_layout(scenario, outcome_a, evidence);

    // Decision B in its own material space: keep the modified peer version, so
    // the peer content has to come back to the local end.
    const Scenario branch = make_scenario(work_directory, "s3-keep-remote-decision");
    check(write_file(branch.local_root, kPath, kBase), evidence, "分支 B 本端初始为基线内容");
    check(write_file(branch.remote_root, kPath, kBase), evidence, "分支 B 对端初始为基线内容");
    check(remove_file(branch.local_root, kPath), evidence, "分支 B 本端删除 " + kPath);
    check(write_file(branch.remote_root, kPath, kRemoteModified), evidence,
          "分支 B 对端修改 " + kPath);
    SyncSession session_b = build_session(branch, baseline);
    const PlanEntry* entry_b = entry_of(session_b.plan, kPath);
    check(entry_b != nullptr && entry_b->judgement.action == SyncAction::kConflictDeleteModify,
          evidence, "分支 B 判定同样为删除与修改冲突");
    check(decide(session_b, kPath, DecisionChoice::kKeepRemote), evidence,
          "裁决 B：保留对端（修改）");
    const ExecutePlan plan_b = build_execution(session_b, "dg3-s3-b");
    const ExecuteOp* copy_op = op_of(plan_b, kPath);
    evidence.push_back("裁决 B 计划=" +
                       (copy_op == nullptr
                            ? std::string("无操作")
                            : describe_op(copy_op->kind) + " 读自=" +
                                  normalize_slashes(copy_op->read_from)));
    check(copy_op != nullptr && copy_op->kind == ExecuteOpKind::kCopy, evidence,
          "裁决 B 产生复制操作，实际 " +
              (copy_op == nullptr ? std::string("无操作") : describe_op(copy_op->kind)));
    const ExecuteOutcome outcome_b = run_execution(plan_b, branch.space_root);
    check(outcome_b.ok, evidence,
          "裁决 B 执行成功" +
              (outcome_b.ok ? std::string{} : "：" + normalize_slashes(outcome_b.failure)));
    check(read_file(branch.local_root, kPath) == std::optional<std::string>(kRemoteModified),
          evidence, "裁决 B 后本端恢复并带有对端修改内容");
    check(read_file(branch.remote_root, kPath) == std::optional<std::string>(kRemoteModified),
          evidence, "裁决 B 后对端保持修改内容");
    check(true, evidence, "场景 3 结论：两种裁决都可用，结果与回收站内容正确");
}

// ---------------------------------------------------------------------------
// Scenario 4: a deletion on one end propagates to the other
// ---------------------------------------------------------------------------

void scenario_delete_propagation(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s4-delete-propagation");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kPath = "预设/被删除的预设.json";
    const std::string kOther = "预设/保留的预设.json";
    const std::string kBase = "{\"name\":\"将被删除\"}\n";
    const std::string kOtherContent = "{\"name\":\"保留\"}\n";

    check(write_file(scenario.local_root, kPath, kBase), evidence, "本端持有基线内容");
    check(write_file(scenario.remote_root, kPath, kBase), evidence, "对端持有基线内容");
    check(write_file(scenario.local_root, kOther, kOtherContent), evidence, "本端持有另一个文件");
    check(write_file(scenario.remote_root, kOther, kOtherContent), evidence, "对端持有另一个文件");

    const Baseline baseline = baseline_from_content({{kPath, kBase}, {kOther, kOtherContent}});
    check(remove_file(scenario.local_root, kPath), evidence, "本端删除 " + kPath);
    check(write_file(scenario.remote_root, kPath, kBase), evidence, "对端保持基线内容");
    check(write_file(scenario.remote_root, kOther, kOtherContent), evidence, "对端保持另一文件");

    SyncSession session = build_session(scenario, baseline);
    const PlanEntry* entry = entry_of(session.plan, kPath);
    check(entry != nullptr, evidence, "预览包含 " + kPath);
    evidence.push_back("判定=" + describe_action(entry->judgement.action) + "，方向=" +
                       core::to_string(entry->judgement.direction));
    check(entry->judgement.action == SyncAction::kPropagateDeleteToRemote, evidence,
          "判定为向对端传播删除，实际 " + describe_action(entry->judgement.action));
    check(!entry->judgement.requires_decision, evidence, "单端删除无需裁决");

    const ExecutePlan plan = build_execution(session, "dg3-s4");
    const ExecuteOp* op = op_of(plan, kPath);
    check(op != nullptr && op->kind == ExecuteOpKind::kDelete, evidence,
          "执行计划对 " + kPath + " 产生删除操作，实际 " +
              (op == nullptr ? std::string("无操作") : describe_op(op->kind)));
    const ExecuteOp* other_op = op_of(plan, kOther);
    check(other_op == nullptr || other_op->kind == ExecuteOpKind::kConfirm ||
              other_op->kind == ExecuteOpKind::kSkip,
          evidence, "未变化的另一文件不产生复制或删除");

    const ExecuteOutcome outcome = run_execution(plan, scenario.space_root);
    check(outcome.ok, evidence,
          "执行成功" + (outcome.ok ? std::string{} : "：" + normalize_slashes(outcome.failure)));
    check(outcome.deleted == 1, evidence, "删除 1 项，实际 " + std::to_string(outcome.deleted));
    check(!file_exists(scenario.remote_root, kPath), evidence, "对端原位置消失");
    check(read_file(scenario.remote_root, kOther) == std::optional<std::string>(kOtherContent),
          evidence, "未变化的文件内容保持不变");

    std::string recycle_path;
    for (const ExecuteItemResult& item_result : outcome.items) {
        if (item_result.path == kPath && !item_result.recycle_path.empty()) {
            recycle_path = normalize_slashes(item_result.recycle_path);
        }
    }
    check(!recycle_path.empty(), evidence, "报告了回收站路径");
    check(path_under(recycle_path, scenario.metadata_root), evidence,
          "回收站位于 <space>/.stsync 下：" + recycle_path);
    check(is_regular(path_from_utf8(recycle_path)), evidence, "回收站中存在被删除内容");
    check(read_path(path_from_utf8(recycle_path)) == std::optional<std::string>(kBase), evidence,
          "回收站内容与删除前一致");
    check_space_layout(scenario, outcome, evidence);
    check(true, evidence, "场景 4 结论：删除传播到对端，内容进入回收站");
}

// ---------------------------------------------------------------------------
// Scenario 5: a file changes after the preview
// ---------------------------------------------------------------------------

void scenario_changed_after_preview(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s5-changed-after-preview");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kChanged = "角色卡/预览后变化.json";
    const std::string kStable = "角色卡/稳定.json";
    const std::string kOriginal = "{\"rev\":1,\"size\":\"small\"}\n";
    const std::string kAfterChange = "{\"rev\":2,\"size\":\"much longer than the preview saw\"}\n";
    const std::string kStableContent = "{\"name\":\"稳定\"}\n";

    check(write_file(scenario.local_root, kChanged, kOriginal), evidence, "本端新增 " + kChanged);
    check(write_file(scenario.local_root, kStable, kStableContent), evidence, "本端新增 " + kStable);

    const Baseline baseline = empty_baseline();
    SyncSession session = build_session(scenario, baseline);
    const PlanEntry* entry = entry_of(session.plan, kChanged);
    check(entry != nullptr && entry->judgement.action == SyncAction::kCopyLocalToRemote, evidence,
          "预览时 " + kChanged + " 判定为复制到对端");
    check(session.executable_count() == 2, evidence,
          "预览时 2 项可执行，实际 " + std::to_string(session.executable_count()));
    const Manifest planned_manifest = manifest_of(scenario.local_root);
    const ManifestEntry* planned_entry = planned_manifest.find(kChanged);
    check(planned_entry != nullptr &&
              bare_digest(planned_entry->digest) == digest_of_text(kOriginal) &&
              planned_entry->size_bytes == kOriginal.size(),
          evidence,
          "预览清单记录的摘要与大小与修改前内容一致，实际摘要=" +
              (planned_entry == nullptr ? std::string("无条目")
                                        : bare_digest(planned_entry->digest)) +
              "，期望摘要=" + digest_of_text(kOriginal) + "，实际大小=" +
              (planned_entry == nullptr ? std::string("无")
                                        : std::to_string(planned_entry->size_bytes)) +
              "，期望大小=" + std::to_string(kOriginal.size()));

    // The source changes after the preview: both size and digest differ.
    check(write_file(scenario.local_root, kChanged, kAfterChange), evidence,
          "预览后修改源文件，大小与摘要都变化");
    check(digest_of_text(kOriginal) != digest_of_text(kAfterChange), evidence,
          "修改前后的摘要确实不同");
    check(planned_entry != nullptr &&
              bare_digest(planned_entry->digest) != digest_of_text(kAfterChange) &&
              planned_entry->size_bytes != kAfterChange.size(),
          evidence, "修改后的大小与摘要都与预览记录不同");

    const std::size_t changed = verify_preview(session, scenario.local_root, scenario.remote_root);
    evidence.push_back("verify_preview 报告变化项=" + std::to_string(changed));
    check(changed >= 1, evidence, "verify_preview 发现至少一项变化");
    const SyncItem* changed_item = item_of(session, kChanged);
    check(changed_item != nullptr && changed_item->changed_since_preview, evidence,
          kChanged + " 被标记为预览后变化");
    evidence.push_back("变化说明=" + normalize_slashes(changed_item->change_detail));
    const SyncItem* stable_item = item_of(session, kStable);
    check(stable_item != nullptr && !stable_item->changed_since_preview, evidence,
          kStable + " 未被误报为变化");

    const ExecutePlan plan = build_execution(session, "dg3-s5");
    const ExecuteOp* op = op_of(plan, kChanged);
    check(op != nullptr && op->blocked == ExecuteFailure::kTargetChanged, evidence,
          "变化项在计划中被阻止为 target_changed，实际 " +
              (op == nullptr ? std::string("无操作")
                             : describe_op(op->kind) + "/" + describe_failure(op->blocked)));
    check(same_string_set(op_paths(plan, ExecuteOpKind::kCopy), {kStable}), evidence,
          "只剩未变化的项留在复制计划中，实际 " +
              join_text(op_paths(plan, ExecuteOpKind::kCopy), ","));

    const ExecuteOutcome outcome = run_execution(plan, scenario.space_root);
    evidence.push_back("执行：ok=" + std::string(outcome.ok ? "true" : "false") + "，复制=" +
                       std::to_string(outcome.copied) + "，跳过=" +
                       std::to_string(outcome.skipped) + "，失败=" + std::to_string(outcome.failed));
    // A blocked item is reported as failed or skipped; the guarantee that
    // matters is that it did not run and the peer never saw the old content.
    check(outcome.copied == 1, evidence,
          "只复制了未变化项，实际 " + std::to_string(outcome.copied));
    check(!file_exists(scenario.remote_root, kChanged), evidence,
          "对端没有落盘预览时看到的旧内容");
    check(read_file(scenario.local_root, kChanged) == std::optional<std::string>(kAfterChange),
          evidence, "本端源文件保持修改后的内容");
    check(read_file(scenario.remote_root, kStable) == std::optional<std::string>(kStableContent),
          evidence, "未变化项已按计划复制");

    // A fresh preview over the changed state is required before the file
    // travels; the old plan is not reused.
    const SyncSession refreshed = build_session(scenario, baseline);
    const PlanEntry* refreshed_entry = entry_of(refreshed.plan, kChanged);
    check(refreshed_entry != nullptr &&
              refreshed_entry->judgement.action == SyncAction::kCopyLocalToRemote,
          evidence, "重新预览后该路径恢复为复制计划");
    const ExecutePlan refreshed_plan = build_execution(refreshed, "dg3-s5-refresh");
    const ExecuteOutcome refreshed_outcome = run_execution(refreshed_plan, scenario.space_root);
    check(refreshed_outcome.ok, evidence, "重新预览后的执行成功");
    check(read_file(scenario.remote_root, kChanged) == std::optional<std::string>(kAfterChange),
          evidence, "重新执行后对端获得修改后的内容");
    check_space_layout(scenario, outcome, evidence);
    check(true, evidence, "场景 5 结论：变化项被标出，未按旧计划执行，重新预览后正常送达");
}

// ---------------------------------------------------------------------------
// Scenario 6: cancellation in the middle of a multi-file plan
// ---------------------------------------------------------------------------

void scenario_cancellation(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s6-cancellation");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kFirst = "资料/甲.json";
    const std::string kSecond = "资料/乙.json";
    const std::string kThird = "资料/丙.json";
    const std::string kFirstContent = "{\"name\":\"甲\",\"index\":1}\n";
    const std::string kSecondContent = "{\"name\":\"乙\",\"index\":2}\n";
    const std::string kThirdContent = "{\"name\":\"丙\",\"index\":3}\n";
    check(write_file(scenario.local_root, kFirst, kFirstContent), evidence, "本端新增 " + kFirst);
    check(write_file(scenario.local_root, kSecond, kSecondContent), evidence, "本端新增 " + kSecond);
    check(write_file(scenario.local_root, kThird, kThirdContent), evidence, "本端新增 " + kThird);

    const Baseline baseline = empty_baseline();
    SyncSession session = build_session(scenario, baseline);
    const ExecutePlan plan = build_execution(session, "dg3-s6");
    const std::vector<std::string> copies = op_paths(plan, ExecuteOpKind::kCopy);
    evidence.push_back("引擎计划复制项=" + join_text(copies, ","));
    check(same_string_set(copies, {kFirst, kSecond, kThird}), evidence,
          "计划包含甲、乙、丙三个复制项，实际 " + join_text(copies, ","));

    // The run order is fixed by the tool instead of by the engine, so the
    // cancellation point is a property of the run: 甲 is handed over first.
    const ExecutePlan ordered_plan = with_first(plan, kFirst);
    check(ordered_plan.ops.front().path == kFirst, evidence,
          "交给执行器的首项为 " + kFirst + "，实际 " + ordered_plan.ops.front().path);

    // The cancel request is raised once the first file is reported done, so the
    // run stops before the second file is touched.
    std::size_t completed = 0;
    const ScanCancelFn cancel = [&completed]() { return completed >= 1; };
    const ExecuteProgressFn progress = [&completed](std::size_t done, std::size_t,
                                                    const std::string&) { completed = done; };
    const ExecuteOutcome outcome =
        run_execution_as_given(ordered_plan, scenario.space_root, cancel, progress);
    evidence.push_back("执行：ok=" + std::string(outcome.ok ? "true" : "false") + "，cancel=" +
                       std::string(outcome.cancelled ? "true" : "false") + "，复制=" +
                       std::to_string(outcome.copied) + "，跳过=" + std::to_string(outcome.skipped) +
                       "，失败=" + std::to_string(outcome.failed) + "，日志=" +
                       normalize_slashes(outcome.journal));
    check(outcome.cancelled, evidence, "报告已取消");
    evidence.push_back("ok=" + std::string(outcome.ok ? "true" : "false") +
                       "（ok 只表示已执行项都成功；取消由 cancelled 与日志表达）");
    check(outcome.copied == 1, evidence,
          "取消前恰好完成 1 项，实际 " + std::to_string(outcome.copied));
    check(outcome.failed == 0, evidence,
          "取消不产生失败项，实际 " + std::to_string(outcome.failed));

    check(!outcome.journal.empty(), evidence, "取消的运行写入了事务日志");
    const std::string journal = normalize_slashes(outcome.journal);
    check(path_under(journal, scenario.metadata_root), evidence,
          "事务日志位于 <space>/.stsync 下：" + journal);
    const std::optional<TxRecord> record = read_tx_journal(path_from_utf8(journal));
    check(record.has_value(), evidence, "事务日志可读");
    evidence.push_back("日志条目=" + std::to_string(record->entries.size()) + "，finished=" +
                       std::string(record->finished ? "true" : "false") + "，cancelled=" +
                       std::string(record->cancelled ? "true" : "false"));
    check(record->cancelled, evidence, "日志记录了取消");
    bool first_committed = false;
    for (const TxEntry& tx_entry : record->entries) {
        if (tx_entry.path == kFirst && tx_entry.phase == TxPhase::kCommitted) {
            first_committed = true;
        }
    }
    check(first_committed, evidence, "日志包含 " + kFirst + " 的提交记录");

    check(file_exists(scenario.remote_root, kFirst), evidence, "已完成项 " + kFirst + " 已落盘");
    check(read_file(scenario.remote_root, kFirst) == std::optional<std::string>(kFirstContent),
          evidence, "已完成项内容正确");
    check(!file_exists(scenario.remote_root, kSecond), evidence, "未执行项 " + kSecond + " 保持原状");
    check(!file_exists(scenario.remote_root, kThird), evidence, "未执行项 " + kThird + " 保持原状");
    const std::vector<std::string> local_paths = list_files(scenario.local_root);
    check(has_file(local_paths, kFirst) && has_file(local_paths, kSecond) &&
              has_file(local_paths, kThird),
          evidence, "本端三项内容在取消后完好");
    check_space_layout(scenario, outcome, evidence);
    check(true, evidence, "场景 6 结论：取消后已完成项已提交，未执行项原样");
}

// ---------------------------------------------------------------------------
// Scenario 7: an interrupted run recovered from its journal
// ---------------------------------------------------------------------------

// A hand-written transaction left behind by a crash. `with_backup` writes the
// previous content under the backup root, `with_staging` the new content under
// the staging root, and the target always still holds the old content, which is
// the moment before the replace step.
struct CraftedSpec {
    std::string name;
    std::string relative;
    std::string old_content;
    std::string new_content;
    bool with_backup{true};
    bool with_staging{true};
};

struct CraftedTransaction {
    fs::path space_root;
    fs::path metadata_root;
    fs::path journal;
    fs::path backup_root;
    fs::path staging_root;
    fs::path target_file;
    std::string target_root;
    std::string relative;
    std::string new_content;
    std::string old_content;
    TxHeader header;
};

CraftedTransaction craft_uncommitted_transaction(const fs::path& work_directory,
                                                 const CraftedSpec& spec) {
    CraftedTransaction crafted;
    crafted.space_root = work_directory / path_from_utf8(spec.name) / path_from_utf8(kSpaceName);
    crafted.metadata_root = crafted.space_root / path_from_utf8(kMetadataName);
    crafted.target_root = path_to_utf8(crafted.space_root / path_from_utf8(kRemoteEndName));
    crafted.relative = spec.relative;
    crafted.old_content = spec.old_content;
    crafted.new_content = spec.new_content;

    const std::string task_id = std::string("dg3-crash-") + spec.name;
    crafted.journal = tx_journal_path(crafted.space_root, task_id);
    crafted.backup_root = tx_backup_root(crafted.space_root, task_id);
    crafted.staging_root = tx_staging_root(crafted.space_root, task_id);
    crafted.target_file = path_from_utf8(crafted.target_root) / path_from_utf8(spec.relative);

    std::error_code code;
    fs::create_directories(crafted.metadata_root, code);
    fs::create_directories(crafted.target_file.parent_path(), code);
    if (!write_text(crafted.target_file, spec.old_content)) {
        throw std::runtime_error("无法写入目标文件");
    }

    crafted.header.task_id = task_id;
    crafted.header.mapping_id = kMappingId;
    crafted.header.device_pair = kDevicePair;
    crafted.header.source_root = path_to_utf8(crafted.space_root / path_from_utf8(kLocalEndName));
    crafted.header.target_root = crafted.target_root;
    crafted.header.created_utc = "2026-01-01T00:00:00Z";
    crafted.header.generation = 1;
    if (!append_tx_header(crafted.journal, crafted.header)) {
        throw std::runtime_error("无法写入事务日志头");
    }

    TxEntry planned;
    planned.path = spec.relative;
    planned.action = "copy_local_to_remote";
    planned.phase = TxPhase::kPlanned;
    planned.detail = "手写：计划步骤";
    if (!append_tx_entry(crafted.journal, crafted.header, planned)) {
        throw std::runtime_error("无法写入计划记录");
    }

    if (spec.with_backup) {
        fs::create_directories(crafted.backup_root, code);
        const fs::path backup_file = backup_path_for(crafted.backup_root, spec.relative);
        if (!write_text(backup_file, spec.old_content)) {
            throw std::runtime_error("无法写入备份文件");
        }
        TxEntry backed_up;
        backed_up.path = spec.relative;
        backed_up.action = "copy_local_to_remote";
        backed_up.phase = TxPhase::kBackedUp;
        backed_up.backup_path = path_to_utf8(backup_file);
        backed_up.size_bytes = spec.old_content.size();
        backed_up.digest = digest_of_text(spec.old_content);
        backed_up.detail = "手写：已备份";
        if (!append_tx_entry(crafted.journal, crafted.header, backed_up)) {
            throw std::runtime_error("无法写入备份记录");
        }
    }

    if (spec.with_staging) {
        fs::create_directories(crafted.staging_root, code);
        const fs::path staged_file = crafted.staging_root / path_from_utf8(spec.relative);
        if (!write_text(staged_file, spec.new_content)) {
            throw std::runtime_error("无法写入暂存文件");
        }
        TxEntry staged;
        staged.path = spec.relative;
        staged.action = "copy_local_to_remote";
        staged.phase = TxPhase::kStaged;
        staged.staged_path = path_to_utf8(staged_file);
        staged.size_bytes = spec.new_content.size();
        staged.digest = digest_of_text(spec.new_content);
        staged.detail = "手写：已暂存未提交";
        if (!append_tx_entry(crafted.journal, crafted.header, staged)) {
            throw std::runtime_error("无法写入暂存记录");
        }
    }
    return crafted;
}

bool append_commit(const CraftedTransaction& crafted) {
    const std::optional<TxRecord> record = read_tx_journal(crafted.journal);
    if (!record.has_value()) {
        return false;
    }
    TxEntry committed;
    committed.path = crafted.relative;
    committed.action = "copy_local_to_remote";
    committed.phase = TxPhase::kCommitted;
    committed.digest = digest_of_text(crafted.new_content);
    committed.size_bytes = crafted.new_content.size();
    committed.staged_path = path_to_utf8(crafted.staging_root / path_from_utf8(crafted.relative));
    committed.detail = "手写：已提交";
    return append_tx_entry(crafted.journal, record->header, committed);
}

void scenario_recovery_after_crash(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const std::string kRelative = "角色卡/崩溃恢复.json";
    const std::string kOther = "角色卡/崩溃恢复之二.json";
    const std::string kOld = "{\"rev\":0,\"note\":\"旧内容\"}\n";
    const std::string kNew = "{\"rev\":1,\"note\":\"崩溃前正在写入的新内容\"}\n";

    // Branch A: backed up, no staging and no commit. The backup is the only
    // evidence, so the previous content has to come back.
    const CraftedTransaction restored = craft_uncommitted_transaction(
        work_directory, CraftedSpec{"s7-backup-only", kRelative, kOld, kNew, true, false});
    evidence.push_back("运行目录=" + path_to_utf8(restored.space_root));
    check(read_path(restored.target_file) == std::optional<std::string>(kOld), evidence,
          "崩溃现场：目标文件仍是旧内容");
    const std::optional<TxRecord> before = read_tx_journal(restored.journal);
    check(before.has_value() && !before->finished, evidence, "崩溃现场：日志存在且未完成");
    check(!find_unfinished_journals(restored.space_root).empty(), evidence, "未完成日志可被发现");

    const RecoveryOutcome recovery = recover_transaction(restored.space_root, restored.journal);
    evidence.push_back("恢复：consistent=" + std::string(recovery.consistent ? "true" : "false") +
                       "，finished=" + std::string(recovery.finished ? "true" : "false") + "，项=" +
                       std::to_string(recovery.items.size()));
    for (const RecoveryItem& item : recovery.items) {
        evidence.push_back("  恢复项 " + item.path + " -> " + to_string(item.action) + " " +
                           normalize_slashes(item.detail));
    }
    check(recovery.consistent, evidence, "恢复结论为一致");
    check(recovery.finished, evidence, "恢复关闭了事务日志");
    check(read_path(restored.target_file) == std::optional<std::string>(kOld), evidence,
          "目标恢复为备份中的旧内容");

    // Branch B: backed up and staged, no commit. The staged copy never reached
    // the target, so it is discarded and the target keeps the old content.
    const CraftedTransaction staged = craft_uncommitted_transaction(
        work_directory, CraftedSpec{"s7-staged-uncommitted", kRelative, kOld, kNew, true, true});
    check(is_regular(staged.staging_root / path_from_utf8(kRelative)), evidence,
          "崩溃现场：暂存中有未提交的新内容");
    const RecoveryOutcome recovery_b = recover_transaction(staged.space_root, staged.journal);
    evidence.push_back("已暂存恢复：consistent=" +
                       std::string(recovery_b.consistent ? "true" : "false") + "，项=" +
                       std::to_string(recovery_b.items.size()));
    check(recovery_b.consistent, evidence, "已暂存未提交的恢复结论为一致");
    check(read_path(staged.target_file) == std::optional<std::string>(kOld), evidence,
          "已暂存未提交：目标仍是旧内容");
    check(!path_exists(staged.staging_root / path_from_utf8(kRelative)), evidence,
          "已暂存未提交：暂存被清理");
    check(is_regular(staged.journal), evidence, "事务日志保留为恢复证据");

    // Branch C: the journal recorded the commit, so the new content stays.
    CraftedTransaction committed = craft_uncommitted_transaction(
        work_directory, CraftedSpec{"s7-committed", kRelative, kOld, kNew, true, true});
    check(write_text(committed.target_file, committed.new_content), evidence,
          "已提交现场：目标已是新内容");
    check(append_commit(committed), evidence, "已提交现场：写入提交记录");
    const RecoveryOutcome recovery_c = recover_transaction(committed.space_root, committed.journal);
    evidence.push_back("已提交恢复：consistent=" +
                       std::string(recovery_c.consistent ? "true" : "false") + "，项=" +
                       std::to_string(recovery_c.items.size()));
    check(recovery_c.consistent, evidence, "已提交事务保持一致");
    check(read_path(committed.target_file) == std::optional<std::string>(committed.new_content),
          evidence, "已提交内容未被回滚");

    // Branch D: a committed path and an uncommitted one in the same journal.
    CraftedTransaction mixed = craft_uncommitted_transaction(
        work_directory, CraftedSpec{"s7-mixed", kRelative, kOld, kNew, true, true});
    {
        const std::optional<TxRecord> record = read_tx_journal(mixed.journal);
        check(record.has_value(), evidence, "混合现场：日志可读");
        std::error_code code;
        fs::create_directories(mixed.backup_root, code);
        const std::string kSecondOld = "{\"rev\":0,\"slot\":2}\n";
        const std::string kSecondNew = "{\"rev\":1,\"slot\":2}\n";
        const fs::path second_backup = backup_path_for(mixed.backup_root, kOther);
        check(write_text(second_backup, kSecondOld), evidence, "混合现场：写入第二路径备份");
        TxEntry second;
        second.path = kOther;
        second.action = "copy_local_to_remote";
        second.phase = TxPhase::kBackedUp;
        second.backup_path = path_to_utf8(second_backup);
        second.size_bytes = kSecondOld.size();
        second.digest = digest_of_text(kSecondOld);
        second.detail = "手写：第二路径已备份";
        check(append_tx_entry(mixed.journal, record->header, second), evidence,
              "混合现场：写入第二路径备份记录");
        check(write_text(path_from_utf8(mixed.target_root) / path_from_utf8(kOther), kSecondNew),
              evidence, "混合现场：第二路径目标为新内容");
        check(write_text(mixed.target_file, mixed.new_content), evidence, "混合现场：第一路径已提交");
        check(append_commit(mixed), evidence, "混合现场：写入第一路径提交记录");
    }
    const RecoveryOutcome recovery_d = recover_transaction(mixed.space_root, mixed.journal);
    evidence.push_back("混合恢复：consistent=" +
                       std::string(recovery_d.consistent ? "true" : "false") + "，项=" +
                       std::to_string(recovery_d.items.size()));
    check(recovery_d.consistent, evidence, "混合事务恢复结论为一致");
    check(read_path(mixed.target_file) == std::optional<std::string>(mixed.new_content), evidence,
          "混合现场：已提交路径保持新内容");
    check(read_path(path_from_utf8(mixed.target_root) / path_from_utf8(kOther)) ==
              std::optional<std::string>("{\"rev\":0,\"slot\":2}\n"),
          evidence, "混合现场：未提交路径恢复为备份内容");

    // Branch E: recover_pending finds and recovers what is left behind.
    const CraftedTransaction pending_case = craft_uncommitted_transaction(
        work_directory, CraftedSpec{"s7-pending", kRelative, kOld, kNew, true, true});
    const std::vector<RecoveryOutcome> recovered = recover_pending(pending_case.space_root);
    check(!recovered.empty(), evidence,
          "recover_pending 处理了未完成事务 " + std::to_string(recovered.size()) + " 个");
    bool all_consistent = true;
    for (const RecoveryOutcome& outcome : recovered) {
        if (!outcome.consistent) {
            all_consistent = false;
        }
    }
    check(all_consistent, evidence, "recover_pending 的所有结论为一致");
    check(read_path(pending_case.target_file) == std::optional<std::string>(kOld), evidence,
          "recover_pending 后目标为旧内容");
    check(true, evidence, "场景 7 结论：未提交事务恢复一致，已提交事务不回滚");
}

// ---------------------------------------------------------------------------
// Scenario 8: the consensus survives a save and a reload
// ---------------------------------------------------------------------------

void scenario_consensus_persistence(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s8-consensus-persistence");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kFirst = "角色卡/持久化甲.json";
    const std::string kSecond = "世界书/持久化乙.json";
    const std::string kFirstContent = "{\"name\":\"甲\",\"persist\":true}\n";
    const std::string kSecondContent = "{\"name\":\"乙\",\"persist\":true}\n";
    check(write_file(scenario.local_root, kFirst, kFirstContent), evidence, "本端新增 " + kFirst);
    check(write_file(scenario.local_root, kSecond, kSecondContent), evidence, "本端新增 " + kSecond);

    const Baseline before = empty_baseline();
    SyncSession session = build_session(scenario, before);
    const ExecutePlan plan = build_execution(session, "dg3-s8");
    const ExecuteOutcome outcome = run_execution(plan, scenario.space_root);
    check(outcome.ok, evidence,
          "执行成功" + (outcome.ok ? std::string{} : "：" + normalize_slashes(outcome.failure)));
    check(outcome.copied == 2, evidence, "复制 2 项，实际 " + std::to_string(outcome.copied));
    check(read_file(scenario.remote_root, kFirst) == std::optional<std::string>(kFirstContent) &&
              read_file(scenario.remote_root, kSecond) == std::optional<std::string>(kSecondContent),
          evidence, "两端内容在第一次执行后一致");

    // Advance the baseline in memory and persist it.
    Baseline memory = before;
    const AppliedTask applied = record_execution(memory, outcome, kAppliedUtc);
    evidence.push_back("基线推进：新增=" + std::to_string(applied.added) + "，更新=" +
                       std::to_string(applied.updated) + "，清除=" + std::to_string(applied.cleared) +
                       "，拒绝=" + std::to_string(applied.rejected));
    check(applied.added == 2, evidence, "基线记录 2 项新增");
    check(applied.rejected == 0, evidence, "基线没有拒绝项");
    check(memory.size() == 2, evidence, "内存基线含 2 条，实际 " + std::to_string(memory.size()));
    const std::optional<BaselineEntry> first_entry = baseline_entry(memory, kFirst);
    const std::optional<BaselineEntry> second_entry = baseline_entry(memory, kSecond);
    check(first_entry.has_value() && first_entry->content.digest.hex == digest_of_text(kFirstContent),
          evidence, "内存基线记录 " + kFirst + " 的摘要");
    check(second_entry.has_value() &&
              second_entry->content.digest.hex == digest_of_text(kSecondContent),
          evidence, "内存基线记录 " + kSecond + " 的摘要");

    BaselineStore store(path_from_utf8(scenario.space_root));
    std::string error;
    check(store.save(memory, &error), evidence,
          "基线保存成功" + (error.empty() ? std::string{} : "：" + error));
    check(store.record(applied, &error), evidence,
          "任务历史保存成功" + (error.empty() ? std::string{} : "：" + error));
    const std::string baseline_path = normalize_slashes(path_to_utf8(store.baseline_path(kMappingId)));
    check(path_under(baseline_path, scenario.metadata_root), evidence,
          "基线文件位于 <space>/.stsync 下：" + baseline_path);

    error.clear();
    const Baseline reloaded = store.load(kMappingId, kDevicePair, &error);
    check(error.empty(), evidence,
          "基线加载没有错误" + (error.empty() ? std::string{} : "：" + error));
    check(reloaded.mapping_id == memory.mapping_id && reloaded.device_pair == memory.device_pair,
          evidence, "重新加载的基线身份一致");
    check(reloaded.size() == memory.size(), evidence,
          "重新加载的基线条目数一致：" + std::to_string(reloaded.size()));
    bool same_complete = true;
    for (const auto& item : memory.entries) {
        const BaselineEntry* found = reloaded.find(item.first);
        if (found == nullptr || found->state != item.second.state ||
            found->content.size_bytes != item.second.content.size_bytes ||
            found->content.digest.hex != item.second.content.digest.hex) {
            same_complete = false;
        }
    }
    check(same_complete, evidence, "重新加载的每个条目状态与摘要一致");
    const std::string memory_fingerprint = baseline_stream_fingerprint(memory);
    const std::string reloaded_fingerprint = baseline_stream_fingerprint(reloaded);
    evidence.push_back("基线指纹 内存=" + memory_fingerprint + " 落盘重载=" + reloaded_fingerprint);
    check(!memory_fingerprint.empty() && memory_fingerprint == reloaded_fingerprint, evidence,
          "重载基线与内存基线的流指纹一致");

    const BaselineHistory history = store.history(&error);
    check(history.applied.size() == 1, evidence,
          "历史含 1 条记录，实际 " + std::to_string(history.applied.size()));
    check(history.applied.front().task_id == applied.task_id, evidence,
          "历史记录的任务身份与本次执行一致");

    // The same manifests now judge against the reloaded baseline: what was just
    // confirmed must come back as an identical state, not as a new conflict.
    const Manifest local = manifest_of(scenario.local_root);
    const Manifest remote = manifest_of(scenario.remote_root);
    const SyncSession from_memory = build_sync_session(kMappingId, kDevicePair, memory, local, remote,
                                                       scenario.remote_root, session_options());
    const SyncSession from_disk = build_sync_session(kMappingId, kDevicePair, reloaded, local, remote,
                                                     scenario.remote_root, session_options());
    check(from_memory.executable_count() == 0, evidence,
          "内存基线判定无需再传输，实际 " + std::to_string(from_memory.executable_count()));
    check(from_disk.executable_count() == 0, evidence,
          "落盘基线判定无需再传输，实际 " + std::to_string(from_disk.executable_count()));
    check(from_memory.ok() && from_disk.ok(), evidence, "重新判定的预览没有问题项");

    for (const SyncItem& item : from_memory.items) {
        const SyncItem* disk_item = from_disk.find(item.path);
        check(disk_item != nullptr, evidence, "磁盘判定包含 " + item.path);
        check(disk_item->judgement.action == item.judgement.action, evidence,
              item.path + " 判定动作一致：" + describe_action(item.judgement.action));
        check(disk_item->entry.decision == item.entry.decision, evidence, item.path + " 裁决一致");
    }

    const ExecutePlan plan_memory = build_execution(from_memory, "dg3-s8-memory");
    const ExecutePlan plan_disk = build_execution(from_disk, "dg3-s8-disk");
    evidence.push_back("内存计划操作=" + std::to_string(plan_memory.ops.size()) + "，磁盘计划操作=" +
                       std::to_string(plan_disk.ops.size()));
    check(plan_memory.ops.size() == plan_disk.ops.size(), evidence, "同一批清单的计划操作数一致");
    check(same_string_set(op_paths(plan_memory, ExecuteOpKind::kCopy),
                          op_paths(plan_disk, ExecuteOpKind::kCopy)),
          evidence, "计划中的复制项一致");

    // A second execution against the persisted baseline changes nothing.
    const ExecuteOutcome second = run_execution(plan_disk, scenario.space_root);
    check(second.copied == 0 && second.failed == 0, evidence,
          "重新加载后再次执行没有复制也没有失败");
    check(manifest_digests(scenario.local_root) == manifest_digests(scenario.remote_root), evidence,
          "重载后两端内容一致");
    check_space_layout(scenario, outcome, evidence);
    check(true, evidence, "场景 8 结论：共识落盘后重载，判定与内存一致");
}

// ---------------------------------------------------------------------------
// Extra 9: staging verification and the work area location
// ---------------------------------------------------------------------------

void scenario_staging_verification(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s9-staging-verification");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kRelative = "角色卡/暂存校验.json";
    const std::string kPlanContent = "{\"rev\":1,\"note\":\"预览时看到的内容\"}\n";
    const std::string kChangedContent = "{\"rev\":2,\"note\":\"执行前被改写，摘要不同\"}\n";

    check(write_file(scenario.local_root, kRelative, kPlanContent), evidence, "本端新增 " + kRelative);
    SyncSession session = build_session(scenario, empty_baseline());
    const PlanEntry* entry = entry_of(session.plan, kRelative);
    check(entry != nullptr && entry->judgement.action == SyncAction::kCopyLocalToRemote, evidence,
          "判定为复制到对端");
    ExecutePlan plan = build_execution(session, "dg3-s9-unverified");
    const ExecuteOp* op = op_of(plan, kRelative);
    check(op != nullptr && op->kind == ExecuteOpKind::kCopy, evidence, "计划含复制操作");
    check(op->stage_and_verify, evidence, "复制操作要求暂存并校验");
    check(bare_digest(op->expected_digest) == digest_of_text(kPlanContent), evidence,
          "计划记录的期望摘要与预览内容一致");

    // The source changes after the plan was built, so the staged bytes cannot
    // hash to the digest the plan expects.
    check(write_file(scenario.local_root, kRelative, kChangedContent), evidence,
          "计划后修改源文件，使其与计划期望摘要不符");
    const ExecuteOutcome mismatch = run_execution(plan, scenario.space_root);
    evidence.push_back("源变化执行：ok=" + std::string(mismatch.ok ? "true" : "false") + "，复制=" +
                       std::to_string(mismatch.copied) + "，失败=" +
                       std::to_string(mismatch.failed));
    for (const ExecuteItemResult& item_result : mismatch.items) {
        evidence.push_back("  结果 " + item_result.path + " ok=" +
                           std::string(item_result.ok ? "true" : "false") + " " +
                           describe_failure(item_result.failure) + " " +
                           normalize_slashes(item_result.detail));
    }
    const std::optional<std::string> target_after = read_file(scenario.remote_root, kRelative);
    check(!target_after.has_value() ||
              target_after == std::optional<std::string>(kPlanContent),
          evidence, "校验失败时目标没有被替换为未校验的内容");
    check(!mismatch.ok, evidence, "源已改变的执行不报告整体成功");
    check(mismatch.copied == 0, evidence,
          "校验失败时报告复制 0 项，实际 " + std::to_string(mismatch.copied));
    check(mismatch.failed == 1, evidence,
          "校验失败时报告 1 个失败项，实际 " + std::to_string(mismatch.failed));
    check(!is_regular(tx_staging_root(path_from_utf8(scenario.space_root), "dg3-s9-unverified") /
                      path_from_utf8(kRelative)),
          evidence, "暂存目录中没有遗留未提交内容");
    check(is_regular(path_from_utf8(normalize_slashes(mismatch.journal))), evidence,
          "失败的运行仍留下事务日志");

    // The work areas live under <space>/.stsync and never inside a mapping.
    const Scenario fresh = make_scenario(work_directory, "s9-work-areas");
    check(write_file(fresh.local_root, kRelative, kPlanContent), evidence, "工作区场景：准备源文件");
    const SyncSession fresh_session = build_session(fresh, empty_baseline());
    const ExecutePlan fresh_plan = build_execution(fresh_session, "dg3-s9-areas");
    const ExecuteOutcome outcome = run_execution(fresh_plan, fresh.space_root);
    check(outcome.ok, evidence, "工作区场景执行成功");
    check(read_file(fresh.remote_root, kRelative) == std::optional<std::string>(kPlanContent),
          evidence, "工作区场景内容正确");
    const std::string area =
        normalize_slashes(path_to_utf8(tx_work_root(path_from_utf8(fresh.space_root))));
    const std::string staging_area = normalize_slashes(
        path_to_utf8(tx_staging_root(path_from_utf8(fresh.space_root), fresh_plan.task_id)));
    const std::string backup_area = normalize_slashes(
        path_to_utf8(tx_backup_root(path_from_utf8(fresh.space_root), fresh_plan.task_id)));
    const std::string recycle_area =
        normalize_slashes(path_to_utf8(tx_recycle_root(path_from_utf8(fresh.space_root))));
    evidence.push_back("工作区=" + area);
    evidence.push_back("暂存区=" + staging_area);
    evidence.push_back("备份区=" + backup_area);
    evidence.push_back("回收站=" + recycle_area);
    check(path_under(area, fresh.metadata_root), evidence, "工作区位于 <space>/.stsync 下");
    check(path_under(staging_area, fresh.metadata_root), evidence, "暂存区位于 <space>/.stsync 下");
    check(path_under(backup_area, fresh.metadata_root), evidence, "备份区位于 <space>/.stsync 下");
    check(path_under(recycle_area, fresh.metadata_root), evidence, "回收站位于 <space>/.stsync 下");
    check(!path_under(staging_area, fresh.local_root) &&
              !path_under(staging_area, fresh.remote_root) &&
              !path_under(backup_area, fresh.local_root) &&
              !path_under(backup_area, fresh.remote_root) &&
              !path_under(recycle_area, fresh.local_root) &&
              !path_under(recycle_area, fresh.remote_root),
          evidence, "工作区、备份区与回收站都不在映射目录内");
    check_space_layout(fresh, outcome, evidence);
    check(true, evidence, "附加结论：暂存校验不替换目标，工作区位于同步元数据下");
}

// ---------------------------------------------------------------------------
// Extra 10: the pull direction of a peer-only addition
// ---------------------------------------------------------------------------

void scenario_pull_direction(const fs::path& work_directory) {
    std::vector<std::string>& evidence = g_result->evidence;
    const Scenario scenario = make_scenario(work_directory, "s10-pull-direction");
    evidence.push_back("运行目录=" + scenario.display());

    const std::string kRemoteOnly = "世界书/仅对端新增.json";
    const std::string kRemoteContent = "{\"name\":\"仅对端\",\"from\":\"phone\"}\n";
    check(write_file(scenario.remote_root, kRemoteOnly, kRemoteContent), evidence,
          "对端新增 " + kRemoteOnly);

    const SyncSession session = build_session(scenario, empty_baseline());
    const PlanEntry* entry = entry_of(session.plan, kRemoteOnly);
    check(entry != nullptr && entry->judgement.action == SyncAction::kCopyRemoteToLocal, evidence,
          "核心判定为向本端复制，实际 " +
              (entry == nullptr ? std::string("无条目") : describe_action(entry->judgement.action)));

    const ExecutePlan plan = build_execution(session, "dg3-s10-pull");
    const ExecuteOp* op = op_of(plan, kRemoteOnly);
    check(op != nullptr && op->kind == ExecuteOpKind::kCopy, evidence, "计划含复制操作");
    evidence.push_back("复制源=" + normalize_slashes(op->read_from));
    check(path_under(normalize_slashes(op->read_from), scenario.remote_root), evidence,
          "复制以对端文件为源");

    const ExecuteOutcome outcome = run_execution(plan, scenario.space_root);
    evidence.push_back("执行：ok=" + std::string(outcome.ok ? "true" : "false") + "，复制=" +
                       std::to_string(outcome.copied) + "，失败=" + std::to_string(outcome.failed) +
                       "，失败原因=" + normalize_slashes(outcome.failure));
    check(outcome.ok, evidence,
          "执行成功" + (outcome.ok ? std::string{} : "：" + normalize_slashes(outcome.failure)));
    check(file_exists(scenario.local_root, kRemoteOnly), evidence,
          "对端独有内容到达本端");
    check(read_file(scenario.local_root, kRemoteOnly) == std::optional<std::string>(kRemoteContent),
          evidence, "本端获得的内容与对端一致");
    check(read_file(scenario.remote_root, kRemoteOnly) == std::optional<std::string>(kRemoteContent),
          evidence, "对端源文件仍在且内容未变");
    check(!path_exists(tx_backup_root(path_from_utf8(scenario.space_root), "dg3-s10-pull") /
                       path_from_utf8(kRemoteOnly)),
          evidence, "对端源文件没有被覆盖保护移入备份区");
    check_space_layout(scenario, outcome, evidence);
    check(true, evidence, "附加结论：对端独有新增可以拉回本端");
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

std::string now_stamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    if (localtime_s(&local, &now) != 0) {
        return "unknown";
    }
#else
    if (localtime_r(&now, &local) == nullptr) {
        return "unknown";
    }
#endif
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d%02d%02d-%02d%02d%02d", local.tm_year + 1900,
                  local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    return buffer;
}

// Repository root: the run directory defaults below <repo>/build/evidence. The
// executable normally runs from the build tree, so the search walks upwards
// until it finds the repository marker.
fs::path find_repository_root() {
    std::error_code code;
    fs::path candidate = fs::current_path(code);
    if (code) {
        return fs::path(".");
    }
    for (int level = 0; level < 6; ++level) {
        if (fs::exists(candidate / "CMakePresets.json", code) &&
            fs::is_directory(candidate / "core", code)) {
            return candidate;
        }
        if (!candidate.has_parent_path()) {
            break;
        }
        candidate = candidate.parent_path();
    }
    return fs::current_path(code);
}

std::string printable_path(const fs::path& path) {
    std::error_code code;
    const fs::path absolute = fs::absolute(path, code);
    return path_to_utf8(code ? path : absolute);
}

bool removed_fully(const fs::path& root) {
    std::error_code code;
    fs::remove_all(root, code);
    return !code;
}

void print_usage() {
    std::cout << "用法：stsync_dg3_acceptance [--work <目录>] [--keep] [--verbose] [--help]\n"
              << "  --work     运行目录，默认 <仓库>/build/evidence/dg3-<时间戳>\n"
              << "  --keep     成功时也保留运行目录（失败时总是保留）\n"
              << "  --verbose  同时打印通过项的逐条证据\n"
              << "  --help     打印本说明\n";
}

}  // namespace

Dg3AcceptanceResult run_dg3_acceptance(const Dg3AcceptanceOptions& options) {
    Dg3AcceptanceResult result;

    fs::path work_directory;
    if (!options.work_directory.empty()) {
        work_directory = path_from_utf8(options.work_directory);
    } else {
        work_directory = find_repository_root() / "build" / "evidence" /
                         path_from_utf8("dg3-" + now_stamp());
    }
    std::error_code code;
    fs::create_directories(work_directory, code);
    if (code) {
        std::cerr << "错误：无法创建运行目录：" << printable_path(work_directory) << "\n";
        result.failed = 1;
        return result;
    }

    Report report;
    std::cout << "== DG3 验收运行 ==" << "\n";
    std::cout << "运行目录=" << printable_path(work_directory) << "\n";
    std::cout << "映射=" << kMappingId << "，设备对=" << kDevicePair << "\n";

    const auto started = std::chrono::steady_clock::now();

    const std::vector<ScenarioRun> runs{
        {"DG3-1", "独立新增：两端各自新增不同路径并互相复制，双向都可执行",
         [&]() { scenario_independent_additions(work_directory); }, true},
        {"DG3-2", "同名冲突：保留双方副本与改名方案",
         [&]() { scenario_same_name_conflict(work_directory); }, true},
        {"DG3-3", "删除与修改冲突：两种裁决都可用且结果正确",
         [&]() { scenario_delete_vs_modify(work_directory); }, true},
        {"DG3-4", "单端删除传播：目标进入回收站且原位置消失",
         [&]() { scenario_delete_propagation(work_directory); }, true},
        {"DG3-5", "预览后文件变化：verify_preview 标出且不按旧计划执行",
         [&]() { scenario_changed_after_preview(work_directory); }, true},
        {"DG3-6", "取消：已完成项落盘、日志可读、未执行项原状",
         [&]() { scenario_cancellation(work_directory); }, true},
        {"DG3-7", "异常退出与恢复：未提交恢复一致，已提交不回滚",
         [&]() { scenario_recovery_after_crash(work_directory); }, true},
        {"DG3-8", "共识持久化：重载后判定与内存一致",
         [&]() { scenario_consensus_persistence(work_directory); }, true},
        {"DG3-9", "附加：暂存校验不替换目标、工作区位于同步元数据下",
         [&]() { scenario_staging_verification(work_directory); }, true},
        {"DG3-10", "附加：对端独有新增可拉回本端且源文件不受损",
         [&]() { scenario_pull_direction(work_directory); }, true},
    };

    const std::vector<std::string> sections{
        "场景 1 独立新增",   "场景 2 同名冲突",   "场景 3 删除与修改冲突", "场景 4 单端删除传播",
        "场景 5 预览后变化", "场景 6 取消",       "场景 7 异常退出与恢复", "场景 8 共识持久化",
        "附加 9 暂存校验",   "附加 10 拉取方向",
    };

    for (std::size_t index = 0; index < runs.size(); ++index) {
        report.section(index < sections.size() ? sections[index] : runs[index].id);
        run_scenario(report, runs[index]);
    }

    result.recorded = static_cast<int>(report.conclusions());
    result.passed = static_cast<int>(report.required_passed());
    result.failed = static_cast<int>(report.required_failed());
    result.conclusion_fingerprint = report.fingerprint();
    result.report_path = printable_path(work_directory / path_from_utf8("dg3-report.txt"));

    const auto finished = std::chrono::steady_clock::now();
    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(finished - started);

    std::ostringstream header;
    header << "DG3/P3 验收报告\n";
    header << "运行目录=" << printable_path(work_directory) << "\n";
    header << "映射=" << kMappingId << "，设备对=" << kDevicePair << "\n";
    header << "耗时毫秒=" << elapsed_ms.count() << "\n";

    const std::string body = header.str() + report.text();

    bool wrote = false;
    {
        std::ofstream stream(path_from_utf8(result.report_path), std::ios::binary | std::ios::trunc);
        if (stream) {
            stream.write(body.data(), static_cast<std::streamsize>(body.size()));
            stream.flush();
            wrote = static_cast<bool>(stream);
        }
    }
    std::cout << body;
    if (!wrote) {
        std::cerr << "错误：无法写入报告：" << result.report_path << "\n";
        ++result.failed;
    } else {
        std::cout << "报告路径=" << result.report_path << "\n";
    }

    if (result.failed == 0 && !options.keep_work_directory) {
        if (!removed_fully(work_directory)) {
            std::cout << "注意：运行目录未能删除：" << printable_path(work_directory) << "\n";
        }
    } else {
        std::cout << "运行目录保留=" << printable_path(work_directory) << "\n";
    }
    return result;
}

}  // namespace stsync::desktop

// The tool entry point: parses the arguments and runs the acceptance run.
int dg3_main(int argc, char** argv) {
    stsync::desktop::Dg3AcceptanceOptions options;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--help" || argument == "-h") {
            stsync::desktop::print_usage();
            return 0;
        }
        if (argument == "--keep") {
            options.keep_work_directory = true;
            continue;
        }
        if (argument == "--verbose") {
            options.verbose = true;
            continue;
        }
        if (argument == "--work") {
            if (index + 1 >= argc) {
                std::cerr << "错误：--work 需要一个目录参数\n";
                return 2;
            }
            options.work_directory = argv[++index];
            continue;
        }
        std::cerr << "错误：未知参数 " << argument << "\n";
        stsync::desktop::print_usage();
        return 2;
    }

    const stsync::desktop::Dg3AcceptanceResult result =
        stsync::desktop::run_dg3_acceptance(options);
    std::cout << "必过项：" << result.passed << " 通过，" << result.failed << " 失败。\n";
    return result.failed == 0 ? 0 : 1;
}

#if defined(_WIN32)
int wmain(int argc, wchar_t** wide_argv) {
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int index = 0; index < argc; ++index) {
        arguments.push_back(stsync::desktop::path_to_utf8(std::filesystem::path(wide_argv[index])));
    }
    std::vector<char*> argv;
    for (auto& argument : arguments) argv.push_back(argument.data());
    return dg3_main(argc, argv.data());
}
#else
int main(int argc, char** argv) { return dg3_main(argc, argv); }
#endif
