#include "stsync/protocol/paired_sync.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <string_view>

#include "stsync/core/content.hpp"
#include "stsync/core/relative_path.hpp"

namespace stsync::protocol {
namespace {

constexpr std::array<std::string_view, 5> kOps{"describe", "stage", "apply", "query", "receipt"};
constexpr std::array<std::string_view, 7> kStatuses{
    "", "ready", "staged", "applied", "missing", "blocked", "interrupted"};

template<class T, std::size_t N>
std::optional<T> parse_enum(std::string_view name, const std::array<std::string_view, N>& table) {
    const auto it = std::find(table.begin(), table.end(), name);
    if (it == table.end()) return std::nullopt;
    return static_cast<T>(it - table.begin());
}

bool is_hex(char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); }

bool uuid(std::string_view value) {
    if (value.size() != 36) return false;
    for (std::size_t index = 0; index < value.size(); ++index) {
        const bool separator = index == 8 || index == 13 || index == 18 || index == 23;
        if (separator ? value[index] != '-' : !is_hex(value[index])) return false;
    }
    return value != "00000000-0000-0000-0000-000000000000";
}

bool token(std::string_view value, std::size_t maximum = 128) {
    return !value.empty() && value != "." && value != ".." && value.size() <= maximum &&
           std::all_of(value.begin(), value.end(), [](char ch) {
               return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                      (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-';
           });
}

bool path_ok(std::string_view path) {
    if (path.size() > kMaxPathBytes || path.find('\\') != std::string_view::npos) return false;
    const auto result = core::normalize_relative_path(path, core::PathRules::windows());
    return result.ok() && result.path.value == path;
}

bool content_ok(const PairedSyncContent& value) {
    return value.size <= kPairedSyncMaxFileBytes && value.digest.starts_with("sha256:") &&
           core::ContentDigest::from_hex(value.digest.substr(7)).valid() &&
           std::all_of(value.digest.begin() + 7, value.digest.end(), is_hex);
}

bool field(const JsonValue& value, std::string_view name, std::string& result) {
    const auto* item = value.find(name);
    if (item && (!item->is_string() || item->as_string().empty())) return false;
    if (item) result = item->as_string();
    return true;
}

std::int64_t decimal(const JsonValue* value) {
    if (!value || !value->is_string()) return -1;
    const auto str = value->as_string();
    if (str.empty() || str.size() > 19 || (str.size() > 1 && str.front() == '0') ||
        !std::all_of(str.begin(), str.end(), [](char ch) { return ch >= '0' && ch <= '9'; })) return -1;
    return json_int64(value, -1);
}

bool unique_members(const JsonValue& value) {
    if (!value.is_object() || value.size() > 24) return false;
    const auto& fields = value.as_object();
    for (auto it = fields.cbegin(); it != fields.cend(); ++it)
        if (std::any_of(it + 1, fields.cend(), [&](const auto& member) { return it->first == member.first; }))
            return false;
    return true;
}

bool read_content(const JsonValue& value, std::string_view size_field,
                  std::string_view digest_field, std::optional<PairedSyncContent>& output) {
    const auto* size = value.find(size_field);
    const auto* digest = value.find(digest_field);
    if (!size && !digest) return true;
    if (!size || !digest || !digest->is_string()) return false;
    const auto bytes = decimal(size);
    if (bytes < 0) return false;
    output = PairedSyncContent{static_cast<std::uint64_t>(bytes), std::string(digest->as_string())};
    return content_ok(*output);
}

}  // namespace

bool validate_paired_sync(const PairedSyncMessage& message) {
    if (static_cast<std::size_t>(message.op) >= kOps.size() ||
        static_cast<std::size_t>(message.request_op) >= kOps.size() ||
        static_cast<std::size_t>(message.status) >= kStatuses.size()) return false;
    const auto& scope = message.binding;
    if (!is_compatible(message.envelope.version) || !token(message.envelope.request_id) ||
        !token(message.envelope.session_id) || message.envelope.task_id != scope.operation_id ||
        !uuid(scope.operation_id) || !uuid(scope.job_id) || scope.generation == 0 ||
        scope.generation > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return false;
    const bool receipt = message.op == PairedSyncOp::kReceipt;
    if (receipt != (message.status != PairedSyncStatus::kNone) ||
        (receipt && message.request_op == PairedSyncOp::kReceipt)) return false;
    if (!message.reason.empty() &&
        (!token(message.reason, 64) ||
         (message.status != PairedSyncStatus::kBlocked && message.status != PairedSyncStatus::kInterrupted &&
          (message.status != PairedSyncStatus::kMissing || message.reason != "stage_missing"))))
        return false;
    const auto operation = receipt ? message.request_op : message.op;
    const bool roots_empty = scope.mapping_id.empty() && scope.source_root_id.empty() &&
        scope.target_mapping_id.empty() && scope.target_root_id.empty();
    const bool roots_present = token(scope.mapping_id) && token(scope.source_root_id) &&
        token(scope.target_mapping_id) && token(scope.target_root_id);
    if (operation == PairedSyncOp::kDescribe) {
        const bool source_only = token(scope.mapping_id) && token(scope.source_root_id) &&
            scope.target_mapping_id.empty() && scope.target_root_id.empty();
        if ((!roots_empty && !source_only && !roots_present) ||
            !scope.path.empty() || scope.expected_target || scope.content)
            return false;
        return !receipt || (message.status == PairedSyncStatus::kReady && roots_present) ||
               message.status == PairedSyncStatus::kBlocked ||
               message.status == PairedSyncStatus::kInterrupted;
    }
    if (!roots_present || !path_ok(scope.path) || !scope.content || !content_ok(*scope.content) ||
        (scope.expected_target && !content_ok(*scope.expected_target))) return false;
    if (!receipt) return true;
    switch (message.status) {
        case PairedSyncStatus::kStaged:
            return operation == PairedSyncOp::kStage || operation == PairedSyncOp::kQuery;
        case PairedSyncStatus::kApplied:
            // Query recovers a successful commit whose reply was lost.
            return operation == PairedSyncOp::kApply || operation == PairedSyncOp::kQuery ||
                   operation == PairedSyncOp::kStage;
        case PairedSyncStatus::kMissing:
            return operation == PairedSyncOp::kQuery;
        case PairedSyncStatus::kBlocked:
        case PairedSyncStatus::kInterrupted:
            return true;
        default:
            return false;
    }
}

JsonValue paired_sync_to_json(const PairedSyncMessage& message) {
    if (!validate_paired_sync(message)) return JsonValue::null();
    const auto& binding = message.binding;
    auto outer = to_json(message.envelope,
        message.op == PairedSyncOp::kReceipt ? MessageType::kTaskResult : MessageType::kTaskStatus).as_object();
    JsonObject body;
    auto put = [&body](std::string name, std::string_view value) {
        if (!value.empty()) body.emplace_back(std::move(name), JsonValue::string(std::string(value)));
    };
    put("op", kOps[static_cast<std::size_t>(message.op)]);
    put("operation_id", binding.operation_id);
    put("job_id", binding.job_id);
    set_int64(body, "generation", static_cast<std::int64_t>(binding.generation));
    put("mapping_id", binding.mapping_id);
    put("source_root_id", binding.source_root_id);
    put("target_mapping_id", binding.target_mapping_id);
    put("target_root_id", binding.target_root_id);
    put("path", binding.path);
    if (binding.expected_target) {
        set_int64(body, "expected_size", static_cast<std::int64_t>(binding.expected_target->size));
        put("expected_digest", binding.expected_target->digest);
    }
    if (binding.content) {
        set_int64(body, "size", static_cast<std::int64_t>(binding.content->size));
        put("digest", binding.content->digest);
    }
    if (message.op == PairedSyncOp::kReceipt) {
        put("request_op", kOps[static_cast<std::size_t>(message.request_op)]);
        put("status", kStatuses[static_cast<std::size_t>(message.status)]);
        put("reason", message.reason);
    }
    outer.emplace_back("paired_sync", JsonValue::object(std::move(body)));
    return JsonValue::object(std::move(outer));
}

bool paired_sync_from_json(const JsonValue& value, MessageType frame, PairedSyncMessage& out) {
    PairedSyncMessage message;
    const auto* body = value.find("paired_sync");
    const auto* kind = value.find("kind");
    if (!unique_members(value) || !body || !unique_members(*body) || !kind || !kind->is_string() ||
        kind->as_string() != to_string(frame) || !from_json(value, message.envelope)) return false;
    std::string op, request_op, status;
    auto& b = message.binding;
    if (!field(*body, "op", op) || !field(*body, "request_op", request_op) ||
        !field(*body, "status", status) || !field(*body, "reason", message.reason) ||
        !field(*body, "operation_id", b.operation_id) || !field(*body, "job_id", b.job_id) ||
        !field(*body, "mapping_id", b.mapping_id) || !field(*body, "source_root_id", b.source_root_id) ||
        !field(*body, "target_mapping_id", b.target_mapping_id) || !field(*body, "target_root_id", b.target_root_id) ||
        !field(*body, "path", b.path) || !read_content(*body, "expected_size", "expected_digest", b.expected_target) ||
        !read_content(*body, "size", "digest", b.content)) return false;
    const auto generation = decimal(body->find("generation"));
    const auto operation = parse_enum<PairedSyncOp>(op, kOps);
    if (!operation || generation <= 0) return false;
    b.generation = static_cast<std::uint64_t>(generation);
    message.op = *operation;
    if (frame == MessageType::kTaskResult && message.op == PairedSyncOp::kReceipt) {
        const auto request = parse_enum<PairedSyncOp>(request_op, kOps);
        const auto result = parse_enum<PairedSyncStatus>(status, kStatuses);
        if (!request || !result) return false;
        message.request_op = *request;
        message.status = *result;
    } else if (frame != MessageType::kTaskStatus || message.op == PairedSyncOp::kReceipt ||
               !request_op.empty() || !status.empty()) {
        return false;
    }
    if (!validate_paired_sync(message)) return false;
    out = std::move(message);
    return true;
}

bool paired_sync_receipt_matches(const PairedSyncMessage& request,
                                 const PairedSyncMessage& receipt) {
    if (!validate_paired_sync(request) || !validate_paired_sync(receipt) ||
        request.op == PairedSyncOp::kReceipt || receipt.op != PairedSyncOp::kReceipt ||
        receipt.request_op != request.op || request.envelope.session_id != receipt.envelope.session_id ||
        request.envelope.request_id != receipt.envelope.request_id ||
        request.envelope.task_id != receipt.envelope.task_id) return false;
    if (request.op == PairedSyncOp::kDescribe && request.binding.target_mapping_id.empty()) {
        const auto& from = request.binding;
        const auto& to = receipt.binding;
        return from.operation_id == to.operation_id && from.job_id == to.job_id &&
               from.generation == to.generation &&
               (from.mapping_id.empty() ||
                (from.mapping_id == to.mapping_id && from.source_root_id == to.source_root_id));
    }
    return request.binding == receipt.binding;
}

}  // namespace stsync::protocol
