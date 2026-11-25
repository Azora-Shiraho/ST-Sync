#pragma once

#include "stsync/protocol/paired_sync.hpp"
#include "stsync/protocol/paired_whole.hpp"

namespace stsync::protocol {

inline constexpr std::uint64_t kPairedFileChunk = 48 * 1024;
enum class PairedFileOp { kPull, kChunk, kPush, kAck, kApply, kQuery, kGroup, kSkip, kStatus };
struct PairedFileMessage {
    ControlEnvelope envelope;
    PairedFileOp op{PairedFileOp::kPull};
    std::string id; // request UUID echoed by response
    PairedSyncBinding file;
    std::string sourceSnapshot; // full, verified inventory, not an old daily list
    std::uint64_t offset{};
    std::string data; // canonical base64 for chunk and push
    std::string status, reason;
    std::vector<PairedWholeRow> dependencies;
};
bool paired_file_response(PairedFileOp op);
JsonValue paired_file_to_json(const PairedFileMessage&);
bool paired_file_from_json(const JsonValue&, MessageType, PairedFileMessage&);

} // namespace stsync::protocol
