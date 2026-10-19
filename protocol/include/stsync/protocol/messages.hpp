#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "stsync/protocol/json.hpp"
#include "stsync/protocol/limits.hpp"

namespace stsync::protocol {

struct ProtocolVersion {
    std::uint16_t major{kProtocolMajor};
    std::uint16_t minor{kProtocolMinor};

    std::string text() const;  // "1.0"
    bool operator==(const ProtocolVersion& other) const = default;
};

bool parse_protocol_version(std::string_view text, ProtocolVersion& version);
bool is_compatible(const ProtocolVersion& version);

struct CapabilitySet {
    std::vector<std::string> names;  // canonical form: sorted and unique

    bool has(std::string_view name) const;
    void add(std::string_view name);
    void canonicalize();
    std::vector<std::string> unknown_names() const;
};

// A message is available only when the peer reports the capability and the
// capability itself is known to this protocol version.
bool operation_available(const CapabilitySet& peer, std::string_view required);

struct ControlEnvelope {
    ProtocolVersion version{};
    std::string request_id;
    std::string session_id;
    std::string task_id;
    std::string instance_id;
};

struct HelloMessage {
    ControlEnvelope envelope;
    std::string device_id;
    std::string device_name;
    std::string app_version;
    std::string platform;
    std::string nonce;
    std::uint64_t run_intent_revision{0};
    CapabilitySet capabilities;
};

struct HelloAckMessage {
    ControlEnvelope envelope;
    std::string device_id;
    std::string device_name;
    std::string app_version;
    std::string platform;
    std::string accepted_nonce;
    bool pairing_required{false};
    std::uint64_t run_intent_revision{0};
    CapabilitySet capabilities;
    CapabilitySet required_capabilities;
};

struct CapabilityReportMessage {
    ControlEnvelope envelope;
    std::uint64_t revision{0};
    CapabilitySet capabilities;
    CapabilitySet required_capabilities;
};

struct ErrorMessage {
    ControlEnvelope envelope;
    ErrorCategory category{ErrorCategory::kInternalError};
    bool retryable{false};
    std::string detail;
};

struct TaskStatusMessage {
    ControlEnvelope envelope;
    std::string mapping_id;
    TaskState state{TaskState::kWaitingCondition};
    std::uint8_t progress_percent{0};
    std::uint64_t transferred_bytes{0};
    std::uint64_t total_bytes{0};
    std::uint64_t generation{0};
    std::uint64_t run_intent_revision{0};
    std::string detail;
    // §14.7 task query request: "query" marks the message as a read-only query
    // instead of a chunk acknowledgement. The remaining fields carry the filter.
    std::string request;
    std::string query_id;
    std::vector<std::string> task_ids;
    std::string direction;  // "receive", "serve" or empty for both
};

// One task record returned by a §14.7 task query. The state is the local receipt
// state, not the transfer state enumeration: the two answer different questions.
struct TaskQueryRecord {
    std::string task_id;
    std::string direction;  // "receive" or "serve", relative to the queried node
    std::string mapping_id;
    std::string root_id;
    std::string path;
    std::string digest;
    std::string state;  // pending, verified, complete, failed, interrupted
    std::uint64_t size_bytes{0};
    std::uint64_t transferred_bytes{0};
    std::uint64_t generation{0};
    std::uint64_t updated_utc{0};  // UTC Unix epoch nanoseconds
};

struct TaskResultMessage {
    ControlEnvelope envelope;
    std::string mapping_id;
    TaskState state{TaskState::kCompleted};
    std::uint32_t verified_items{0};
    std::uint32_t failed_items{0};
    std::uint32_t skipped_items{0};
    std::uint32_t pending_items{0};
    std::uint64_t generation{0};
    std::string detail;
    // §14.4 content terminal receipt.
    std::string outcome;  // "verified" when the reader checked length and digest
    std::string digest;
    std::uint64_t size_bytes{0};
    std::uint64_t transferred_bytes{0};
    // §14.7 task query response.
    std::string query_id;
    std::vector<TaskQueryRecord> tasks;
};

struct ManifestEntry {
    std::string path;
    bool present{true};
    std::uint64_t size_bytes{0};
    std::string digest;  // "sha256:<hex>" or empty
    std::uint64_t mtime_ns{0};
};

struct ManifestBatchMessage {
    ControlEnvelope envelope;
    std::string mapping_id;
    std::string root_id;
    std::uint64_t sequence{0};
    bool more{false};
    std::vector<ManifestEntry> entries;
};

// Authorized source read and matching terminal receipt. The same facts bind
// every byte stream; local filesystem paths never cross this boundary.
struct FileReadMessage {
    ControlEnvelope envelope;
    std::string mapping_id, root_id, path, digest;
    std::uint64_t size_bytes{0};
    std::uint32_t stream_id{0};
};
JsonValue to_json(const FileReadMessage& message, MessageType type);
bool from_json(const JsonValue& value, FileReadMessage& message, MessageType type);

JsonValue to_json(const ProtocolVersion& version);
JsonValue to_json(const CapabilitySet& capabilities);
JsonValue to_json(const ControlEnvelope& envelope, MessageType type);

bool from_json(const JsonValue& value, ProtocolVersion& version);
bool from_json(const JsonValue& value, CapabilitySet& capabilities);
bool from_json(const JsonValue& value, ControlEnvelope& envelope);

JsonValue to_json(const HelloMessage& message);
JsonValue to_json(const HelloAckMessage& message);
JsonValue to_json(const CapabilityReportMessage& message);
JsonValue to_json(const ErrorMessage& message);
JsonValue to_json(const TaskStatusMessage& message);
JsonValue to_json(const TaskResultMessage& message);
JsonValue to_json(const ManifestBatchMessage& message);

bool from_json(const JsonValue& value, HelloMessage& message);
bool from_json(const JsonValue& value, HelloAckMessage& message);
bool from_json(const JsonValue& value, CapabilityReportMessage& message);
bool from_json(const JsonValue& value, ErrorMessage& message);
bool from_json(const JsonValue& value, TaskStatusMessage& message);
bool from_json(const JsonValue& value, TaskResultMessage& message);
bool from_json(const JsonValue& value, ManifestBatchMessage& message);

// Canonical UTF-8 JSON control payload, with the framing limits applied.
std::string encode_control(MessageType type, const JsonValue& body);
std::optional<JsonValue> decode_control(MessageType type, std::string_view payload,
                                        JsonError* error = nullptr);

// Canonical fixture form: the same bytes on both ends for the same message.
std::string canonical_payload(const JsonValue& body);

}  // namespace stsync::protocol
