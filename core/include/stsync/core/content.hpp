#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace stsync::core {

// Version tag for the canonical content identity. Bump when the digest input
// or the digest algorithm changes, so old baselines cannot be reused silently.
inline constexpr std::uint32_t kContentIdVersion = 1;

enum class HashAlgorithm : std::uint8_t {
    kUnknown = 0,
    kSha256 = 1,
};

struct ContentDigest {
    HashAlgorithm algorithm{HashAlgorithm::kUnknown};
    std::string hex;  // lowercase hexadecimal, 64 characters for SHA-256

    bool valid() const;
    std::string qualified() const;  // "sha256:<hex>"
    // Wraps an existing lowercase hexadecimal digest, for example one received
    // from the peer.
    static ContentDigest from_hex(std::string hex_value);
    // Computes the digest of raw bytes. This is the only place content is hashed.
    static ContentDigest from_bytes(std::string_view bytes);
};

// Content identity used for comparison and consensus. Modification time is
// carried for display and for change detection hints, never for equality.
struct ContentId {
    std::uint64_t size_bytes{0};
    ContentDigest digest{};
    std::uint64_t mtime_ns{0};  // 0 means unknown

    bool has_mtime() const { return mtime_ns != 0; }
    bool has_identity() const { return digest.valid(); }
    bool same_content(const ContentId& other) const;
};

enum class EntryState : std::uint8_t {
    kUnknown = 0,  // no trusted history and nothing observed
    kPresent = 1,
    kDeleted = 2,
};

// One side's observation of a single mapped path.
struct EntrySnapshot {
    EntryState state{EntryState::kUnknown};
    ContentId content{};

    bool is_present() const { return state == EntryState::kPresent; }
    bool has_identity() const { return is_present() && content.has_identity(); }

    static EntrySnapshot unknown();
    static EntrySnapshot absent();
    static EntrySnapshot present(ContentId content);
};

// True when both snapshots describe the same bytes. Snapshots without a
// content identity compare equal only when both are equally unknown.
bool same_observed_content(const EntrySnapshot& left, const EntrySnapshot& right);

}  // namespace stsync::core