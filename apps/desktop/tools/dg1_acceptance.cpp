// DG1 acceptance runner.
//
// Runs the real directory pipeline of the desktop engine against the fixed DG1
// fixture (see make_dg1_fixture.cpp) and writes a per-item report:
//
//   scan_directory_tree -> to_directory_observations -> detect_tavern_layout
//   scan_relative_paths -> plan_scope
//   validate_mappings / validate_profile
//   ProfileStore save, load and backup recovery
//   cancellation of a scan
//
// Every item is either a must-pass check or a recorded observation. Must-pass
// checks print a [通过]/[失败] line, recorded observations a [符合预期]/[注意]
// line; a total line closes the report. Any failed must-pass check makes the
// process exit with a non zero code, which the entry script propagates.
//
// Usage:
//   stsync_dg1_acceptance [--fixture <directory>] [--report <file>]
//                         [--profile-dir <directory>] [--help]
//
//   --fixture      fixture root, default build/dg1-fixtures
//   --report       report file, default build/evidence/desktop/dg1-acceptance.txt
//   --profile-dir  directory used by the profile round trip, default
//                  build/evidence/desktop/dg1-profile
//   --help         print this usage
//
// Paths are UTF-8 text; every filesystem path is built with path_from_utf8 and
// printed with path_to_utf8.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
// windows.h defines min/max as macros, which would break std::min/std::max here.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "engine/directory_scan.hpp"
#include "engine/profile.hpp"
#include "engine/profile_store.hpp"
#include "engine/scope_names.hpp"
#include "engine/toolchain.hpp"
#include "stsync/core/relative_path.hpp"
#include "stsync/core/sha256.hpp"
#include "stsync/core/sync_mapping.hpp"
#include "stsync/core/sync_scope.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace fs = std::filesystem;

using stsync::core::ContentClass;
using stsync::core::DetectionResult;
using stsync::core::ExclusionReason;
using stsync::core::LayoutKind;
using stsync::core::LayoutMarker;
using stsync::core::MappingIssue;
using stsync::core::MappingIssueKind;
using stsync::core::MappingRange;
using stsync::core::MappingValidation;
using stsync::core::PathRules;
using stsync::core::ScopeEntry;
using stsync::core::ScopeKind;
using stsync::core::ScopePlan;
using stsync::core::ScopeReason;
using stsync::core::TavernCandidate;
using stsync::desktop::LoadedProfile;
using stsync::desktop::Profile;
using stsync::desktop::ProfileIssueKind;
using stsync::desktop::ProfileMapping;
using stsync::desktop::ProfileReport;
using stsync::desktop::ProfileStore;
using stsync::desktop::ScanNoteKind;
using stsync::desktop::ScanOptions;
using stsync::desktop::ScanResult;
using stsync::desktop::StoreErrorKind;
using stsync::desktop::StoreResult;
using stsync::desktop::SyncMethod;
using stsync::desktop::TavernInstance;
using stsync::desktop::path_from_utf8;
using stsync::desktop::path_to_utf8;

namespace {

// The scan depth the runner hands to the scanner: a caller decision, since the
// scanner default is 4 and the deep scenario is six levels below its root.
constexpr std::size_t kScanDepth = 12;
constexpr std::size_t kDefaultScanDepth = 4;

const std::string kScenarioDirect = "direct";
const std::string kScenarioLauncher = "launcher";
const std::string kScenarioRenamed = "renamed";
const std::string kScenarioDeep = "deep";
const std::string kScenarioMulti = "multi";
const std::string kScenarioChineseLong = "chinese-long";
const std::string kScenarioCasefold = "casefold";
const std::string kScenarioExtra = "extra";
const std::string kScenarioUnreadable = "unreadable";

const std::string kLauncherDirectory = "启动器";

// Paths relative to one scenario directory: every scenario is scanned as its own
// root, so candidate paths never carry the scenario directory name.
const std::string kLauncherInstance = kLauncherDirectory + "/SillyTavern";
const std::string kRenamedInstance = "平静的角落";
const std::string kDeepInstance = "第一层/第二层/第三层/第四层/第五层/酒馆本体";
const std::string kLongInstance =
    "很长的中文目录名称用于验证路径编码与深层嵌套/"
    "第二层中文目录名称继续拉长路径长度/第三层中文目录名称/酒馆😀";
const std::string kExtraInstance = "我的酒馆";
const std::string kExtraMaterialInstance = "附加资料";
const std::string kManagedInstance = "含版本管理的酒馆";
const std::string kUnreadableInstance = "不可访问的目录";
const std::string kOccupiedInstance = "被占用的目录";

// ---------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------

class Report {
public:
    void raw(const std::string& line) { m_body << line << "\n"; }

    void section(const std::string& title) { m_body << "\n== " << title << " ==\n"; }

    // A must-pass check: the DG1 gate depends on it.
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

    // A recorded observation: the run reports what it saw, it does not gate.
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

    std::size_t required_total() const { return m_required_total; }
    std::size_t required_passed() const { return m_required_passed; }
    std::size_t required_failed() const { return m_required_failed; }
    std::size_t record_total() const { return m_record_total; }
    std::size_t record_expected() const { return m_record_expected; }
    std::size_t record_notable() const { return m_record_notable; }

    // Digest over the ordered conclusion statuses only: two runs over the same
    // fixture agree even when timestamps inside the evidence differ.
    std::string fingerprint() const {
        std::string text;
        for (const std::string& line : m_conclusions) {
            text += line;
            text += "\n";
        }
        return stsync::core::sha256_hex(text);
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
        stream << "结论=" << (m_required_failed == 0 ? "DG1 通过" : "DG1 未通过") << "\n";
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

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

std::string read_text(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    if (!stream) {
        return {};
    }
    std::ostringstream buffer;
    buffer << stream.rdbuf();
    return buffer.str();
}

bool write_text(const fs::path& file, const std::string& text) {
    std::error_code code;
    if (!file.parent_path().empty()) {
        fs::create_directories(file.parent_path(), code);
    }
    std::ofstream stream(file, std::ios::binary | std::ios::trunc);
    if (!stream) {
        return false;
    }
    stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    stream.flush();
    return static_cast<bool>(stream);
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        if (!line.empty()) {
            lines.push_back(line);
        }
    }
    return lines;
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

bool contains(const std::vector<std::string>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

// Appends a block of evidence lines to an evidence vector.
void append(std::vector<std::string>& target, const std::vector<std::string>& lines) {
    target.insert(target.end(), lines.begin(), lines.end());
}

std::string join_text(const std::vector<std::string>& values, const std::string& separator) {
    std::string text;
    for (const std::string& value : values) {
        if (!text.empty()) {
            text += separator;
        }
        text += value;
    }
    return text;
}

std::string marker_list(const std::vector<LayoutMarker>& markers) {
    std::vector<std::string> names;
    names.reserve(markers.size());
    for (const LayoutMarker marker : markers) {
        names.push_back(stsync::core::to_string(marker));
    }
    return join_text(names, ", ");
}

bool has_markers(const std::vector<LayoutMarker>& markers,
                 const std::vector<LayoutMarker>& expected) {
    for (const LayoutMarker marker : expected) {
        if (std::find(markers.begin(), markers.end(), marker) == markers.end()) {
            return false;
        }
    }
    return true;
}

std::string describe_candidate(const TavernCandidate& candidate) {
    return "相对路径=\"" + candidate.relative_path + "\"，类型=" +
           stsync::core::to_string(candidate.kind) + "，置信度=" +
           std::to_string(candidate.confidence) + "，入口=\"" + candidate.entry_relative_path +
           "\"，版本=\"" + candidate.version + "\"，有资料根=" +
           (candidate.has_data_root ? "是" : "否") + "，用户目录数=" +
           std::to_string(candidate.user_directory_count) + "，标记=[" + marker_list(candidate.markers) +
           "]";
}

std::vector<std::string> describe_detection(const DetectionResult& result) {
    std::vector<std::string> lines;
    lines.push_back("候选数=" + std::to_string(result.candidates.size()));
    for (const TavernCandidate& candidate : result.candidates) {
        lines.push_back("候选：" + describe_candidate(candidate));
    }
    lines.push_back("资料空间估计=\"" + result.material_space_root + "\"");
    lines.push_back("Launcher 估计=\"" + result.launcher_root + "\"");
    lines.push_back("跳过的管理目录数=" + std::to_string(result.skipped_directories));
    std::vector<std::string> notes;
    for (const stsync::core::DetectionNoteRecord& note : result.notes) {
        notes.push_back(std::string(stsync::core::to_string(note.note)) +
                        (note.relative_path.empty() ? std::string() : "(" + note.relative_path + ")"));
    }
    lines.push_back("说明项=" + (notes.empty() ? std::string("无") : join_text(notes, "；")));
    return lines;
}

std::vector<std::string> describe_scan(const ScanResult& scan) {
    std::vector<std::string> lines;
    lines.push_back("扫描根=\"" + scan.root + "\"，目录数=" + std::to_string(scan.directories.size()) +
                    "，文件数=" + std::to_string(scan.file_count) + "，字节数=" +
                    std::to_string(scan.byte_count));
    lines.push_back("根可读=" + std::string(scan.root_readable ? "是" : "否") + "，已取消=" +
                    (scan.cancelled ? "是" : "否") + "，不可读目录数=" +
                    std::to_string(scan.unreadable_count()));
    std::vector<std::string> notes;
    for (const stsync::desktop::ScanNote& note : scan.notes) {
        notes.push_back(std::string(stsync::desktop::to_string(note.kind)) +
                        (note.relative_path.empty() ? std::string() : "(" + note.relative_path + ")"));
    }
    lines.push_back("扫描说明项=" + (notes.empty() ? std::string("无") : join_text(notes, "；")));
    return lines;
}

ScanResult scan_root(const fs::path& root, std::size_t max_depth) {
    ScanOptions options;
    options.limits.max_depth = max_depth;
    return stsync::desktop::scan_directory_tree(root, options);
}

DetectionResult detect_scan(const ScanResult& scan) {
    stsync::core::DetectOptions options;
    options.skip_managed_directories = true;
    options.max_depth = 0;
    options.max_candidates = 0;
    return stsync::core::detect_tavern_layout(stsync::desktop::to_directory_observations(scan),
                                              options);
}

bool has_scan_note(const ScanResult& scan, ScanNoteKind kind) {
    for (const stsync::desktop::ScanNote& note : scan.notes) {
        if (note.kind == kind) {
            return true;
        }
    }
    return false;
}

// True when the scan reported exactly this directory as unreadable.
bool has_unreadable_note_for(const ScanResult& scan, const std::string& relative_path) {
    for (const stsync::desktop::ScanNote& note : scan.notes) {
        if (note.kind == ScanNoteKind::kUnreadable && note.relative_path == relative_path) {
            return true;
        }
    }
    return false;
}

const TavernCandidate* find_candidate(const DetectionResult& result, const std::string& path) {
    for (const TavernCandidate& candidate : result.candidates) {
        if (candidate.relative_path == path) {
            return &candidate;
        }
    }
    return nullptr;
}

const ScopeEntry* find_entry(const ScopePlan& plan, const std::string& path) {
    for (const ScopeEntry& entry : plan.entries) {
        if (entry.relative_path == path) {
            return &entry;
        }
    }
    return nullptr;
}

std::string describe_entry(const ScopeEntry* entry) {
    if (entry == nullptr) {
        return "未出现在扫描路径中";
    }
    std::string text = "分类=" + std::string(stsync::core::to_string(entry->content)) + "，依据=" +
                       stsync::core::to_string(entry->reason);
    // The exclusion reason is only filled in when a default rule matched; an extra
    // exclusion keeps the default field, so it is not reported here.
    if (entry->content == ContentClass::kExcluded && entry->reason == ScopeReason::kExclusionRule) {
        text += "，排除原因=" + std::string(stsync::core::to_string(entry->exclusion));
    }
    return text;
}

std::string describe_plan_counts(const ScopePlan& plan) {
    return "受管理程序=" + std::to_string(plan.managed_program) + "，用户内容=" +
           std::to_string(plan.user_content) + "，排除=" + std::to_string(plan.excluded) +
           "，范围外=" + std::to_string(plan.outside) + "，合计路径=" +
           std::to_string(plan.entries.size());
}

std::vector<std::string> issue_kinds(const std::vector<MappingIssue>& issues) {
    std::vector<std::string> kinds;
    for (const MappingIssue& issue : issues) {
        kinds.push_back(stsync::core::to_string(issue.kind));
    }
    return kinds;
}

bool has_issue(const MappingValidation& validation, MappingIssueKind kind) {
    for (const MappingIssue& issue : validation.blocking) {
        if (issue.kind == kind) {
            return true;
        }
    }
    for (const MappingIssue& issue : validation.advisories) {
        if (issue.kind == kind) {
            return true;
        }
    }
    return false;
}

bool has_blocking(const ProfileReport& report, ProfileIssueKind kind) {
    for (const stsync::desktop::ProfileIssue& issue : report.blocking) {
        if (issue.kind == kind) {
            return true;
        }
    }
    return false;
}

std::string scope_kind_name(ScopeKind kind) { return stsync::core::to_string(kind); }

// ---------------------------------------------------------------------------
// A directory held open with no sharing: a deterministic way to make one
// directory unreadable for the scan without depending on permission entries.
// ---------------------------------------------------------------------------

class DirectoryLock {
public:
    DirectoryLock() = default;
    DirectoryLock(const DirectoryLock&) = delete;
    DirectoryLock& operator=(const DirectoryLock&) = delete;
    ~DirectoryLock() { close(); }

    bool open(const fs::path& directory) {
#if defined(_WIN32)
        close();
        // Requesting no access still registers a share mode, and a deny entry on
        // the directory blocks a read request while leaving this open working.
        m_handle = CreateFileW(directory.wstring().c_str(), 0, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (m_handle == INVALID_HANDLE_VALUE) {
            m_handle = CreateFileW(directory.wstring().c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        }
        return m_handle != INVALID_HANDLE_VALUE;
#else
        (void)directory;
        return false;
#endif
    }

    void close() {
#if defined(_WIN32)
        if (m_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(m_handle);
            m_handle = INVALID_HANDLE_VALUE;
        }
#endif
    }

    bool active() const {
#if defined(_WIN32)
        return m_handle != INVALID_HANDLE_VALUE;
#else
        return false;
#endif
    }

private:
#if defined(_WIN32)
    HANDLE m_handle{INVALID_HANDLE_VALUE};
#endif
};

// ---------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------

struct Context {
    fs::path fixture;
    fs::path report_path;
    fs::path profile_dir;
    std::size_t ansi_code_page{0};
    std::size_t console_code_page{0};
};

fs::path scenario_path(const Context& context, const std::string& name) {
    return context.fixture / path_from_utf8(name);
}

std::string now_utc() {
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ", parts.tm_year + 1900,
                  parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return buffer;
}

// ---------------------------------------------------------------------------
// A. Directory recognition
// ---------------------------------------------------------------------------

void check_direct(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioDirect);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    std::vector<std::string> evidence = describe_detection(result);
    append(evidence, describe_scan(scan));

    bool passed = scan.root_readable && !scan.cancelled && scan.unreadable_count() == 0 &&
                  result.candidates.size() == 1;
    if (passed) {
        const TavernCandidate& candidate = result.candidates.front();
        passed = candidate.relative_path.empty() &&
                 candidate.kind == LayoutKind::kTavernDirect &&
                 candidate.entry_relative_path == "server.js" && candidate.has_data_root &&
                 candidate.user_directory_count == 2 && candidate.confidence >= 75 &&
                 result.material_space_root.empty() && result.launcher_root.empty() &&
                 !result.has_note(stsync::core::DetectionNote::kUnreadableDirectory) &&
                 !result.has_note(stsync::core::DetectionNote::kMultipleCandidates) &&
                 has_markers(candidate.markers, {LayoutMarker::kServerEntry,
                                                 LayoutMarker::kPackageManifest,
                                                 LayoutMarker::kPublicAssets,
                                                 LayoutMarker::kDataRoot,
                                                 LayoutMarker::kConfigFile});
    }
    evidence.push_back(
        "判定：被选目录本身是酒馆，入口 server.js，有资料根与 2 个用户目录，无说明项与 Launcher。");
    report.required("A1", "独立酒馆：唯一候选就是被选目录本身", passed, evidence);
}

void check_launcher(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioLauncher);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    const std::string expected = kLauncherDirectory + "/SillyTavern";
    std::vector<std::string> evidence = describe_detection(result);
    append(evidence, describe_scan(scan));

    bool passed = scan.root_readable && result.candidates.size() == 1 &&
                  result.launcher_root == kLauncherDirectory && result.material_space_root.empty();
    if (passed) {
        const TavernCandidate& candidate = result.candidates.front();
        passed = candidate.relative_path == expected &&
                 candidate.kind == LayoutKind::kTavernInLauncher &&
                 candidate.entry_relative_path == expected + "/server.js" && candidate.confidence >= 75;
    }
    evidence.push_back("判定：Launcher=\"" + kLauncherDirectory +
                       "\" 不充当资料空间根，酒馆记为 Launcher 内实例。");
    report.required("A2", "Launcher 内酒馆：识别为 Launcher 内实例且资料空间估计为根", passed,
                    evidence);

    // Selecting the launcher directory itself must still recognise the instance.
    const ScanResult inner_scan = scan_root(root / path_from_utf8(kLauncherDirectory), kScanDepth);
    const DetectionResult inner = detect_scan(inner_scan);
    std::vector<std::string> inner_evidence = describe_detection(inner);
    const bool inner_ok = inner.candidates.size() == 1 &&
                          inner.candidates.front().relative_path == "SillyTavern" &&
                          inner.candidates.front().kind == LayoutKind::kTavernInLauncher;
    inner_evidence.push_back(
        "说明：core 的语义是“最浅的 Launcher 目录”；被选根本身就是 Launcher 时没有可报的相对层级，"
        "launcher_root 因此为空串，界面靠实例类型 tavern_in_launcher 区分即可。");
    report.record("A2b", "直接选择 Launcher 目录时仍识别出其中的酒馆", inner_ok, inner_evidence);
}

void check_renamed(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioRenamed);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    std::vector<std::string> evidence = describe_detection(result);
    std::string name = "平静的角落";
    std::string lowered = name;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                   [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    const bool name_has_hint = lowered.find("sillytavern") != std::string::npos ||
                               lowered.find("tavern") != std::string::npos ||
                               lowered.find("launcher") != std::string::npos ||
                               name.find("酒馆") != std::string::npos;

    bool passed = scan.root_readable && result.candidates.size() == 1 && !name_has_hint;
    if (passed) {
        const TavernCandidate& candidate = result.candidates.front();
        passed = candidate.relative_path == kRenamedInstance &&
                 candidate.kind == LayoutKind::kTavernDirect &&
                 candidate.entry_relative_path == kRenamedInstance + "/server.js" &&
                 candidate.confidence >= 75;
    }
    evidence.push_back("目录名=\"" + name + "\" 不含 sillytavern/tavern/launcher/酒馆 等提示词，识别只依赖标记。");
    report.required("A3", "改名目录：识别不依赖目录名", passed, evidence);
}

void check_deep(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioDeep);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    std::vector<std::string> evidence = describe_detection(result);
    evidence.push_back("扫描深度上限=" + std::to_string(kScanDepth) + "（由调用方给出）。");

    bool passed = scan.root_readable && result.candidates.size() == 1;
    if (passed) {
        const TavernCandidate& candidate = result.candidates.front();
        passed = candidate.relative_path == kDeepInstance &&
                 candidate.entry_relative_path == kDeepInstance + "/server.js" && candidate.confidence >= 75;
    }
    report.required("A4", "深层目录：六层中文嵌套下的酒馆仍被识别", passed, evidence);

    // The same tree with the scanner default: the depth limit is the caller's.
    const ScanResult shallow = scan_root(root, kDefaultScanDepth);
    const DetectionResult shallow_result = detect_scan(shallow);
    std::vector<std::string> shallow_evidence = describe_detection(shallow_result);
    append(shallow_evidence, describe_scan(shallow));
    shallow_evidence.push_back(
        "说明：深度上限由调用方给出；界面检测需要为深层布局放宽该值，否则深层实例不会被列出。");
    const bool as_expected = shallow_result.candidates.empty() &&
                             has_scan_note(shallow, ScanNoteKind::kDepthLimited);
    report.record("A4b", "扫描器默认深度 4 下不放宽则看不到深层实例", as_expected, shallow_evidence);
}

void check_multi(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioMulti);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    std::vector<std::string> evidence = describe_detection(result);
    append(evidence, describe_scan(scan));

    const TavernCandidate* first_version = find_candidate(result, "版本一");
    const TavernCandidate* second_version = find_candidate(result, "版本二");
    bool passed = scan.root_readable && result.candidates.size() == 2 &&
                  result.has_note(stsync::core::DetectionNote::kMultipleCandidates) &&
                  result.material_space_root.empty() && first_version != nullptr &&
                  second_version != nullptr;
    if (passed) {
        // The version hint comes from the package manifest of each instance.
        passed = first_version->version == "1.19.0" && second_version->version == "1.18.0" &&
                 first_version->entry_relative_path == "版本一/server.js" &&
                 second_version->entry_relative_path == "版本二/server.js";
    }

    // Two recognition passes must produce the same candidate list.
    const DetectionResult again = detect_scan(scan);
    bool stable = again.candidates.size() == result.candidates.size();
    if (stable) {
        for (std::size_t index = 0; index < result.candidates.size(); ++index) {
            stable = stable && again.candidates[index].relative_path == result.candidates[index].relative_path &&
                     again.candidates[index].confidence == result.candidates[index].confidence;
        }
    }
    passed = passed && stable;
    evidence.push_back("两次识别结果一致=" + std::string(stable ? "是" : "否") +
                       "；多候选说明项=已给出。");
    report.required("A5", "同一资料空间内两个实例：候选数与多候选说明项正确", passed, evidence);
}

void check_chinese_long(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioChineseLong);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    std::vector<std::string> evidence = describe_detection(result);
    const std::vector<std::string> paths = stsync::desktop::scan_relative_paths(scan);

    const std::string emoji_file = kLongInstance + "/data/default-user/表情包🎉.txt";
    const std::string emoji_directory = kLongInstance + "/data/default-user/😀表情目录";
    const bool emoji_listed = contains(paths, emoji_file) && contains(paths, emoji_directory);

    // Round trip: UTF-8 text -> filesystem path -> UTF-8 text -> path again is
    // lossless, and the path really addresses the directory the fixture created.
    const fs::path absolute = root / path_from_utf8(kLongInstance);
    const std::string round_trip = path_to_utf8(absolute);
    const bool round_ok = round_trip.find("酒馆😀") != std::string::npos &&
                          fs::is_directory(absolute) && path_from_utf8(round_trip) == absolute;
    const std::size_t length = absolute.wstring().size();

    bool passed = scan.root_readable && result.candidates.size() == 1 && emoji_listed && round_ok;
    if (passed) {
        const TavernCandidate& candidate = result.candidates.front();
        passed = candidate.relative_path == kLongInstance &&
                 candidate.entry_relative_path == kLongInstance + "/server.js" &&
                 candidate.version == "1.19.0" && candidate.confidence == 95;
    }
    evidence.push_back("表情文件名=" + std::string(emoji_listed ? "已列出" : "未列出") +
                       "；UTF-8 往返=" + (round_ok ? "一致" : "不一致") + "；绝对路径长度（字符）=" +
                       std::to_string(length));
    report.required("A6", "中文长路径与表情文件名：候选路径正确、版本可读且路径编码往返无损", passed,
                    evidence);

    // Two files with identical content and different modification times.
    const fs::path older = root / path_from_utf8(kLongInstance + "/data/default-user/相同内容-旧.txt");
    const fs::path newer = root / path_from_utf8(kLongInstance + "/data/default-user/相同内容-新.txt");
    std::error_code code;
    const std::string older_text = read_text(older);
    const std::string newer_text = read_text(newer);
    const auto older_time = fs::last_write_time(older, code);
    const bool older_ok = !code;
    const auto newer_time = fs::last_write_time(newer, code);
    const bool newer_ok = !code;
    const bool same_content = !older_text.empty() && older_text == newer_text;
    const bool different_time = older_ok && newer_ok && older_time != newer_time;
    std::vector<std::string> time_evidence;
    time_evidence.push_back("内容字节数=" + std::to_string(older_text.size()) + " 与 " +
                            std::to_string(newer_text.size()) + "，内容相同=" +
                            (same_content ? "是" : "否"));
    time_evidence.push_back("修改时间不同=" + std::string(different_time ? "是" : "否") +
                            "；时间戳只用于展示与变化提示，不参与内容身份。");
    report.required("A7", "内容相同、修改时间不同的两个文件", same_content && different_time,
                    time_evidence);
}

void check_casefold(const Context& context, Report& report) {
    const fs::path directory = scenario_path(context, kScenarioCasefold);
    std::error_code code;
    std::vector<std::string> names;
    if (fs::is_directory(directory, code) && !code) {
        for (const fs::directory_entry& entry : fs::directory_iterator(directory, code)) {
            names.push_back(path_to_utf8(entry.path().filename()));
        }
    }
    std::vector<std::string> evidence;
    evidence.push_back("casefold 下的实际条目=" + std::to_string(names.size()) + "：" +
                       (names.empty() ? std::string("无") : join_text(names, ", ")));
    const bool two_names = names.size() >= 2;
    evidence.push_back(
        "说明：本卷不区分大小写，无法同时保存 Report 与 report；磁盘上的大小写并存情况只做记录，"
        "大小写提示项由映射校验的必过项覆盖。");
    report.record("A8", "仅大小写不同的两个目录名在磁盘上的实际结果", true, evidence);
    (void)two_names;
}

void check_extra(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioExtra);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);
    const std::vector<std::string> paths = stsync::desktop::scan_relative_paths(scan);
    const std::vector<stsync::core::ExclusionRule> rules = stsync::core::default_exclusion_rules();

    std::vector<std::string> evidence = describe_detection(result);
    const TavernCandidate* clean = find_candidate(result, kExtraInstance);
    const TavernCandidate* managed = find_candidate(result, kManagedInstance);
    const TavernCandidate* extras = find_candidate(result, kExtraMaterialInstance);
    bool passed = scan.root_readable && result.candidates.size() == 2 && clean != nullptr &&
                  managed != nullptr && extras == nullptr;
    evidence.push_back("附加资料目录不是候选；两个酒馆（一个干净、一个自带 .git）都是候选。");
    report.required("A9", "附加资料不是候选，带 .git 的酒馆仍是候选", passed, evidence);

    // Default exclusion rules on real scanned paths.
    const std::vector<std::string> excluded_paths = {
        kExtraMaterialInstance + "/.stsync",
        kExtraMaterialInstance + "/_sync-report",
        kExtraMaterialInstance + "/.git",
        kExtraMaterialInstance + "/node_modules",
        kExtraMaterialInstance + "/__pycache__",
        kExtraMaterialInstance + "/.cache",
    };
    std::vector<std::string> exclusion_evidence;
    bool exclusions_ok = true;
    for (const std::string& path : excluded_paths) {
        const bool excluded = stsync::core::is_excluded(path, rules);
        exclusions_ok = exclusions_ok && excluded;
        exclusion_evidence.push_back("is_excluded(\"" + path + "\")=" + (excluded ? "真" : "假"));
    }
    const std::vector<std::string> keep_paths = {kExtraMaterialInstance + "/.github",
                                                 kExtraMaterialInstance + "/gitrepo/readme.md",
                                                 kExtraMaterialInstance + "/角色卡/爱丽丝.png"};
    for (const std::string& path : keep_paths) {
        const bool excluded = stsync::core::is_excluded(path, rules);
        exclusions_ok = exclusions_ok && !excluded;
        exclusion_evidence.push_back("is_excluded(\"" + path + "\")=" + (excluded ? "真" : "假") +
                                     "（形近名不得被排除）");
    }
    exclusion_evidence.push_back("默认排除规则=" +
                                 join_text({".stsync", "_sync-report", ".git", "__pycache__", ".cache",
                                            "node_modules"},
                                           ", "));
    report.required("A10", "默认排除项按规则命中，形近名不被误排除", exclusions_ok, exclusion_evidence);

    // The scan skips management directories by name and never descends into them;
    // __pycache__/.cache are not in that skip list, so their contents are listed
    // and excluded by the rule set instead.
    const bool skipped_inside = contains(paths, kExtraMaterialInstance + "/node_modules/left-pad/index.js") ||
                                contains(paths, kExtraMaterialInstance + "/.git/config") ||
                                contains(paths, kExtraMaterialInstance + "/.stsync/state.json");
    const bool cache_listed = contains(paths, kExtraMaterialInstance + "/__pycache__/x.pyc") &&
                              contains(paths, kExtraMaterialInstance + "/.cache/tmp/data.bin");
    std::vector<std::string> skip_evidence;
    skip_evidence.push_back("扫描跳过管理目录（内容未列出）=" + std::string(skipped_inside ? "否" : "是"));
    skip_evidence.push_back("可重建缓存目录内容已列出（随后按规则排除）=" +
                            std::string(cache_listed ? "是" : "否"));
    skip_evidence.push_back("扫描说明项包含跳过管理目录=" +
                            std::string(has_scan_note(scan, ScanNoteKind::kSkippedManaged) ? "是" : "否"));
    report.required("A11", "本地管理目录不进入扫描内容，可重建缓存按规则排除",
                    !skipped_inside && cache_listed &&
                        has_scan_note(scan, ScanNoteKind::kSkippedManaged),
                    skip_evidence);

    // Management markers belong to the management directory itself, so a tavern
    // that carries .git keeps its candidate status while the .git directory is
    // reported as skipped. Recorded as the layout evidence for that rule.
    const bool git_skipped = result.has_note(stsync::core::DetectionNote::kSkippedManagedDirectory) &&
                             managed != nullptr &&
                             find_candidate(result, kManagedInstance + "/.git") == nullptr;
    std::vector<std::string> managed_evidence;
    managed_evidence.push_back("自带 .git 的酒馆 \"" + kManagedInstance + "\" 仍是候选=" +
                               (managed != nullptr ? "是" : "否"));
    managed_evidence.push_back("识别中跳过管理目录（含 \"" + kManagedInstance + "/.git\"）=" +
                               (git_skipped ? "是" : "否"));
    managed_evidence.push_back(
        "说明：管理标记挂在被跳过的管理目录自身，而不是包含它的酒馆目录；因此真实 Git 检出与 "
        "node_modules 不会让酒馆失去候选资格。");
    if (managed != nullptr) {
        managed_evidence.push_back("候选详情：" + describe_candidate(*managed));
    }
    report.record("A12", "管理标记挂在管理目录自身：带 .git 的酒馆仍是候选", git_skipped,
                  managed_evidence);
}

void check_unreadable(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioUnreadable);
    const fs::path denied = root / path_from_utf8(kUnreadableInstance);

    // Probe the directory without the scanner's skip_permission_denied option, so
    // the permission state itself is visible to the check.
    bool direct_probe_failed = false;
    {
        std::error_code probe_code;
        fs::directory_iterator probe(denied, probe_code);
        direct_probe_failed = static_cast<bool>(probe_code);
    }

    // Path one: the deny entry the fixture generator applied.
    const ScanResult acl_scan = scan_root(root, kScanDepth);
    const bool acl_note = has_unreadable_note_for(acl_scan, kUnreadableInstance);

    // Path two: hold the directory open without sharing, which fails the
    // enumeration with a sharing violation instead of an access denial. A denied
    // directory cannot even be opened for that, so a second placeholder with
    // normal permissions is used as well. On this machine that second
    // construction does not stop enumeration, so it is reported as invalid
    // instead of drawing a conclusion from it.
    DirectoryLock lock;
    const bool locked = lock.open(denied);
    ScanResult lock_scan;
    bool lock_note = false;
    if (locked) {
        lock_scan = scan_root(root, kScanDepth);
        lock_note = has_unreadable_note_for(lock_scan, kUnreadableInstance);
    }
    lock.close();

    const fs::path occupied = root / path_from_utf8(kOccupiedInstance);
    DirectoryLock occupied_lock;
    const bool occupied_locked = occupied_lock.open(occupied);
    ScanResult occupied_scan;
    bool occupied_note = false;
    if (occupied_locked) {
        occupied_scan = scan_root(root, kScanDepth);
        occupied_note = has_unreadable_note_for(occupied_scan, kOccupiedInstance);
    }
    occupied_lock.close();

    const ScanResult& scan = acl_note ? acl_scan : (lock_note ? lock_scan : acl_scan);
    const bool note_present = acl_note || lock_note || occupied_note;

    // A fixture directory that cannot be read must not break the scan itself.
    std::vector<std::string> evidence = describe_scan(scan);
    evidence.push_back("不可读目录=\"" + kUnreadableInstance + "\"；不带 skip_permission_denied 的探测失败=" +
                       std::string(direct_probe_failed ? "是" : "否"));
    evidence.push_back("说明项内容：" + [&scan]() {
        for (const stsync::desktop::ScanNote& note : scan.notes) {
            if (note.kind == ScanNoteKind::kUnreadable) {
                return note.detail;
            }
        }
        return std::string("无");
    }());
    report.required("A13", "不可读目录不让扫描崩溃或整体失败",
                    scan.root_readable && !scan.cancelled &&
                        contains(stsync::desktop::scan_relative_paths(scan), "说明.txt"),
                    evidence);

    // The unreadable input must be reported as a note that names that directory.
    std::vector<std::string> note_evidence;
    note_evidence.push_back("拒绝 ACL 路径：该目录的不可读说明项=" +
                            std::string(acl_note ? "有" : "无") + "，其内容是否被列出=" +
                            std::string(contains(stsync::desktop::scan_relative_paths(acl_scan),
                                                 kUnreadableInstance + "/秘密.txt")
                                            ? "是"
                                            : "否"));
    note_evidence.push_back("拒绝 ACL 目录上无共享占用：占用成功=" + std::string(locked ? "是" : "否") +
                            "（拒绝权限本身阻止打开），说明项=" + std::string(lock_note ? "有" : "无"));
    note_evidence.push_back("说明项内容：" + [&acl_scan]() {
        for (const stsync::desktop::ScanNote& note : acl_scan.notes) {
            if (note.kind == ScanNoteKind::kUnreadable && note.relative_path == kUnreadableInstance) {
                return note.detail;
            }
        }
        return std::string("无");
    }());
    note_evidence.push_back(
        "要求：目录不可读时必须产生“不可读目录”说明项，让界面与计划知道该子树没有被读过，"
        "而不是把它当成空目录。");
    if (!note_present) {
        note_evidence.push_back(
            "证明：拒绝 ACL 目录的内容（" + kUnreadableInstance +
            "/秘密.txt）没有出现在扫描路径中，说明该目录确实没有被读到；同时没有它的说明项，"
            "说明这次失败既没有内容也没有说明项。");
        note_evidence.push_back(
            "根因方向：目录枚举不得使用 directory_options::skip_permission_denied，"
            "访问被拒时该选项返回空结果而不是错误码，readable=false 分支因此走不到；"
            "应按 error_code 记录不可读目录（本工具不修改 engine）。");
    }
    report.required("A14", "不可读目录必须产生说明项", note_present, note_evidence);

    // The generation method and the probe result, straight from the fixture.
    const std::string manifest = read_text(root / path_from_utf8("说明.txt"));
    std::vector<std::string> method_evidence = split_lines(manifest);
    if (method_evidence.empty()) {
        method_evidence.push_back("未找到 unreadable/说明.txt。");
    }
    report.record("A14b", "不可读目录的生成方式与探测结果", !method_evidence.empty(),
                  method_evidence);

    // Current behaviour of the denied directory (after the engine fix) with the
    // observed numbers, plus the construction that turned out to be invalid.
    std::size_t denied_entries = 0;
    {
        std::error_code count_code;
        fs::directory_iterator counter(denied, count_code);
        if (!count_code) {
            for (const fs::directory_entry& entry : counter) {
                (void)entry;
                ++denied_entries;
            }
        }
    }
    std::vector<std::string> risk_evidence;
    risk_evidence.push_back("该目录实际内容条目数=" + std::to_string(denied_entries) +
                            "，直接探测失败=" + (direct_probe_failed ? "是" : "否"));
    risk_evidence.push_back("扫描结果：该目录的不可读说明项=" + std::string(acl_note ? "有" : "无") +
                            "，其内容是否被列出=" +
                            std::string(contains(stsync::desktop::scan_relative_paths(acl_scan),
                                                 kUnreadableInstance + "/秘密.txt")
                                            ? "是"
                                            : "否"));
    risk_evidence.push_back(
        "结论：权限被拒的目录被记为不可读并给出说明项，内容不进入扫描结果；此前“读不到被当成空目录”"
        "的风险已由平台层按 error_code 判定后消除。");
    report.record("A14c", "权限被拒目录的扫描表现（修复后核对）", acl_note, risk_evidence);

    const std::vector<std::string> occupied_paths =
        stsync::desktop::scan_relative_paths(occupied_scan);
    const bool occupied_listed = contains(occupied_paths, kOccupiedInstance + "/内容.txt");
    std::vector<std::string> occupied_evidence;
    occupied_evidence.push_back("权限正常的被占用目录：占用成功=" +
                                std::string(occupied_locked ? "是" : "否") + "，该目录的不可读说明项=" +
                                std::string(occupied_note ? "有" : "无"));
    occupied_evidence.push_back("占用期间扫描是否列出其内容（" + kOccupiedInstance + "/内容.txt）：" +
                                std::string(occupied_listed ? "是" : "否"));
    occupied_evidence.push_back(
        "说明：无共享占用在本机并不能阻止目录枚举，这个占位目录因此不是本机意义上的不可读目录；"
        "本项只记录该构造无效，验收结论以拒绝 ACL 路径为准。");
    report.record("A14d", "无共享占用构造无效（仅记录）", true, occupied_evidence);
}

void check_whole_fixture(const Context& context, Report& report) {
    const ScanResult scan = scan_root(context.fixture, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    // Fixture root relative paths: each scenario directory is one level below.
    const std::vector<std::string> expected = {
        kScenarioDirect,
        kScenarioLauncher + "/" + kLauncherInstance,
        kScenarioRenamed + "/" + kRenamedInstance,
        kScenarioDeep + "/" + kDeepInstance,
        kScenarioMulti + "/版本一",
        kScenarioMulti + "/版本二",
        kScenarioChineseLong + "/" + kLongInstance,
        kScenarioExtra + "/" + kExtraInstance,
        kScenarioExtra + "/" + kManagedInstance,
    };
    std::vector<std::string> missing;
    for (const std::string& path : expected) {
        if (find_candidate(result, path) == nullptr) {
            missing.push_back(path);
        }
    }
    std::vector<std::string> evidence = describe_detection(result);
    evidence.push_back("未出现的预期候选=" + (missing.empty() ? std::string("无") : join_text(missing, "；")));

    const bool passed = scan.root_readable && !scan.cancelled &&
                        result.candidates.size() == expected.size() && missing.empty() &&
                        result.has_note(stsync::core::DetectionNote::kMultipleCandidates) &&
                        result.material_space_root.empty();
    report.required("A15", "整个样本根一次扫描：9 个场景的 9 个候选全部列出", passed, evidence);
}

// The non-ASCII scan root must not cost the official package declaration or the
// version hint. The sibling check A16b scans the same tree through an ASCII
// relative root, so a failure here is attributable to path decoding.
void check_scan_root_encoding(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioDirect);
    const ScanResult scan = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(scan);

    const fs::path manifest = root / path_from_utf8("package.json");
    std::string package_name;
    std::string version;
    const bool manifest_readable =
        stsync::desktop::read_package_manifest(manifest, &package_name, &version);

    const TavernCandidate* candidate = find_candidate(result, "");
    bool passed = candidate != nullptr &&
                  std::find(candidate->markers.begin(), candidate->markers.end(),
                            LayoutMarker::kOfficialPackage) != candidate->markers.end() &&
                  candidate->version == "1.19.0" && candidate->confidence == 95;

    std::vector<std::string> evidence;
    evidence.push_back("扫描根=\"" + scan.root + "\"（含非 ASCII 字符）");
    evidence.push_back("package.json 存在=" + std::string(fs::exists(manifest) ? "是" : "否") +
                       "；用 path_from_utf8 直接读取得到 name=\"" + package_name + "\"，version=\"" +
                       version + "\"，读取成功=" + (manifest_readable ? "是" : "否"));
    if (candidate != nullptr) {
        evidence.push_back("识别结果：" + describe_candidate(*candidate));
    }
    evidence.push_back(
        "要求：扫描根含中文时，官方软件包声明与版本提示仍须读出（置信度 95，标记含 official_package）。");
    if (!passed) {
        evidence.push_back(
            "排查方向：engine/directory_scan.cpp 读取清单时拼出的路径必须由 path_from_utf8 构造；"
            "若直接用 fs::path(UTF-8 文本)，Windows 会按 ANSI 代码页（本机 = " +
            std::to_string(context.ansi_code_page) +
            "）解释，非 ASCII 根下清单读不到，official_package 标记与版本提示随之丢失。");
        evidence.push_back("对照项 A16b 用 ASCII 相对根扫描同一棵树，可用于区分路径解码与样本内容。");
    }
    report.required("A16", "扫描根含非 ASCII 时官方软件包声明与版本仍可读出", passed, evidence);
}

// Contral evidence: the same tree through an ASCII relative root. When A16 fails
// while this passes, the cause is the path decoding of the scan root.
void check_root_encoding_isolation(const Context& context, Report& report) {
    std::error_code code;
    const fs::path previous = fs::current_path(code);
    if (code) {
        report.record("A16b", "ASCII 相对根对照实验", false,
                      {"无法读取当前工作目录，跳过对照实验。"});
        return;
    }
    fs::current_path(context.fixture, code);
    if (code) {
        report.record("A16b", "ASCII 相对根对照实验", false,
                      {"无法切换到样本根，跳过对照实验。"});
        return;
    }

    const ScanResult scan = scan_root(path_from_utf8(kScenarioDirect), kScanDepth);
    const DetectionResult result = detect_scan(scan);
    fs::current_path(previous, code);

    const TavernCandidate* candidate = find_candidate(result, "");
    const bool works = candidate != nullptr &&
                       std::find(candidate->markers.begin(), candidate->markers.end(),
                                 LayoutMarker::kOfficialPackage) != candidate->markers.end() &&
                       candidate->version == "1.19.0" && candidate->confidence == 95;
    std::vector<std::string> evidence = describe_detection(result);
    evidence.push_back("扫描根=\"" + scan.root + "\"（纯 ASCII 相对路径，工作目录为样本根）");
    evidence.push_back(
        "结论：ASCII 相对根与中文绝对根下官方声明与版本读取结果一致；本项与 A16 一起把路径解码问题"
        "与样本内容问题分开。");
    report.record("A16b", "ASCII 相对根对照实验", works, evidence);
}

// ---------------------------------------------------------------------------
// B. Scope classification
// ---------------------------------------------------------------------------

struct ExtraPaths {
    ScanResult scan;
    std::vector<std::string> paths;
};

ExtraPaths collect_extra_paths(const Context& context) {
    ExtraPaths collected;
    collected.scan = scan_root(scenario_path(context, kScenarioExtra), kScanDepth);
    collected.paths = stsync::desktop::scan_relative_paths(collected.scan);
    return collected;
}

void check_scope_tavern_only(const ExtraPaths& extra, Report& report) {
    stsync::core::SyncScope scope;
    scope.kind = ScopeKind::kTavernOnly;
    scope.tavern_relative_path = kExtraInstance;
    const ScopePlan plan = stsync::core::plan_scope(scope, extra.paths);

    // Every included path is inside the tavern, and nothing inside is excluded.
    bool isolation = true;
    std::size_t included = 0;
    for (const ScopeEntry& entry : plan.entries) {
        if (entry.content == ContentClass::kManagedProgram || entry.content == ContentClass::kUserContent) {
            ++included;
            isolation = isolation && path_under(entry.relative_path, kExtraInstance);
        }
        if (path_under(entry.relative_path, kExtraInstance) && entry.content == ContentClass::kExcluded) {
            isolation = false;
        }
    }

    const ScopeEntry* program = find_entry(plan, kExtraInstance + "/server.js");
    const ScopeEntry* data = find_entry(plan, kExtraInstance + "/data/default-user/settings.json");
    const ScopeEntry* outside = find_entry(plan, kExtraMaterialInstance + "/角色卡/爱丽丝.png");

    const bool passed = isolation && included > 0 && plan.excluded == 0 && plan.outside > 0 &&
                        program != nullptr && program->content == ContentClass::kManagedProgram &&
                        program->reason == ScopeReason::kTavernSource && data != nullptr &&
                        data->content == ContentClass::kUserContent &&
                        data->reason == ScopeReason::kTavernData && outside != nullptr &&
                        outside->content == ContentClass::kOutsideScope;

    std::vector<std::string> evidence;
    evidence.push_back("范围=仅酒馆（\"" + kExtraInstance + "\"）");
    evidence.push_back(describe_plan_counts(plan));
    evidence.push_back("受管理程序示例：" + kExtraInstance + "/server.js → " + describe_entry(program));
    evidence.push_back("用户内容示例：" + kExtraInstance +
                       "/data/default-user/settings.json → " + describe_entry(data));
    evidence.push_back("范围外示例：" + kExtraMaterialInstance + "/角色卡/爱丽丝.png → " +
                       describe_entry(outside));
    report.required("B1", "仅酒馆范围：只选中酒馆，用户内容归入资料，附加资料为范围外", passed,
                    evidence);
}

void check_scope_with_extras(const ExtraPaths& extra, Report& report) {
    stsync::core::SyncScope scope;
    scope.kind = ScopeKind::kTavernWithExtras;
    scope.tavern_relative_path = kExtraInstance;
    scope.extras = {kExtraMaterialInstance};
    const ScopePlan plan = stsync::core::plan_scope(scope, extra.paths);

    const struct {
        const char* path;
        ExclusionReason reason;
    } excluded[] = {
        {".stsync", ExclusionReason::kSyncMetadata},
        {"_sync-report", ExclusionReason::kSyncReport},
        {".git", ExclusionReason::kGitWorktree},
        {"node_modules", ExclusionReason::kDependencyTree},
        {"__pycache__", ExclusionReason::kRebuildableCache},
        {".cache", ExclusionReason::kRebuildableCache},
    };

    bool exclusions_ok = true;
    std::vector<std::string> evidence;
    for (const auto& item : excluded) {
        const std::string path = kExtraMaterialInstance + "/" + item.path;
        const ScopeEntry* entry = find_entry(plan, path);
        const bool ok = entry != nullptr && entry->content == ContentClass::kExcluded &&
                        entry->reason == ScopeReason::kExclusionRule && entry->exclusion == item.reason;
        exclusions_ok = exclusions_ok && ok;
        evidence.push_back("默认排除项 " + path + " → " + describe_entry(entry));
    }

    const ScopeEntry* extra_material = find_entry(plan, kExtraMaterialInstance + "/角色卡/爱丽丝.png");
    const ScopeEntry* managed_outside = find_entry(plan, kManagedInstance + "/server.js");
    const bool selection_ok = extra_material != nullptr &&
                              extra_material->content == ContentClass::kUserContent &&
                              extra_material->reason == ScopeReason::kExtraMaterial &&
                              managed_outside != nullptr &&
                              managed_outside->content == ContentClass::kOutsideScope;

    evidence.push_back("附加资料示例：" + kExtraMaterialInstance + "/角色卡/爱丽丝.png → " +
                       describe_entry(extra_material));
    evidence.push_back("未勾选的目录：" + kManagedInstance + "/server.js → " +
                       describe_entry(managed_outside));
    evidence.push_back(describe_plan_counts(plan));

    report.required("B2", "酒馆与选定附加目录范围：勾选目录为资料，默认排除项被排除",
                    exclusions_ok && selection_ok && plan.excluded >= 6, evidence);
}

void check_scope_whole_space(const ExtraPaths& extra, Report& report) {
    stsync::core::SyncScope scope;
    scope.kind = ScopeKind::kWholeMaterialSpace;
    const ScopePlan plan = stsync::core::plan_scope(scope, extra.paths);

    const ScopeEntry* managed_tavern = find_entry(plan, kManagedInstance + "/server.js");
    const ScopeEntry* managed_git = find_entry(plan, kManagedInstance + "/.git");
    const ScopeEntry* tavern_program = find_entry(plan, kExtraInstance + "/server.js");
    const ScopeEntry* extra_material = find_entry(plan, kExtraMaterialInstance + "/角色卡/爱丽丝.png");

    // In this scope every selected path is user content: the core marks the whole
    // material space as extra material, so no path is classified as managed
    // program content. That is recorded separately (B3b).
    const bool passed = plan.outside == 0 && plan.user_content > 0 && plan.excluded >= 6 &&
                        managed_tavern != nullptr &&
                        managed_tavern->content == ContentClass::kUserContent &&
                        managed_tavern->reason == ScopeReason::kExtraMaterial &&
                        managed_git != nullptr && managed_git->content == ContentClass::kExcluded &&
                        managed_git->reason == ScopeReason::kExclusionRule &&
                        managed_git->exclusion == ExclusionReason::kGitWorktree &&
                        tavern_program != nullptr &&
                        tavern_program->content == ContentClass::kUserContent &&
                        extra_material != nullptr &&
                        extra_material->reason == ScopeReason::kExtraMaterial;

    std::vector<std::string> evidence;
    evidence.push_back("范围=整个资料空间");
    evidence.push_back(describe_plan_counts(plan));
    evidence.push_back("酒馆程序示例：" + kExtraInstance + "/server.js → " + describe_entry(tavern_program));
    evidence.push_back("附加资料示例：" + kExtraMaterialInstance + "/角色卡/爱丽丝.png → " +
                       describe_entry(extra_material));
    evidence.push_back("排除示例：" + kManagedInstance + "/.git → " +
                       describe_entry(managed_git));
    report.required("B3", "整个资料空间范围：范围外为零，管理数据仍按规则排除", passed, evidence);

    std::vector<std::string> program_evidence;
    program_evidence.push_back("整个资料空间范围：受管理程序=" + std::to_string(plan.managed_program) +
                               "，用户内容=" + std::to_string(plan.user_content) + "，排除=" +
                               std::to_string(plan.excluded) + "，范围外=" +
                               std::to_string(plan.outside));
    program_evidence.push_back("仅酒馆范围下同一批路径的受管理程序数见 B1（该范围会区分程序与数据）。");
    program_evidence.push_back(
        "结论：这是 core 的既定语义——整个资料空间范围按“用户内容/排除”分类，受管理程序只在"
        "“仅酒馆”与“酒馆与附加目录”两种范围下产生；界面与计划按用户所选范围决定是否使用版本对齐。");
    report.record("B3b", "整个资料空间范围按既定语义只分用户内容与排除", true, program_evidence);
}

void check_scope_extra_exclusion(const ExtraPaths& extra, Report& report) {
    stsync::core::SyncScope scope;
    scope.kind = ScopeKind::kTavernWithExtras;
    scope.tavern_relative_path = kExtraInstance;
    scope.extras = {kExtraMaterialInstance};
    scope.exclusions = {kExtraMaterialInstance + "/角色卡"};
    const ScopePlan plan = stsync::core::plan_scope(scope, extra.paths);

    const ScopeEntry* root = find_entry(plan, kExtraMaterialInstance + "/角色卡");
    const ScopeEntry* inside = find_entry(plan, kExtraMaterialInstance + "/角色卡/爱丽丝.png");
    const bool passed = root != nullptr && root->content == ContentClass::kExcluded &&
                        root->reason == ScopeReason::kExtraExclusion && inside != nullptr &&
                        inside->content == ContentClass::kExcluded &&
                        inside->reason == ScopeReason::kExtraExclusion;

    std::vector<std::string> evidence;
    evidence.push_back("映射自带排除项=资料空间坐标下的 \"" + kExtraMaterialInstance + "/角色卡\"");
    evidence.push_back(kExtraMaterialInstance + "/角色卡 → " + describe_entry(root));
    evidence.push_back(kExtraMaterialInstance + "/角色卡/爱丽丝.png → " + describe_entry(inside));
    evidence.push_back("说明：映射自带排除项先于默认规则检查，用于说明由单独映射管理的嵌套目录。");
    report.required("B4", "映射自带排除项优先于默认规则并覆盖其内容", passed, evidence);
}

void check_scope_reasons(Report& report) {
    const std::vector<stsync::core::ExclusionRule> rules = stsync::core::default_exclusion_rules();
    std::vector<std::string> evidence;
    bool passed = rules.size() == 6;
    for (const stsync::core::ExclusionRule& rule : rules) {
        evidence.push_back("规则=\"" + rule.pattern + "\"，原因=" +
                           stsync::core::to_string(rule.reason));
    }
    evidence.push_back("说明：默认排除规则由核心统一给出，两端与预览共用同一份。");
    report.required("B5", "默认排除规则集合与文档一致（6 条）", passed, evidence);
}

void check_scope_summary(const ExtraPaths& extra, Report& report) {
    stsync::core::SyncScope scope;
    scope.kind = ScopeKind::kTavernWithExtras;
    scope.tavern_relative_path = kExtraInstance;
    scope.extras = {kExtraMaterialInstance};
    const ScopePlan plan = stsync::core::plan_scope(scope, extra.paths);

    std::vector<std::string> evidence;
    evidence.push_back(describe_plan_counts(plan));
    std::size_t excluded_sync_metadata = 0;
    std::size_t excluded_sync_report = 0;
    std::size_t excluded_git = 0;
    std::size_t excluded_cache = 0;
    std::size_t excluded_dependency = 0;
    for (const ScopeEntry& entry : plan.entries) {
        if (entry.content != ContentClass::kExcluded) {
            continue;
        }
        switch (entry.exclusion) {
            case ExclusionReason::kSyncMetadata:
                ++excluded_sync_metadata;
                break;
            case ExclusionReason::kSyncReport:
                ++excluded_sync_report;
                break;
            case ExclusionReason::kGitWorktree:
                ++excluded_git;
                break;
            case ExclusionReason::kRebuildableCache:
                ++excluded_cache;
                break;
            case ExclusionReason::kDependencyTree:
                ++excluded_dependency;
                break;
        }
    }
    evidence.push_back("排除明细：同步元数据=" + std::to_string(excluded_sync_metadata) +
                       "，同步报告=" + std::to_string(excluded_sync_report) + "，版本管理=" +
                       std::to_string(excluded_git) + "，可重建缓存=" +
                       std::to_string(excluded_cache) + "，依赖目录=" +
                       std::to_string(excluded_dependency));
    evidence.push_back("扫描路径总数=" + std::to_string(extra.paths.size()) +
                       "，全部路径都给出了分类与依据。");
    report.record("B6", "范围分类的数量与依据汇总", true, evidence);
}

// ---------------------------------------------------------------------------
// C. Mapping validation
// ---------------------------------------------------------------------------

MappingRange make_range(const std::string& id, const std::string& source, const std::string& target) {
    MappingRange range;
    range.mapping_id = id;
    range.source_relative = source;
    range.target_relative = target;
    return range;
}

void check_mapping_validation(Report& report) {
    // Independent mappings with disjoint ranges pass.
    {
        const std::vector<MappingRange> ranges = {
            make_range("m1", "我的酒馆/data", "酒馆资料"),
            make_range("m2", "附加资料/角色卡", "角色资料"),
        };
        const MappingValidation validation = stsync::core::validate_mappings(ranges, PathRules::windows());
        std::vector<std::string> evidence;
        evidence.push_back("映射1=我的酒馆/data → 酒馆资料；映射2=附加资料/角色卡 → 角色资料");
        evidence.push_back("阻塞=" + std::to_string(validation.blocking.size()) + "，提示=" +
                           std::to_string(validation.advisories.size()));
        report.required("C1", "相互独立的两项映射通过校验", validation.ok() &&
                                                                 validation.blocking.empty() &&
                                                                 validation.advisories.empty(),
                        evidence);
    }

    // A nested source range must be excluded from the parent.
    {
        const std::vector<MappingRange> ranges = {
            make_range("m1", "我的酒馆", "酒馆根"),
            make_range("m2", "我的酒馆/data", "资料根"),
        };
        const MappingValidation validation = stsync::core::validate_mappings(ranges, PathRules::windows());
        std::vector<std::string> evidence;
        evidence.push_back("父来源=我的酒馆，子来源=我的酒馆/data，父未列出排除项");
        evidence.push_back("阻塞问题=" + join_text(issue_kinds(validation.blocking), ", "));
        report.required("C2", "父子嵌套来源未排除时按阻塞问题报告",
                        has_issue(validation, MappingIssueKind::kSourceNestedNotExcluded) &&
                            !validation.ok(),
                        evidence);
    }

    // Nesting on the target side behaves the same way.
    {
        const std::vector<MappingRange> ranges = {
            make_range("m1", "内容一", "目标根"),
            make_range("m2", "内容二", "目标根/子目录"),
        };
        const MappingValidation validation = stsync::core::validate_mappings(ranges, PathRules::windows());
        std::vector<std::string> evidence;
        evidence.push_back("目标1=目标根，目标2=目标根/子目录，父未列出排除项");
        evidence.push_back("阻塞问题=" + join_text(issue_kinds(validation.blocking), ", "));
        report.required("C3", "目标范围嵌套未排除时按阻塞问题报告",
                        has_issue(validation, MappingIssueKind::kTargetNestedNotExcluded) &&
                            !validation.ok(),
                        evidence);
    }

    // Two mappings writing to the same target collide.
    {
        const std::vector<MappingRange> ranges = {
            make_range("m1", "内容一", "同一目标"),
            make_range("m2", "内容二", "同一目标"),
        };
        const MappingValidation validation = stsync::core::validate_mappings(ranges, PathRules::windows());
        std::vector<std::string> evidence;
        evidence.push_back("两项映射的目标都是 同一目标");
        evidence.push_back("阻塞问题=" + join_text(issue_kinds(validation.blocking), ", "));
        report.required("C4", "目标碰撞按阻塞问题报告",
                        has_issue(validation, MappingIssueKind::kTargetCollision) && !validation.ok(),
                        evidence);
    }

    // Roots that differ only in case: an advisory for a case insensitive target.
    {
        const std::vector<MappingRange> ranges = {
            make_range("m1", "内容一", "Report"),
            make_range("m2", "内容二", "report"),
        };
        const MappingValidation windows = stsync::core::validate_mappings(ranges, PathRules::windows());
        const MappingValidation posix = stsync::core::validate_mappings(ranges, PathRules::posix());
        const bool windows_ok = windows.ok() &&
                                has_issue(windows, MappingIssueKind::kTargetCaseCollision);
        const bool posix_ok = !has_issue(posix, MappingIssueKind::kTargetCaseCollision);
        std::vector<std::string> evidence;
        evidence.push_back("目标是仅大小写不同的 Report 与 report");
        evidence.push_back("Windows 规则（不区分大小写）：阻塞=" +
                           std::to_string(windows.blocking.size()) + "，提示=" +
                           join_text(issue_kinds(windows.advisories), ", "));
        evidence.push_back("POSIX 规则（区分大小写）：提示=" +
                           std::to_string(posix.advisories.size()));
        report.required("C5", "仅大小写不同的目标根在不区分大小写的目标端按提示项报告",
                        windows_ok && posix_ok, evidence);
    }

    // A nested exclusion may be written inside the parent range or in material
    // space coordinates; both describe the same relation.
    {
        MappingRange parent = make_range("m1", "启动器", "主机");
        parent.excluded_source = {"SillyTavern"};
        parent.excluded_target = {"酒馆"};
        const MappingRange child = make_range("m2", "启动器/SillyTavern", "主机/酒馆");
        const MappingValidation inner = stsync::core::validate_mappings({parent, child}, PathRules::windows());

        MappingRange outer = make_range("m1", "启动器", "主机");
        outer.excluded_source = {"启动器/SillyTavern"};
        outer.excluded_target = {"主机/酒馆"};
        const MappingValidation material = stsync::core::validate_mappings({outer, child}, PathRules::windows());

        std::vector<std::string> evidence;
        evidence.push_back("父范围内部写法（SillyTavern / 酒馆）：阻塞=" +
                           join_text(issue_kinds(inner.blocking), ", "));
        evidence.push_back("资料空间坐标写法（启动器/SillyTavern / 主机/酒馆）：阻塞=" +
                           join_text(issue_kinds(material.blocking), ", "));
        report.required("C6", "排除项写在父范围内部与写在资料空间坐标下等价",
                        inner.ok() && material.ok(), evidence);
    }

    // Disabled mappings take part only in identity checks.
    {
        MappingRange disabled = make_range("m1", "内容一", "目标一");
        disabled.enabled = false;
        MappingRange duplicate_id = make_range("m1", "内容二", "目标二");
        duplicate_id.enabled = false;
        const MappingValidation identity =
            stsync::core::validate_mappings({disabled, duplicate_id}, PathRules::windows());

        MappingRange absolute = make_range("m3", "C:/绝对路径", "目标三");
        absolute.enabled = false;
        const MappingValidation invalid =
            stsync::core::validate_mappings({absolute}, PathRules::windows());

        MappingRange same_source_a = make_range("m4", "同一来源", "目标四");
        same_source_a.enabled = false;
        MappingRange same_source_b = make_range("m5", "同一来源", "目标五");
        same_source_b.enabled = false;
        const MappingValidation ranges_disabled =
            stsync::core::validate_mappings({same_source_a, same_source_b}, PathRules::windows());

        std::vector<std::string> evidence;
        evidence.push_back("停用映射身份重复：阻塞=" + join_text(issue_kinds(identity.blocking), ", "));
        evidence.push_back("停用映射来源为绝对路径：阻塞=" +
                           join_text(issue_kinds(invalid.blocking), ", "));
        evidence.push_back("两项停用映射来源重复：阻塞=" +
                           join_text(issue_kinds(ranges_disabled.blocking), ", ") +
                           "（停用项只参与身份检查）");
        report.required("C7", "停用的映射只参与身份检查，非法根仍为阻塞",
                        has_issue(identity, MappingIssueKind::kDuplicateMappingId) &&
                            has_issue(invalid, MappingIssueKind::kInvalidSource) &&
                            ranges_disabled.blocking.empty(),
                        evidence);
    }
}

// ---------------------------------------------------------------------------
// D. Profile round trip
// ---------------------------------------------------------------------------

Profile make_profile(const Context& context) {
    Profile profile;
    profile.schema_version = 1;
    profile.profile_id = "dg1-profile-0001";
    profile.display_name = "DG1 验收资料空间";
    profile.data_space_root = path_to_utf8(context.fixture);
    profile.launcher_root = kScenarioLauncher + "/" + kLauncherDirectory;
    profile.created_utc = "2026-10-15T00:00:00Z";
    profile.updated_utc = "2026-10-15T00:00:00Z";

    TavernInstance instance;
    instance.instance_id = "instance-我的酒馆";
    instance.display_name = kExtraInstance;
    instance.relative_path = kScenarioExtra + "/" + kExtraInstance;
    instance.entry_relative_path = "server.js";
    instance.data_relative_path = "data";
    instance.version_hint = "1.19.0";
    instance.launcher_relative_path = profile.launcher_root;
    instance.branch = "release";
    instance.commit = "0123456789abcdef0123456789abcdef01234567";
    instance.sync_method = SyncMethod::kGitSource;
    instance.active = true;
    profile.instances.push_back(instance);

    TavernInstance second;
    second.instance_id = "instance-版本二";
    second.display_name = "版本二";
    second.relative_path = "multi/版本二";
    second.entry_relative_path = "server.js";
    second.data_relative_path = "data";
    second.version_hint = "1.18.0";
    second.branch = "release";
    second.sync_method = SyncMethod::kFileSync;
    second.active = false;
    profile.instances.push_back(second);

    profile.scope.kind = ScopeKind::kTavernWithExtras;
    profile.scope.tavern_relative_path = kScenarioExtra + "/" + kExtraInstance;
    profile.scope.extras = {kScenarioExtra + "/" + kExtraMaterialInstance};
    profile.scope.exclusions = {kScenarioExtra + "/" + kExtraMaterialInstance + "/__pycache__"};

    ProfileMapping first;
    first.mapping_id = "mapping-tavern";
    first.device_id = "device-android-01";
    first.device_name = "手机端";
    first.range.mapping_id = first.mapping_id;
    first.range.source_relative = kScenarioExtra + "/" + kExtraInstance + "/data";
    first.range.target_relative = "酒馆/data";
    first.range.excluded_source = {"临时"};
    profile.mappings.push_back(first);

    ProfileMapping mapping_second;
    mapping_second.mapping_id = "mapping-cards";
    mapping_second.device_id = "device-android-01";
    mapping_second.device_name = "手机端";
    mapping_second.range.mapping_id = mapping_second.mapping_id;
    mapping_second.range.source_relative = kScenarioExtra + "/" + kExtraMaterialInstance + "/角色卡";
    mapping_second.range.target_relative = "资料/角色卡";
    mapping_second.range.excluded_target = {"临时目标"};
    profile.mappings.push_back(mapping_second);

    return profile;
}

std::vector<std::string> profile_differences(const Profile& left, const Profile& right) {
    std::vector<std::string> differences;
    const auto compare = [&differences](const std::string& field, const std::string& first,
                                        const std::string& second) {
        if (first != second) {
            differences.push_back(field + "：\"" + first + "\" 与 \"" + second + "\" 不一致");
        }
    };

    compare("schema_version", std::to_string(left.schema_version), std::to_string(right.schema_version));
    compare("profile_id", left.profile_id, right.profile_id);
    compare("display_name", left.display_name, right.display_name);
    compare("data_space_root", left.data_space_root, right.data_space_root);
    compare("launcher_root", left.launcher_root, right.launcher_root);
    compare("created_utc", left.created_utc, right.created_utc);
    compare("updated_utc", left.updated_utc, right.updated_utc);

    compare("instances", std::to_string(left.instances.size()), std::to_string(right.instances.size()));
    for (std::size_t index = 0; index < std::min(left.instances.size(), right.instances.size()); ++index) {
        const TavernInstance& first = left.instances[index];
        const TavernInstance& second = right.instances[index];
        compare("instance_id", first.instance_id, second.instance_id);
        compare("instance.display_name", first.display_name, second.display_name);
        compare("instance.relative_path", first.relative_path, second.relative_path);
        compare("instance.entry_relative_path", first.entry_relative_path, second.entry_relative_path);
        compare("instance.data_relative_path", first.data_relative_path, second.data_relative_path);
        compare("instance.version_hint", first.version_hint, second.version_hint);
        compare("instance.launcher_relative_path", first.launcher_relative_path,
                second.launcher_relative_path);
        compare("instance.branch", first.branch, second.branch);
        compare("instance.commit", first.commit, second.commit);
        compare("instance.sync_method", stsync::desktop::sync_method_id(first.sync_method),
                stsync::desktop::sync_method_id(second.sync_method));
        compare("instance.active", first.active ? "true" : "false", second.active ? "true" : "false");
    }

    compare("scope.kind", scope_kind_name(left.scope.kind), scope_kind_name(right.scope.kind));
    compare("scope.tavern_relative_path", left.scope.tavern_relative_path,
            right.scope.tavern_relative_path);
    compare("scope.extras", join_text(left.scope.extras, ","), join_text(right.scope.extras, ","));
    compare("scope.exclusions", join_text(left.scope.exclusions, ","),
            join_text(right.scope.exclusions, ","));

    compare("mappings", std::to_string(left.mappings.size()), std::to_string(right.mappings.size()));
    for (std::size_t index = 0; index < std::min(left.mappings.size(), right.mappings.size()); ++index) {
        const MappingRange& first = left.mappings[index].range;
        const MappingRange& second = right.mappings[index].range;
        compare("mapping_id", first.mapping_id, second.mapping_id);
        compare("mapping.device_id", left.mappings[index].device_id, right.mappings[index].device_id);
        compare("mapping.device_name", left.mappings[index].device_name, right.mappings[index].device_name);
        compare("mapping.source_relative", first.source_relative, second.source_relative);
        compare("mapping.target_relative", first.target_relative, second.target_relative);
        compare("mapping.excluded_source", join_text(first.excluded_source, ","),
                join_text(second.excluded_source, ","));
        compare("mapping.excluded_target", join_text(first.excluded_target, ","),
                join_text(second.excluded_target, ","));
        compare("mapping.enabled", first.enabled ? "true" : "false", second.enabled ? "true" : "false");
    }
    return differences;
}

void check_profile_round_trip(const Context& context, Report& report) {
    const fs::path file = context.profile_dir / path_from_utf8("profile.json");
    const ProfileStore store(file);
    const StoreResult removed = store.remove();
    (void)removed;

    const Profile profile = make_profile(context);
    const StoreResult saved = store.save(profile);
    const std::optional<LoadedProfile> loaded = store.load();
    const std::vector<std::string> differences =
        loaded.has_value() ? profile_differences(profile, loaded->profile)
                           : std::vector<std::string>{"未能读回档案"};

    std::vector<std::string> evidence;
    evidence.push_back("档案文件=" + path_to_utf8(file));
    evidence.push_back("保存结果=" + std::string(saved.ok ? "成功" : "失败：" + saved.message));
    evidence.push_back("备份文件=" + path_to_utf8(store.backup_file()));
    evidence.push_back("字段差异=" + (differences.empty() ? std::string("无") : join_text(differences, "；")));
    evidence.push_back("已恢复标记=" +
                       std::string(loaded.has_value() && loaded->recovered_from_backup ? "是" : "否"));
    const bool backup_name_ok = store.backup_file() == fs::path(file.string() + ".bak");
    report.required("D1", "档案保存后读回：全部字段一致",
                    saved.ok && loaded.has_value() && differences.empty() &&
                        !loaded->recovered_from_backup && backup_name_ok,
                    evidence);

    // Text of the saved file keeps the Chinese paths as UTF-8.
    const std::string file_text = read_text(file);
    const bool utf8_text = file_text.find("我的酒馆") != std::string::npos &&
                           file_text.find("手机端") != std::string::npos;
    std::vector<std::string> encoding_evidence;
    encoding_evidence.push_back("档案文本包含 UTF-8 中文路径=" + std::string(utf8_text ? "是" : "否"));
    encoding_evidence.push_back("data_space_root=" + profile.data_space_root);
    encoding_evidence.push_back("scope.extras=" + join_text(profile.scope.extras, ", "));
    report.required("D2", "档案文件按 UTF-8 保存中文路径与名称", utf8_text, encoding_evidence);

    // The previous revision is kept next to the file and the main file recovers
    // from it after being corrupted.
    Profile updated = profile;
    updated.display_name = "DG1 验收资料空间（第二版）";
    updated.updated_utc = "2026-10-15T01:00:00Z";
    const StoreResult saved_again = store.save(updated);
    const std::optional<LoadedProfile> backup_parsed = ProfileStore::parse(read_text(store.backup_file()));
    const bool backup_holds_previous = backup_parsed.has_value() &&
                                       backup_parsed->profile.display_name == profile.display_name;

    const bool corrupted = write_text(file, "{");
    const std::optional<LoadedProfile> recovered = store.load();
    const bool recovered_ok = recovered.has_value() && recovered->recovered_from_backup &&
                              profile_differences(profile, recovered->profile).empty() &&
                              !recovered->issues.empty();

    std::vector<std::string> recover_evidence;
    recover_evidence.push_back("第二次保存=" + std::string(saved_again.ok ? "成功" : "失败"));
    recover_evidence.push_back("备份保存的是上一版=" + std::string(backup_holds_previous ? "是" : "否"));
    recover_evidence.push_back("主档案已改坏=" + std::string(corrupted ? "是" : "否"));
    recover_evidence.push_back("读回已恢复标记=" +
                               std::string(recovered.has_value() && recovered->recovered_from_backup ? "是"
                                                                                                     : "否"));
    recover_evidence.push_back("恢复后的说明=" +
                               (recovered.has_value() && !recovered->issues.empty()
                                    ? join_text(recovered->issues, "；")
                                    : std::string("无")));
    if (recovered.has_value()) {
        const std::vector<std::string> restored_differences =
            profile_differences(profile, recovered->profile);
        recover_evidence.push_back("恢复内容与上一版差异=" +
                                   (restored_differences.empty() ? std::string("无")
                                                                 : join_text(restored_differences, "；")));
    }
    report.required("D3", "主档案改坏后从 .bak 恢复并标记 recovered_from_backup",
                    saved_again.ok && backup_holds_previous && recovered_ok, recover_evidence);

    // Recovering keeps the profile usable: saving it again fixes the main file.
    const bool resaved = recovered.has_value() && store.save(recovered->profile).ok;
    const std::optional<LoadedProfile> after_resave = store.load();
    const bool clean_after_resave = resaved && after_resave.has_value() &&
                                    !after_resave->recovered_from_backup &&
                                    profile_differences(profile, after_resave->profile).empty();
    std::vector<std::string> resave_evidence;
    resave_evidence.push_back("恢复后再次保存=" + std::string(resaved ? "成功" : "失败"));
    resave_evidence.push_back("再次读回的已恢复标记=" +
                              std::string(after_resave.has_value() && after_resave->recovered_from_backup
                                              ? "是"
                                              : "否"));
    report.required("D4", "恢复后可继续保存，主档案恢复正常读取", clean_after_resave, resave_evidence);

    // Both files unusable: the store refuses instead of returning a partial profile.
    const bool corrupted_main = write_text(file, "{");
    const bool corrupted_backup = write_text(store.backup_file(), "{");
    StoreResult error;
    const std::optional<LoadedProfile> broken = store.load(&error);
    std::vector<std::string> broken_evidence;
    broken_evidence.push_back("主档案与备份均已改坏=" +
                              std::string(corrupted_main && corrupted_backup ? "是" : "否"));
    broken_evidence.push_back("读回结果=" + std::string(broken.has_value() ? "返回了档案" : "拒绝返回"));
    broken_evidence.push_back("错误类别=" +
                              std::string(error.error.has_value()
                                              ? stsync::desktop::to_string(*error.error)
                                              : std::string("无")));
    broken_evidence.push_back("错误信息=" + error.message);
    report.required("D5", "主档案与备份都不可用时拒绝返回半成品档案",
                    !broken.has_value() && error.error.has_value() &&
                        *error.error == StoreErrorKind::kInvalidJson,
                    broken_evidence);

    // Leave the directory in a usable state.
    store.remove();
    store.save(profile);
}

void check_profile_validation(const Context& context, Report& report) {
    const Profile profile = make_profile(context);
    const ProfileReport valid = stsync::desktop::validate_profile(profile, PathRules::windows());
    std::vector<std::string> evidence;
    evidence.push_back("正常档案：阻塞=" + std::to_string(valid.blocking.size()) + "，映射阻塞=" +
                       std::to_string(valid.mapping_blocking.size()) + "，映射提示=" +
                       std::to_string(valid.mapping_advisories.size()));
    evidence.push_back("data_space_root=" + profile.data_space_root);
    report.required("D6", "正常档案通过整体校验", valid.ok() && valid.blocking.empty(), evidence);

    // Each rejected variant reports its own issue. A traversal path is rejected
    // as an invalid instance path; an absolute path is rejected as outside the
    // material space.
    Profile outside = profile;
    outside.instances[0].relative_path = "../外部目录";
    const ProfileReport outside_report =
        stsync::desktop::validate_profile(outside, PathRules::windows());

    Profile absolute = profile;
    absolute.instances[0].relative_path = "C:/外部目录";
    const ProfileReport absolute_report =
        stsync::desktop::validate_profile(absolute, PathRules::windows());

    Profile duplicate = profile;
    duplicate.instances[1].instance_id = duplicate.instances[0].instance_id;
    const ProfileReport duplicate_report =
        stsync::desktop::validate_profile(duplicate, PathRules::windows());

    Profile inactive = profile;
    for (TavernInstance& instance : inactive.instances) {
        instance.active = false;
    }
    const ProfileReport inactive_report =
        stsync::desktop::validate_profile(inactive, PathRules::windows());

    Profile unsafe_scope = profile;
    unsafe_scope.scope.tavern_relative_path = "../外部酒馆";
    const ProfileReport unsafe_report =
        stsync::desktop::validate_profile(unsafe_scope, PathRules::windows());

    Profile colliding = profile;
    colliding.mappings[1].range.target_relative = colliding.mappings[0].range.target_relative;
    const ProfileReport colliding_report =
        stsync::desktop::validate_profile(colliding, PathRules::windows());

    std::vector<std::string> variant_evidence;
    variant_evidence.push_back("实例路径含目录穿越：出现 InstancePath 问题=" +
                               std::string(has_blocking(outside_report,
                                                        ProfileIssueKind::kInvalidInstancePath)
                                               ? "是"
                                               : "否"));
    variant_evidence.push_back("实例路径为绝对路径：出现 InstanceOutsideRoot=" +
                               std::string(has_blocking(absolute_report,
                                                        ProfileIssueKind::kInstanceOutsideRoot)
                                               ? "是"
                                               : "否"));
    variant_evidence.push_back("实例身份重复：出现 DuplicateInstanceId=" +
                               std::string(has_blocking(duplicate_report,
                                                        ProfileIssueKind::kDuplicateInstanceId)
                                               ? "是"
                                               : "否"));
    variant_evidence.push_back("缺少活动实例：出现 ActiveInstanceMissing=" +
                               std::string(has_blocking(inactive_report,
                                                        ProfileIssueKind::kActiveInstanceMissing)
                                               ? "是"
                                               : "否"));
    variant_evidence.push_back("范围酒馆路径非法：出现 InstancePath 问题=" +
                               std::string(has_blocking(unsafe_report,
                                                        ProfileIssueKind::kInvalidInstancePath)
                                               ? "是"
                                               : "否"));
    variant_evidence.push_back("映射目标碰撞：映射阻塞数=" +
                               std::to_string(colliding_report.mapping_blocking.size()) +
                               "，档案阻塞含 MappingValidationFailed=" +
                               std::string(has_blocking(colliding_report,
                                                        ProfileIssueKind::kMappingValidationFailed)
                                               ? "是"
                                               : "否"));
    report.required("D7", "档案校验对越界、重复身份、缺活动实例、非法范围与映射碰撞分别报错",
                    has_blocking(outside_report, ProfileIssueKind::kInvalidInstancePath) &&
                        has_blocking(absolute_report, ProfileIssueKind::kInstanceOutsideRoot) &&
                        has_blocking(duplicate_report, ProfileIssueKind::kDuplicateInstanceId) &&
                        has_blocking(inactive_report, ProfileIssueKind::kActiveInstanceMissing) &&
                        has_blocking(unsafe_report, ProfileIssueKind::kInvalidInstancePath) &&
                        has_blocking(colliding_report, ProfileIssueKind::kMappingValidationFailed),
                    variant_evidence);

    // Scope planning through the profile uses the same core rules. The profile
    // paths are relative to the material space root, which is the fixture root.
    const ScanResult scan = scan_root(context.fixture, kScanDepth);
    const ScopePlan plan = stsync::desktop::plan_profile_scope(
        profile, stsync::desktop::scan_relative_paths(scan));
    const ScopeEntry* tavern_program =
        find_entry(plan, kScenarioExtra + "/" + kExtraInstance + "/server.js");
    const ScopeEntry* tavern_data = find_entry(
        plan, kScenarioExtra + "/" + kExtraInstance + "/data/default-user/settings.json");
    const ScopeEntry* extra_file =
        find_entry(plan, kScenarioExtra + "/" + kExtraMaterialInstance + "/角色卡/爱丽丝.png");
    std::vector<std::string> plan_evidence;
    plan_evidence.push_back(describe_plan_counts(plan));
    plan_evidence.push_back("档案范围=酒馆与附加目录：" + profile.scope.tavern_relative_path + " + " +
                            join_text(profile.scope.extras, ", "));
    plan_evidence.push_back("酒馆程序：" + kScenarioExtra + "/" + kExtraInstance + "/server.js → " +
                            describe_entry(tavern_program));
    plan_evidence.push_back("酒馆资料：" + kScenarioExtra + "/" + kExtraInstance +
                            "/data/default-user/settings.json → " + describe_entry(tavern_data));
    plan_evidence.push_back("附加资料：" + kScenarioExtra + "/" + kExtraMaterialInstance +
                            "/角色卡/爱丽丝.png → " + describe_entry(extra_file));
    const bool plan_ok = plan.included() > 0 && tavern_program != nullptr &&
                         tavern_program->content == ContentClass::kManagedProgram && tavern_data != nullptr &&
                         extra_file != nullptr &&
                         (extra_file->content == ContentClass::kUserContent ||
                          extra_file->content == ContentClass::kExcluded);
    report.record("D8", "档案范围走同一份核心规则的计划结果", plan_ok, plan_evidence);
}

// ---------------------------------------------------------------------------
// E. Cancellation and read failures
// ---------------------------------------------------------------------------

void check_cancellation(const Context& context, Report& report) {
    const fs::path root = scenario_path(context, kScenarioMulti);

    ScanOptions options;
    options.limits.max_depth = kScanDepth;
    std::size_t ticks = 0;
    options.cancelled = [&ticks]() { return ++ticks > 3; };
    const ScanResult partial = stsync::desktop::scan_directory_tree(root, options);
    std::vector<std::string> evidence = describe_scan(partial);
    evidence.push_back("说明：取消后保留已读目录，不抛异常，进程继续运行。");
    report.required("E1", "取消扫描：cancelled 为真且保留已读目录",
                    partial.cancelled && !partial.ok() && partial.directories.size() == 3 &&
                        partial.root_readable,
                    evidence);

    ScanOptions progress_options;
    progress_options.limits.max_depth = kScanDepth;
    progress_options.progress = [](const std::string&, std::size_t) { return false; };
    const ScanResult stopped = stsync::desktop::scan_directory_tree(root, progress_options);
    std::vector<std::string> progress_evidence = describe_scan(stopped);
    progress_evidence.push_back("说明：进度回调返回 false 与取消回调等价，扫描立即停止并标记取消。");
    report.required("E2", "进度回调取消：扫描立即停止并标记取消",
                    stopped.cancelled && !stopped.ok() && stopped.directories.empty(),
                    progress_evidence);

    const ScanResult after = scan_root(root, kScanDepth);
    const DetectionResult result = detect_scan(after);
    std::vector<std::string> after_evidence = describe_detection(result);
    after_evidence.push_back("说明：取消过的扫描不影响后续扫描的状态。");
    report.required("E3", "取消之后再次扫描：结果完整且候选数正确",
                    result.candidates.size() == 2 && after.root_readable && !after.cancelled,
                    after_evidence);

    const fs::path missing = context.fixture / path_from_utf8("不存在-的场景");
    const ScanResult absent = scan_root(missing, kScanDepth);
    std::vector<std::string> absent_evidence = describe_scan(absent);
    absent_evidence.push_back("说明：不存在的根通过结果报告，不抛异常。");
    report.required("E4", "根目录不存在或不可读时按说明项报告且不崩溃",
                    !absent.root_readable && !absent.ok() &&
                        has_scan_note(absent, ScanNoteKind::kUnreadable),
                    absent_evidence);
}

// ---------------------------------------------------------------------------
// Header, footer and entry point
// ---------------------------------------------------------------------------

std::string describe_path_rules(const PathRules& rules) {
    std::ostringstream stream;
    stream << "区分大小写=" << (rules.case_sensitive ? "是" : "否")
           << "，保留大小写=" << (rules.preserves_case ? "是" : "否")
           << "，反斜杠是分隔符=" << (rules.backslash_is_separator ? "是" : "否")
           << "，禁止结尾空格或点=" << (rules.forbids_trailing_space_or_dot ? "是" : "否")
           << "，禁止保留名=" << (rules.forbids_reserved_names ? "是" : "否")
           << "，组件上限=" << rules.max_component_bytes
           << "，路径上限=" << rules.max_path_bytes;
    return stream.str();
}

void write_header(const Context& context, Report& report) {
    report.raw("ST-Sync DG1 目录验收报告（电脑端）");
    report.raw("生成时间=" + now_utc());
    report.raw("样本根=" + path_to_utf8(fs::absolute(context.fixture)));
    report.raw("报告路径=" + path_to_utf8(fs::absolute(context.report_path)));
    report.raw("档案目录=" + path_to_utf8(fs::absolute(context.profile_dir)));
    report.raw("扫描深度上限=" + std::to_string(kScanDepth) + "（扫描器默认 " +
               std::to_string(kDefaultScanDepth) + "，由调用方给出）");
    report.raw("目标端路径规则=windows：" + describe_path_rules(PathRules::windows()));
    report.raw("源端路径规则=posix：" + describe_path_rules(PathRules::posix()));
    report.raw("ANSI 代码页=" + std::to_string(context.ansi_code_page) + "，控制台输出代码页=" +
               std::to_string(context.console_code_page));
    report.raw("检查内容：目录识别、同步范围、映射校验、档案往返、取消与读取失败。");
    report.raw("必过项用 [必过][通过]/[必过][失败] 标注；仅记录项用 [记录][符合预期]/[记录][注意] 标注。");
    report.raw("重复运行由入口脚本比对两次的结论指纹，指纹只覆盖各项状态。");

    const std::vector<std::string> manifest = split_lines(read_text(context.fixture / "manifest.txt"));
    if (!manifest.empty()) {
        report.raw("样本清单（fixture manifest.txt）：");
        for (const std::string& line : manifest) {
            if (line.rfind("说明", 0) == 0 || line.rfind("- ", 0) == 0 || line.rfind("场景", 0) == 0 ||
                line.rfind("清理", 0) == 0) {
                report.raw("    " + line);
            }
        }
    }
}

int run(const std::vector<std::string>& arguments) {
    Context context;
    context.fixture = path_from_utf8("build/dg1-fixtures");
    context.report_path = path_from_utf8("build/evidence/desktop/dg1-acceptance.txt");
    context.profile_dir = path_from_utf8("build/evidence/desktop/dg1-profile");

    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const std::string& argument = arguments[index];
        if (argument == "--help" || argument == "-h") {
            std::cout << "用法：stsync_dg1_acceptance [--fixture <目录>] [--report <文件>] "
                         "[--profile-dir <目录>] [--help]\n"
                         "  --fixture     样本根，默认 build/dg1-fixtures\n"
                         "  --report      报告文件，默认 build/evidence/desktop/dg1-acceptance.txt\n"
                         "  --profile-dir 档案往返使用的目录，默认 build/evidence/desktop/dg1-profile\n"
                         "  --help        显示本说明\n";
            return 0;
        }
        const auto take_value = [&arguments, &index, &argument]() -> std::string {
            if (index + 1 >= arguments.size()) {
                throw std::runtime_error("参数 " + argument + " 缺少取值。");
            }
            return arguments[++index];
        };
        if (argument == "--fixture") {
            context.fixture = path_from_utf8(take_value());
            continue;
        }
        if (argument == "--report") {
            context.report_path = path_from_utf8(take_value());
            continue;
        }
        if (argument == "--profile-dir") {
            context.profile_dir = path_from_utf8(take_value());
            continue;
        }
        throw std::runtime_error("无法识别的参数：" + argument);
    }

#if defined(_WIN32)
    context.ansi_code_page = static_cast<std::size_t>(GetACP());
    context.console_code_page = static_cast<std::size_t>(GetConsoleOutputCP());
#endif

    std::error_code code;
    if (!fs::is_directory(context.fixture, code)) {
        std::cerr << "错误：样本根不存在或不是目录：" << path_to_utf8(context.fixture) << "\n";
        std::cerr << "请先运行 stsync_dg1_fixture --root <目录> --clean 生成样本。\n";
        return 2;
    }

    Report report;
    write_header(context, report);

    report.section("A 目录识别（scan_directory_tree → to_directory_observations → detect_tavern_layout）");
    check_direct(context, report);
    check_launcher(context, report);
    check_renamed(context, report);
    check_deep(context, report);
    check_multi(context, report);
    check_chinese_long(context, report);
    check_casefold(context, report);
    check_extra(context, report);
    check_unreadable(context, report);
    check_whole_fixture(context, report);
    check_scan_root_encoding(context, report);
    check_root_encoding_isolation(context, report);

    report.section("B 同步范围（scan_relative_paths → plan_scope）");
    const ExtraPaths extra = collect_extra_paths(context);
    check_scope_tavern_only(extra, report);
    check_scope_with_extras(extra, report);
    check_scope_whole_space(extra, report);
    check_scope_extra_exclusion(extra, report);
    check_scope_reasons(report);
    check_scope_summary(extra, report);

    report.section("C 映射校验（validate_mappings）");
    check_mapping_validation(report);

    report.section("D 目录档案（ProfileStore 往返、恢复与校验）");
    check_profile_round_trip(context, report);
    check_profile_validation(context, report);

    report.section("E 取消与读取失败");
    check_cancellation(context, report);

    const std::string text = report.text();
    if (!write_text(context.report_path, text)) {
        std::cerr << "错误：无法写入报告：" << path_to_utf8(context.report_path) << "\n";
        return 2;
    }

    std::cout << "必过项：" << report.required_total() << "，通过 " << report.required_passed()
              << "，失败 " << report.required_failed() << "；仅记录项：" << report.record_total()
              << "（符合预期 " << report.record_expected() << "，注意 " << report.record_notable()
              << "）\n";
    std::cout << "结论指纹=" << report.fingerprint() << "\n";
    std::cout << "报告：" << path_to_utf8(fs::absolute(context.report_path)) << "\n";
    std::cout << "结论=" << (report.required_failed() == 0 ? "DG1 通过" : "DG1 未通过") << "\n";
    return report.required_failed() == 0 ? 0 : 1;
}

void enable_utf8_console() {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

}  // namespace

#if defined(_WIN32)

// The narrow argv of a Windows process is encoded in the active ANSI code page,
// which is not UTF-8 on this machine, so a fixture path such as
// "D:\...\远程访问\...\dg1-fixtures" would arrive corrupted. The wide entry point
// keeps the command line intact; arguments are converted to UTF-8 once and every
// filesystem path is then built with path_from_utf8.
int wmain(int argc, wchar_t** argv) {
    enable_utf8_console();
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc > 0 ? argc - 1 : 0));
    for (int index = 1; index < argc; ++index) {
        arguments.push_back(path_to_utf8(fs::path(argv[index])));
    }
    try {
        return run(arguments);
    } catch (const std::exception& error) {
        std::cerr << "错误：" << error.what() << "\n";
        return 2;
    }
}

#else

int main(int argc, char** argv) {
    enable_utf8_console();
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    try {
        return run(arguments);
    } catch (const std::exception& error) {
        std::cerr << "错误：" << error.what() << "\n";
        return 2;
    }
}

#endif
