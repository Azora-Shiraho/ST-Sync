#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include "stsync/core/sha256.hpp"
#include "stsync/protocol/messages.hpp"

namespace stsync::protocol {
inline constexpr std::string_view kBootstrapCapability = "instance.bootstrap.v1";
inline constexpr std::string_view kBootstrapCapabilityV2 = "instance.bootstrap.v2";
inline constexpr std::string_view kBootstrapTreePolicyV2 = "preserve-dependencies-v1";
inline constexpr std::size_t kBootstrapPageEntries = 32;
inline constexpr std::uint64_t kBootstrapMaxInteger = 9223372036854775807ULL;

struct BootstrapEntry {
    std::uint64_t entry_id{0};
    std::string path, category, object_id, digest;
    std::uint64_t size_bytes{0};
    std::string kind{"file"};
    bool operator==(const BootstrapEntry&) const = default;
};

// Fields are operation-specific; see bootstrap-v1.md. The typed codec rejects
// missing required fields, unsafe paths, noncanonical numbers and wrong frames.
struct BootstrapMessage {
    ControlEnvelope envelope;
    std::uint32_t version{1};
    std::string tree_policy;
    std::uint64_t total_entries{0}, total_directories{0};
    std::string op, job_id, mapping_id, root_id, snapshot_id;
    std::string source_relative;
    std::vector<std::string> categories;
    std::uint64_t max_bytes{0}, max_file_bytes{0};
    std::string scope_digest, index_digest;
    // Authenticated summary metadata, never inferred from a received sidecar.
    JsonValue browser_state;
    std::uint64_t total_files{0}, total_bytes{0}, sequence{0};
    bool more{false};
    std::vector<BootstrapEntry> entries;
    BootstrapEntry entry;
    std::uint32_t stream_id{0};
    std::uint64_t transferred_bytes{0};
};

bool bootstrap_negotiated(const CapabilitySet& local, const CapabilitySet& peer, std::uint32_t version = 1);
MessageType bootstrap_frame_type(std::string_view op);
JsonValue bootstrap_to_json(const BootstrapMessage& message);
bool bootstrap_from_json(const JsonValue& value, MessageType frame,
                         BootstrapMessage& message, std::string* error = nullptr);
JsonValue bootstrap_error_to_json(const ErrorMessage& error, const BootstrapMessage& binding);
bool bootstrap_error_from_json(const JsonValue& value, ErrorMessage& error,
                               BootstrapMessage& binding, std::string* reason = nullptr);
bool validate_bootstrap_browser_state(const JsonValue& value, std::string_view job);
bool validate_bootstrap(const BootstrapMessage& message, std::string* error = nullptr);
JsonValue bootstrap_entry_json(const BootstrapEntry& entry, std::uint32_t version = 1);
std::string bootstrap_index_line(const BootstrapEntry& entry, std::uint32_t version = 1);
std::string bootstrap_scope_digest(const BootstrapMessage& prepare);
bool bootstrap_file_matches(const BootstrapMessage& file, const BootstrapMessage& snapshot,
                            const BootstrapEntry& indexed_entry);

// Constant-memory completion guard. Persistent storage owns pages, path tree
// validation, stream ownership and the actual verified file bytes. On recovery,
// replay durable pages and file receipts in index order to reconstruct this guard.
class BootstrapVerifier {
public:
    BootstrapVerifier(BootstrapMessage prepare, BootstrapMessage ready);
    bool valid() const { return valid_; }
    const std::string& error() const { return error_; }
    bool accept_page(const BootstrapMessage& page);
    bool accept_verified(const BootstrapMessage& receipt, std::uint64_t actual_bytes,
                         std::string_view actual_digest);
    bool accept_verified_directory(const BootstrapEntry& entry);
    bool complete(const BootstrapMessage& completion);
    std::uint64_t accepted_files() const { return files_; }
    std::uint64_t verified_files() const { return verified_files_; }
private:
    bool reject(const std::string& error);
    BootstrapMessage prepare_, ready_;
    bool valid_{false}, ended_{false}, completed_{false}, browser_state_seen_{false};
    std::string error_, last_key_;
    std::uint64_t sequence_{0}, files_{0}, bytes_{0}, verified_files_{0}, verified_bytes_{0};
    std::uint64_t entries_{0}, directories_{0}, verified_entries_{0}, verified_directories_{0};
    core::Sha256 index_hash_, verified_hash_;
};
}  // namespace stsync::protocol
