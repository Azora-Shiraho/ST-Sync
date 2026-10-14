#include "stsync/core/content.hpp"

#include "stsync/core/sha256.hpp"

namespace stsync::core {
namespace {

bool is_lower_hex(std::string_view text) {
    for (const char character : text) {
        const bool digit = character >= '0' && character <= '9';
        const bool letter = character >= 'a' && character <= 'f';
        if (!digit && !letter) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool ContentDigest::valid() const {
    if (algorithm != HashAlgorithm::kSha256) {
        return false;
    }
    return hex.size() == 64 && is_lower_hex(hex);
}

std::string ContentDigest::qualified() const {
    if (!valid()) {
        return {};
    }
    return "sha256:" + hex;
}

ContentDigest ContentDigest::from_hex(std::string hex_value) {
    ContentDigest digest;
    digest.algorithm = HashAlgorithm::kSha256;
    digest.hex = std::move(hex_value);
    return digest;
}

ContentDigest ContentDigest::from_bytes(std::string_view bytes) {
    ContentDigest digest;
    digest.algorithm = HashAlgorithm::kSha256;
    digest.hex = sha256_hex(bytes);
    return digest;
}

bool ContentId::same_content(const ContentId& other) const {
    if (!has_identity() || !other.has_identity()) {
        return false;
    }
    return size_bytes == other.size_bytes && digest.algorithm == other.digest.algorithm &&
           digest.hex == other.digest.hex;
}

EntrySnapshot EntrySnapshot::unknown() {
    return EntrySnapshot{};
}

EntrySnapshot EntrySnapshot::absent() {
    EntrySnapshot snapshot;
    snapshot.state = EntryState::kDeleted;
    return snapshot;
}

EntrySnapshot EntrySnapshot::present(ContentId content) {
    EntrySnapshot snapshot;
    snapshot.state = EntryState::kPresent;
    snapshot.content = std::move(content);
    return snapshot;
}

bool same_observed_content(const EntrySnapshot& left, const EntrySnapshot& right) {
    if (!left.is_present() || !right.is_present()) {
        return false;
    }
    if (!left.content.has_identity() || !right.content.has_identity()) {
        return false;
    }
    return left.content.same_content(right.content);
}

}  // namespace stsync::core