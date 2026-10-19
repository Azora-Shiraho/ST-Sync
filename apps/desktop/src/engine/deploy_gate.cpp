#include "engine/deploy_gate.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#include "engine/manifest.hpp"
#include "engine/toolchain.hpp"
#include "stsync/core/tavern_layout.hpp"

namespace stsync::desktop {
namespace {

namespace fs = std::filesystem;

constexpr const char* kMetadataDirectory = ".stsync";

std::string utc_now() {
    const std::time_t seconds = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&seconds, &parts);
#endif
    char buffer[32] = {};
    std::snprintf(buffer, sizeof(buffer), "%04d-%02d-%02dT%02d:%02d:%02dZ", parts.tm_year + 1900,
                  parts.tm_mon + 1, parts.tm_mday, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return buffer;
}

// Days since 1970-01-01 of one civil date, after Howard Hinnant's algorithm. The
// gate compares canonical UTC stamps without pulling in Qt or a time zone
// database, which keeps the decision reproducible on every host.
std::int64_t days_from_civil(std::int64_t year, std::int64_t month, std::int64_t day) {
    year -= month <= 2 ? 1 : 0;
    const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
    const std::int64_t year_of_era = year - era * 400;
    const std::int64_t day_of_year =
        (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const std::int64_t day_of_era =
        year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return era * 146097 + day_of_era - 719468;
}

// Reads the canonical "YYYY-MM-DDTHH:MM:SSZ" form the run store and the
// transaction journal use. Anything else is rejected instead of guessed, because
// a guessed timestamp could make an old save confirmation look current.
bool parse_utc_seconds(const std::string& text, std::int64_t* seconds) {
    if (text.size() != 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':' || text[19] != 'Z') {
        return false;
    }
    const auto read_number = [&text](std::size_t offset, std::size_t length, int* value) {
        int number = 0;
        for (std::size_t index = 0; index < length; ++index) {
            const char character = text[offset + index];
            if (character < '0' || character > '9') {
                return false;
            }
            number = number * 10 + (character - '0');
        }
        *value = number;
        return true;
    };
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (!read_number(0, 4, &year) || !read_number(5, 2, &month) || !read_number(8, 2, &day) ||
        !read_number(11, 2, &hour) || !read_number(14, 2, &minute) ||
        !read_number(17, 2, &second)) {
        return false;
    }
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 ||
        second > 60) {
        return false;
    }
    const std::int64_t days = days_from_civil(year, month, day);
    *seconds = days * 86400 + hour * 3600 + minute * 60 + second;
    return true;
}

std::string join_utf8(const std::string& root, const std::string& relative) {
    if (relative.empty()) {
        return root;
    }
    if (root.empty()) {
        return relative;
    }
    const char last = root.back();
    if (last == '/' || last == '\\') {
        return root + relative;
    }
    return root + "/" + relative;
}

bool valid_sha256_hex(const std::string& digest) {
    if (digest.size() != 64) {
        return false;
    }
    return std::all_of(digest.begin(), digest.end(), [](char character) {
        return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f') ||
               (character >= 'A' && character <= 'F');
    });
}

std::string component_suffix(const std::string& component) {
    return component.empty() ? std::string() : "（" + component + "）";
}

std::string blocking_issue_text(const core::PathIssueRecord& record) {
    switch (record.issue) {
        case core::PathIssue::kEmpty:
            return "路径为空";
        case core::PathIssue::kAbsolute:
            return "路径是绝对路径，不能写入目录映射内";
        case core::PathIssue::kDriveLetter:
            return "路径包含盘符，不能写入目录映射内";
        case core::PathIssue::kDevicePathPrefix:
            return "路径包含设备路径前缀，不能写入目录映射内";
        case core::PathIssue::kTraversal:
            return "路径包含越界片段 .." + component_suffix(record.component);
        case core::PathIssue::kCurrentDirectory:
            return "路径包含当前目录片段 ." + component_suffix(record.component);
        case core::PathIssue::kEmptyComponent:
            return "路径包含空片段" + component_suffix(record.component);
        case core::PathIssue::kControlCharacter:
            return "路径包含控制字符" + component_suffix(record.component);
        case core::PathIssue::kInvalidCharacter:
            return "路径包含目标系统不允许的字符" + component_suffix(record.component);
        case core::PathIssue::kTrailingSpaceOrDot:
            return "路径片段以空格或点结尾" + component_suffix(record.component);
        case core::PathIssue::kReservedName:
            return "路径片段是目标系统保留名称" + component_suffix(record.component);
        case core::PathIssue::kComponentTooLong:
            return "路径片段过长" + component_suffix(record.component);
        case core::PathIssue::kPathTooLong:
            return "路径过长" + component_suffix(record.component);
        case core::PathIssue::kInvalidUtf8:
            return "路径不是有效 UTF-8";
        default:
            return std::string("路径不兼容：") + core::to_string(record.issue) +
                   component_suffix(record.component);
    }
}

std::string advisory_issue_text(const core::PathIssueRecord& record) {
    switch (record.issue) {
        case core::PathIssue::kBackslashLiteral:
            return "路径包含反斜杠字面字符，目标端会按文件名处理" +
                   component_suffix(record.component);
        case core::PathIssue::kCombiningSequence:
            return "路径包含组合字符序列，目标端显示可能不同" + component_suffix(record.component);
        case core::PathIssue::kNonAsciiCaseAmbiguity:
            return "路径包含非 ASCII 大小写歧义" + component_suffix(record.component);
        case core::PathIssue::kCaseCollision:
            return "路径与其他条目存在大小写冲突" + component_suffix(record.component);
        default:
            return std::string("目标路径提示：") + core::to_string(record.issue) +
                   component_suffix(record.component);
    }
}

std::string phase_label(DeployInstancePhase phase) {
    return to_string(phase);
}

}  // namespace

const char* to_string(DeployGateCheckKind kind) {
    switch (kind) {
        case DeployGateCheckKind::kAssociation:
            return "association";
        case DeployGateCheckKind::kRelativePath:
            return "relative_path";
        case DeployGateCheckKind::kExclusion:
            return "exclusion";
        case DeployGateCheckKind::kTargetCompatibility:
            return "target_compatibility";
        case DeployGateCheckKind::kTargetSpace:
            return "target_space";
        case DeployGateCheckKind::kStagedContent:
            return "staged_content";
        case DeployGateCheckKind::kSaveConfirmation:
            return "save_confirmation";
        case DeployGateCheckKind::kMaintenancePause:
            return "maintenance_pause";
        case DeployGateCheckKind::kRunIntentBaseline:
            return "run_intent_baseline";
    }
    return "unknown";
}

const char* to_string(DeployGateCheckStatus status) {
    switch (status) {
        case DeployGateCheckStatus::kPassed:
            return "passed";
        case DeployGateCheckStatus::kBlocked:
            return "blocked";
        case DeployGateCheckStatus::kNotReached:
            return "not_reached";
    }
    return "unknown";
}

const char* to_string(DeployGateDecision decision) {
    switch (decision) {
        case DeployGateDecision::kDeploy:
            return "deploy";
        case DeployGateDecision::kBlocked:
            return "blocked";
    }
    return "unknown";
}

const char* to_string(DeployInstancePhase phase) {
    switch (phase) {
        case DeployInstancePhase::kUnconfigured:
            return "未配置";
        case DeployInstancePhase::kPreparing:
            return "准备中";
        case DeployInstancePhase::kStopped:
            return "已停止";
        case DeployInstancePhase::kStarting:
            return "启动中";
        case DeployInstancePhase::kRunning:
            return "运行中";
        case DeployInstancePhase::kMaintenancePaused:
            return "维护暂停";
        case DeployInstancePhase::kStopping:
            return "停止中";
        case DeployInstancePhase::kFaulted:
            return "故障";
        case DeployInstancePhase::kHostUnavailable:
            return "宿主不可用";
    }
    return "未知";
}

TargetSpaceFacts observe_target_space(const std::string& absolute_root) {
    TargetSpaceFacts facts;
    facts.root = absolute_root;
    if (absolute_root.empty()) {
        facts.detail = "未设置目标资料空间根";
        return facts;
    }
    std::error_code code;
    const fs::path root = path_from_utf8(absolute_root);
    if (!fs::exists(root, code) || code) {
        facts.detail = "目标资料空间根不存在";
        return facts;
    }
    facts.exists = true;
    if (!fs::is_directory(root, code) || code) {
        facts.detail = "目标资料空间根不是目录";
        return facts;
    }
    facts.directory = true;

    // The probe lives in the sync metadata directory, so a writable check never
    // creates a file among user material. It is removed again immediately.
    const fs::path probe_directory = root / kMetadataDirectory;
    fs::create_directories(probe_directory, code);
    if (code) {
        facts.detail = "无法创建同步元数据目录";
        return facts;
    }
    char name[64] = {};
    std::snprintf(name, sizeof(name), "deploy-probe-%lld.tmp",
                  static_cast<long long>(
                      std::chrono::steady_clock::now().time_since_epoch().count()));
    const fs::path probe = probe_directory / name;
    {
        std::ofstream stream(probe, std::ios::binary | std::ios::trunc);
        if (!stream) {
            facts.detail = "目标资料空间不可写";
            return facts;
        }
        stream << "probe";
        stream.flush();
        const bool written = static_cast<bool>(stream);
        stream.close();
        if (!written) {
            fs::remove(probe, code);
            facts.detail = "目标资料空间不可写";
            return facts;
        }
    }
    fs::remove(probe, code);
    facts.writable = true;
    return facts;
}

const DeployGateCheck* DeployGateResult::find(DeployGateCheckKind kind) const {
    for (const DeployGateCheck& check : checks) {
        if (check.kind == kind) {
            return &check;
        }
    }
    return nullptr;
}

bool check_run_intent_unchanged(const RunIntentStamp& stamp, const InstanceSnapshot& current,
                                std::string* detail) {
    const auto fail = [detail](std::string text) {
        if (detail != nullptr) {
            *detail = std::move(text);
        }
        return false;
    };
    if (current.generation != stamp.generation) {
        return fail("启动代次从 " + std::to_string(stamp.generation) + " 变为 " +
                    std::to_string(current.generation) + "，旧部署已经失效，需要重新核对");
    }
    if (current.intent_version != stamp.intent_version) {
        return fail("运行意图版本从 " + std::to_string(stamp.intent_version) + " 变为 " +
                    std::to_string(current.intent_version) +
                    "，用户启停意图已改变，需要重新核对");
    }
    if (current.intent != stamp.intent) {
        return fail("用户运行意图已改变，需要重新核对实例状态后再部署");
    }
    if (current.phase != stamp.phase) {
        return fail("实例状态从 " + phase_label(stamp.phase) + " 变为 " +
                    phase_label(current.phase) + "，需要重新核对后再部署");
    }
    if (detail != nullptr) {
        detail->clear();
    }
    return true;
}

DeployGateResult evaluate_deploy_gate(const DeployGateInput& input) {
    DeployGateResult result;
    const auto record = [&result](DeployGateCheckKind kind, DeployGateCheckStatus status,
                                  std::string detail, std::string next_step) {
        result.checks.push_back(
            DeployGateCheck{kind, status, std::move(detail), std::move(next_step)});
    };
    const auto not_reached = [&result](DeployGateCheckKind kind) {
        result.checks.push_back(DeployGateCheck{
            kind, DeployGateCheckStatus::kNotReached, "前置条件未满足，尚未检查",
            "先处理上一项阻塞原因后重新运行部署闸门"});
    };

    bool blocked = false;
    std::string normalized_root;
    std::string normalized_path;
    std::string combined_path;
    std::vector<core::PathIssueRecord> advisories;

    // 1. Association: the device and mapping must still be the ones the receive
    // task was verified for.
    {
        std::string detail;
        std::string next;
        if (!input.association.valid) {
            detail = "资料关联验证未通过";
            if (!input.association.detail.empty()) {
                detail += "：" + input.association.detail;
            }
            next = "先完成资料关联验证（设备授权、目录映射与目标范围）后重试";
        } else if (!input.association.device_authorized) {
            detail = "来源设备未授权，不能从该设备部署内容";
            next = "在设备与授权页面恢复该设备的授权后重试";
        } else if (!input.association.mapping_enabled) {
            detail = "该目录映射未启用，不能部署内容";
            next = "启用该目录映射后重试";
        } else if (!input.association.mapping_id.empty() &&
                   input.association.mapping_id != input.task.mapping_id) {
            detail = "关联验证结果属于其他目录映射（" + input.association.mapping_id + "）";
            next = "重新核对任务与目录映射身份后重试";
        } else if (input.task.mapping_id.empty() || input.task.device_pair.empty()) {
            detail = "部署任务缺少设备或目录映射身份";
            next = "重新生成接收任务并完成校验后重试";
        }
        if (detail.empty()) {
            record(DeployGateCheckKind::kAssociation, DeployGateCheckStatus::kPassed,
                   "资料关联有效：设备 " + input.task.device_pair + "，映射 " +
                       input.task.mapping_id,
                   {});
        } else {
            record(DeployGateCheckKind::kAssociation, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 2. Relative path: the mapping root and the path are normalised and checked
    // against the target rules, so a traversal or a reserved name never reaches a
    // file system call.
    if (blocked) {
        not_reached(DeployGateCheckKind::kRelativePath);
    } else {
        std::string detail;
        std::string next;
        core::PathValidation root_validation;
        if (!input.task.mapping_relative_root.empty()) {
            root_validation =
                core::normalize_relative_path(input.task.mapping_relative_root, input.target_rules);
            advisories.insert(advisories.end(), root_validation.advisories.begin(),
                              root_validation.advisories.end());
            if (!root_validation.ok()) {
                detail = "目录映射目标根不兼容：" + blocking_issue_text(root_validation.blocking.front());
                next = "修正目录映射的目标根后重试";
            }
        }
        if (detail.empty() && input.task.relative_path.empty()) {
            detail = "部署任务缺少映射内的相对路径";
            next = "重新生成接收任务后重试";
        }
        core::PathValidation path_validation;
        if (detail.empty()) {
            path_validation = core::normalize_relative_path(input.task.relative_path, input.target_rules);
            advisories.insert(advisories.end(), path_validation.advisories.begin(),
                              path_validation.advisories.end());
            if (!path_validation.ok()) {
                detail = "相对路径不兼容：" + blocking_issue_text(path_validation.blocking.front());
                next = "重新生成接收任务，使用目录映射内的合法相对路径";
            }
        }
        if (detail.empty()) {
            normalized_root = root_validation.path.value;
            normalized_path = path_validation.path.value;
            combined_path = normalized_root.empty() ? normalized_path
                                                    : normalized_root + "/" + normalized_path;
            if (combined_path.size() > input.target_rules.max_path_bytes) {
                detail = "目标路径长度超过目标系统上限（" +
                         std::to_string(input.target_rules.max_path_bytes) + " 字节）";
                next = "缩短目录映射或文件名后重试";
            }
        }
        if (detail.empty()) {
            result.mapping_relative_root = normalized_root;
            result.relative_path = normalized_path;
            result.target_relative_path = combined_path;
            result.target_absolute_path = join_utf8(input.target_space.root, combined_path);
            record(DeployGateCheckKind::kRelativePath, DeployGateCheckStatus::kPassed,
                   "相对路径已规范化并位于目录映射内：" + combined_path, {});
        } else {
            record(DeployGateCheckKind::kRelativePath, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 3. Exclusion: default rules and the mapping's own exclusions are the same
    // ones the manifest and the preview use.
    if (blocked) {
        not_reached(DeployGateCheckKind::kExclusion);
    } else {
        std::string detail;
        std::string next;
        if (core::is_excluded(combined_path, core::default_exclusion_rules())) {
            detail = "目标路径属于默认排除范围（同步元数据、版本管理状态、依赖目录或缓存），不能部署";
            next = "选择可同步的资料路径，或先确认该内容不属于排除范围";
        } else {
            const std::vector<std::string> exclusions =
                normalized_exclusions(input.mapping_exclusions, normalized_root);
            if (is_excluded_path(normalized_path, exclusions)) {
                detail = "目标路径被该目录映射的排除项排除，不能部署";
                next = "调整目录映射的排除项或选择其他路径后重试";
            }
        }
        if (detail.empty()) {
            record(DeployGateCheckKind::kExclusion, DeployGateCheckStatus::kPassed,
                   "目标路径不在默认排除或目录映射排除范围内", {});
        } else {
            record(DeployGateCheckKind::kExclusion, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 4. Target compatibility: the blocking issues were rejected above, so this
    // check reports the advisories the user should know about.
    if (blocked) {
        not_reached(DeployGateCheckKind::kTargetCompatibility);
    } else {
        for (const core::PathIssueRecord& advisory : advisories) {
            result.warnings.push_back(advisory_issue_text(advisory));
        }
        if (advisories.empty()) {
            record(DeployGateCheckKind::kTargetCompatibility, DeployGateCheckStatus::kPassed,
                   "目标路径与目标系统路径规则兼容，没有提示项", {});
        } else {
            record(DeployGateCheckKind::kTargetCompatibility, DeployGateCheckStatus::kPassed,
                   "目标路径兼容，另有 " + std::to_string(advisories.size()) +
                       " 条目标端提示，部署后请核对显示名称",
                   "确认提示项不影响目标端使用");
        }
    }

    // 5. Target space: existence and writability are facts supplied by the
    // caller, normally from observe_target_space().
    if (blocked) {
        not_reached(DeployGateCheckKind::kTargetSpace);
    } else {
        std::string detail;
        std::string next;
        if (input.target_space.root.empty()) {
            detail = "未设置目标资料空间根";
            next = "选择或创建专用资料空间后重试";
        } else if (!input.target_space.exists) {
            detail = "目标资料空间根不存在：" + input.target_space.root;
            next = "确认资料空间已经创建并可访问后重试";
        } else if (!input.target_space.directory) {
            detail = "目标资料空间根不是目录：" + input.target_space.root;
            next = "选择正确的资料空间目录后重试";
        } else if (!input.target_space.writable) {
            detail = "目标资料空间不可写";
            if (!input.target_space.detail.empty()) {
                detail += "：" + input.target_space.detail;
            }
            next = "检查目录权限或磁盘状态后重试";
        }
        if (detail.empty()) {
            record(DeployGateCheckKind::kTargetSpace, DeployGateCheckStatus::kPassed,
                   "目标资料空间根存在且可写：" + input.target_space.root, {});
        } else {
            record(DeployGateCheckKind::kTargetSpace, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 6. Staged content: the verified content must still be on disk with the
    // recorded size. The digest is re-checked by the controller immediately before
    // the copy, so the gate only proves the staging area is intact.
    if (blocked) {
        not_reached(DeployGateCheckKind::kStagedContent);
    } else {
        std::string detail;
        std::string next;
        if (!valid_sha256_hex(input.task.digest)) {
            detail = "暂存内容摘要无效（需要 64 位十六进制 SHA-256）";
            next = "重新校验暂存内容并登记摘要后重试";
        } else if (input.task.staged_content_path.empty()) {
            detail = "缺少暂存内容路径";
            next = "重新完成接收暂存与校验后重试";
        } else {
            std::error_code code;
            const fs::path staged = path_from_utf8(input.task.staged_content_path);
            if (!fs::is_regular_file(staged, code) || code) {
                detail = "暂存内容不存在或不是普通文件：" + input.task.staged_content_path;
                next = "重新完成接收暂存与校验后重试";
            } else {
                const std::uint64_t actual = fs::file_size(staged, code);
                if (code) {
                    detail = "无法读取暂存内容大小：" + input.task.staged_content_path;
                    next = "检查暂存目录权限后重新校验";
                } else if (actual != input.task.size_bytes) {
                    detail = "暂存内容大小与登记不符（登记 " +
                             std::to_string(input.task.size_bytes) + " 字节，实际 " +
                             std::to_string(actual) + " 字节）";
                    next = "重新完成接收暂存与校验后重试";
                }
            }
        }
        if (detail.empty()) {
            record(DeployGateCheckKind::kStagedContent, DeployGateCheckStatus::kPassed,
                   "暂存内容已就位：" + std::to_string(input.task.size_bytes) +
                       " 字节，摘要已登记",
                   {});
        } else {
            record(DeployGateCheckKind::kStagedContent, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 7. Save confirmation: a save receipt older than this task cannot prove that
    // the delivered content was saved, and a missing receipt blocks the step.
    if (blocked) {
        not_reached(DeployGateCheckKind::kSaveConfirmation);
    } else {
        std::string detail;
        std::string next;
        std::int64_t task_seconds = 0;
        std::int64_t receipt_seconds = 0;
        if (!input.save.present) {
            detail = "尚未收到本次任务的保存确认回执，不能把内容写入运行资料";
            next = "在酒馆中保存并确认保存回执后重新运行部署闸门";
        } else if (!input.save.saved) {
            detail = "保存回执未标记已保存";
            next = "确认酒馆已完成保存后再试";
        } else if (!input.save.task_id.empty() && input.save.task_id != input.task.task_id) {
            detail = "保存回执属于其他任务（" + input.save.task_id + "），不能用于本次部署";
            next = "让酒馆针对本次任务重新保存并生成回执";
        } else if (!parse_utc_seconds(input.task.verified_utc, &task_seconds)) {
            detail = "暂存校验时间无法核对（需要 YYYY-MM-DDTHH:MM:SSZ）";
            next = "重新校验暂存内容并记录时间后重试";
        } else if (!parse_utc_seconds(input.save.confirmed_utc, &receipt_seconds)) {
            detail = "保存回执时间无法核对（需要 YYYY-MM-DDTHH:MM:SSZ）";
            next = "重新生成保存回执后重试";
        } else if (receipt_seconds < task_seconds) {
            detail = "保存回执早于本次暂存校验时间，不能证明已保存本次内容（回执 " +
                     input.save.confirmed_utc + "，校验 " + input.task.verified_utc + "）";
            next = "让酒馆重新保存并生成新的回执后重试";
        }
        if (detail.empty()) {
            record(DeployGateCheckKind::kSaveConfirmation, DeployGateCheckStatus::kPassed,
                   "已收到本次保存回执：" + input.save.confirmed_utc, {});
        } else {
            record(DeployGateCheckKind::kSaveConfirmation, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 8. Maintenance pause: a running instance must be paused and the pause must
    // belong to the observed launch generation and intent version. A stopped
    // instance needs no pause, but its snapshot must not claim a live process or a
    // reachable service.
    if (blocked) {
        not_reached(DeployGateCheckKind::kMaintenancePause);
    } else {
        std::string detail;
        std::string next;
        const InstanceSnapshot& instance = input.instance;
        switch (instance.phase) {
            case DeployInstancePhase::kStopped: {
                if (instance.process_live) {
                    detail = "实例状态为已停止，但进程仍在运行，快照自相矛盾";
                    next = "刷新实例状态，确认进程已经退出后重试";
                } else if (instance.service_reachable) {
                    detail = "实例状态为已停止，但服务仍可访问，快照自相矛盾";
                    next = "确认酒馆服务已经停止后重试";
                }
                break;
            }
            case DeployInstancePhase::kMaintenancePaused: {
                if (!input.pause.paused) {
                    detail = "实例处于维护暂停，但缺少暂停确认";
                    next = "在实例页确认暂停并等待停止后重试";
                } else if (input.pause.generation != instance.generation) {
                    detail = "暂停确认属于旧的启动代次（确认 " +
                             std::to_string(input.pause.generation) + "，当前 " +
                             std::to_string(instance.generation) + "）";
                    next = "针对当前启动代次重新暂停并确认";
                } else if (input.pause.intent_version != instance.intent_version) {
                    detail = "暂停确认属于旧的运行意图版本（确认 " +
                             std::to_string(input.pause.intent_version) + "，当前 " +
                             std::to_string(instance.intent_version) + "）";
                    next = "针对当前运行意图版本重新暂停并确认";
                } else if (instance.process_live) {
                    detail = "实例进程仍在运行，尚未确认停止";
                    next = "等待进程退出，或先停止实例后重试";
                } else if (instance.service_reachable) {
                    detail = "服务仍在响应，无法确认已暂停";
                    next = "确认酒馆服务已停止后再部署";
                }
                break;
            }
            case DeployInstancePhase::kRunning: {
                const bool pause_matches =
                    input.pause.paused && input.pause.generation == instance.generation &&
                    input.pause.intent_version == instance.intent_version;
                detail = pause_matches
                             ? "已收到暂停确认，但实例仍在运行，尚未实际停止"
                             : "实例正在运行，部署前必须先暂停服务并确认停止";
                next = "在实例页暂停服务，等待进程退出并能确认停止后重试";
                break;
            }
            case DeployInstancePhase::kStarting:
                detail = "实例正在启动，状态尚未稳定";
                next = "等待实例进入运行或停止状态后重试";
                break;
            case DeployInstancePhase::kStopping:
                detail = "实例正在停止，状态尚未稳定";
                next = "等待实例完全停止后重试";
                break;
            case DeployInstancePhase::kPreparing:
                detail = "实例正在准备运行环境，状态尚未稳定";
                next = "等待实例进入稳定状态后重试";
                break;
            case DeployInstancePhase::kFaulted:
                detail = "实例处于故障状态，不能确认维护暂停";
                next = "先处理故障或停止实例后重试";
                break;
            case DeployInstancePhase::kHostUnavailable:
                detail = "运行宿主不可用，不能确认维护暂停";
                next = "恢复运行宿主后重试";
                break;
            case DeployInstancePhase::kUnconfigured:
                detail = "实例尚未配置，不能部署运行资料";
                next = "先完成实例配置后重试";
                break;
        }
        if (detail.empty()) {
            if (instance.phase == DeployInstancePhase::kMaintenancePaused) {
                record(DeployGateCheckKind::kMaintenancePause, DeployGateCheckStatus::kPassed,
                       "维护暂停有效：启动代次 " + std::to_string(instance.generation) +
                           "，运行意图版本 " + std::to_string(instance.intent_version),
                       {});
            } else {
                record(DeployGateCheckKind::kMaintenancePause, DeployGateCheckStatus::kPassed,
                       "实例已停止，无需额外暂停", {});
            }
            if (instance.phase == DeployInstancePhase::kStopped &&
                instance.intent == RunIntent::kRunning) {
                result.warnings.push_back(
                    "用户运行意图为运行，但实例当前已停止；部署完成后需要重新核对并恢复实例");
            }
        } else {
            record(DeployGateCheckKind::kMaintenancePause, DeployGateCheckStatus::kBlocked,
                   std::move(detail), std::move(next));
            blocked = true;
        }
    }

    // 9. Run intent baseline: the stamp the controller compares before, between
    // and after the writes.
    if (blocked) {
        not_reached(DeployGateCheckKind::kRunIntentBaseline);
    } else {
        result.stamp.generation = input.instance.generation;
        result.stamp.intent_version = input.instance.intent_version;
        result.stamp.intent = input.instance.intent;
        result.stamp.phase = input.instance.phase;
        result.stamp.paused = input.instance.phase == DeployInstancePhase::kMaintenancePaused;
        result.stamp.captured_utc = utc_now();
        record(DeployGateCheckKind::kRunIntentBaseline, DeployGateCheckStatus::kPassed,
               "运行意图基线已记录：启动代次 " + std::to_string(input.instance.generation) +
                   "，运行意图版本 " + std::to_string(input.instance.intent_version) +
                   "，状态 " + phase_label(input.instance.phase),
               {});
    }

    result.decision = blocked ? DeployGateDecision::kBlocked : DeployGateDecision::kDeploy;
    if (blocked) {
        for (const DeployGateCheck& check : result.checks) {
            if (check.status == DeployGateCheckStatus::kBlocked) {
                result.summary = check.detail;
                result.next_step = check.next_step;
                break;
            }
        }
        if (result.next_step.empty()) {
            result.next_step = "处理阻塞原因后重新运行部署闸门";
        }
    } else {
        result.summary =
            "部署闸门通过：资料关联、目标路径、保存确认与维护暂停均有效，可以开始事务部署";
        result.next_step = "按事务部署并在部署前后核对运行意图版本与启动代次；部署后复验摘要";
    }
    return result;
}

}  // namespace stsync::desktop
