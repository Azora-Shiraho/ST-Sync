#include "stsync/core/update_manifest.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "monocypher-ed25519.h"

namespace stsync::core {

namespace {

int base64_value(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return 26 + (ch - 'a');
    if (ch >= '0' && ch <= '9') return 52 + (ch - '0');
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

bool decode_base64_exact64(std::string_view input, std::array<std::uint8_t, 64>& out) {
    std::string cleaned;
    cleaned.reserve(input.size());
    for (const char ch : input) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        cleaned.push_back(ch);
    }
    if (cleaned.empty() || (cleaned.size() % 4) != 0) {
        return false;
    }

    std::vector<std::uint8_t> decoded;
    decoded.reserve((cleaned.size() / 4) * 3);
    for (std::size_t i = 0; i < cleaned.size(); i += 4) {
        const unsigned char c0 = static_cast<unsigned char>(cleaned[i]);
        const unsigned char c1 = static_cast<unsigned char>(cleaned[i + 1]);
        const unsigned char c2 = static_cast<unsigned char>(cleaned[i + 2]);
        const unsigned char c3 = static_cast<unsigned char>(cleaned[i + 3]);

        const int v0 = base64_value(c0);
        const int v1 = base64_value(c1);
        if (v0 < 0 || v1 < 0) return false;

        const bool pad2 = (c2 == '=');
        const bool pad3 = (c3 == '=');
        if (pad2 && !pad3) return false;
        if ((pad2 || pad3) && (i + 4 != cleaned.size())) return false;

        const int v2 = pad2 ? 0 : base64_value(c2);
        const int v3 = pad3 ? 0 : base64_value(c3);
        if (v2 < 0 || v3 < 0) return false;

        decoded.push_back(static_cast<std::uint8_t>((v0 << 2) | (v1 >> 4)));
        if (!pad2) {
            decoded.push_back(static_cast<std::uint8_t>(((v1 & 0x0F) << 4) | (v2 >> 2)));
        }
        if (!pad3) {
            decoded.push_back(static_cast<std::uint8_t>(((v2 & 0x03) << 6) | v3));
        }
    }

    if (decoded.size() != 64) {
        return false;
    }
    for (std::size_t i = 0; i < 64; ++i) {
        out[i] = decoded[i];
    }
    return true;
}

bool parse_uint32(std::string_view sv, std::uint32_t& out) {
    if (sv.empty() || sv.size() > 10) return false;
    std::uint64_t val = 0;
    for (const char ch : sv) {
        if (ch < '0' || ch > '9') return false;
        val = val * 10 + static_cast<std::uint64_t>(ch - '0');
        if (val > std::numeric_limits<std::uint32_t>::max()) return false;
    }
    out = static_cast<std::uint32_t>(val);
    return true;
}

std::optional<ReleaseChannel> parse_channel(std::string_view text) {
    if (text == "dev") return ReleaseChannel::kDev;
    if (text == "alpha") return ReleaseChannel::kAlpha;
    if (text == "beta") return ReleaseChannel::kBeta;
    if (text == "rc") return ReleaseChannel::kRc;
    if (text == "release") return ReleaseChannel::kRelease;
    return std::nullopt;
}

}  // namespace

bool verify_ed25519(std::string_view message,
                    const std::array<std::uint8_t, 64>& signature,
                    const std::array<std::uint8_t, 32>& public_key) {
    const auto* msg_ptr = reinterpret_cast<const std::uint8_t*>(message.data());
    return crypto_ed25519_check(signature.data(), public_key.data(), msg_ptr, message.size()) == 0;
}

bool verify_ed25519_base64(std::string_view message,
                           std::string_view signature_base64,
                           const std::array<std::uint8_t, 32>& public_key) {
    std::array<std::uint8_t, 64> raw_sig{};
    if (!decode_base64_exact64(signature_base64, raw_sig)) {
        return false;
    }
    return verify_ed25519(message, raw_sig, public_key);
}

std::optional<ParsedVersion> parse_version(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' ||
                             text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) {
        text.remove_prefix(1);
    }
    if (text.empty()) return std::nullopt;

    const std::size_t dash = text.find('-');
    const std::string_view base = (dash == std::string_view::npos) ? text : text.substr(0, dash);
    const std::string_view suffix =
        (dash == std::string_view::npos) ? std::string_view{} : text.substr(dash + 1);

    const std::size_t dot1 = base.find('.');
    if (dot1 == std::string_view::npos) return std::nullopt;
    const std::size_t dot2 = base.find('.', dot1 + 1);
    if (dot2 == std::string_view::npos) return std::nullopt;
    if (base.find('.', dot2 + 1) != std::string_view::npos) return std::nullopt;

    ParsedVersion out;
    if (!parse_uint32(base.substr(0, dot1), out.major)) return std::nullopt;
    if (!parse_uint32(base.substr(dot1 + 1, dot2 - dot1 - 1), out.minor)) return std::nullopt;
    if (!parse_uint32(base.substr(dot2 + 1), out.patch)) return std::nullopt;

    if (dash == std::string_view::npos) {
        out.channel = ReleaseChannel::kRelease;
        out.date = 0;
        out.build = 1;
        return out;
    }

    if (suffix.empty()) return std::nullopt;

    // Split suffix by '.' into: channel [.date_or_build] [.build]
    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    while (pos <= suffix.size()) {
        const std::size_t next = suffix.find('.', pos);
        if (next == std::string_view::npos) {
            parts.push_back(suffix.substr(pos));
            break;
        }
        parts.push_back(suffix.substr(pos, next - pos));
        pos = next + 1;
    }
    if (parts.empty() || parts.size() > 3) return std::nullopt;

    const auto channel = parse_channel(parts[0]);
    if (!channel.has_value()) return std::nullopt;
    out.channel = *channel;
    out.date = 0;
    out.build = 1;

    if (parts.size() == 2) {
        std::uint32_t val = 0;
        if (!parse_uint32(parts[1], val)) return std::nullopt;
        if (parts[1].size() == 8) {
            out.date = val;
        } else {
            out.build = val;
        }
    } else if (parts.size() == 3) {
        if (parts[1].size() != 8) return std::nullopt;
        if (!parse_uint32(parts[1], out.date)) return std::nullopt;
        if (!parse_uint32(parts[2], out.build)) return std::nullopt;
    }

    return out;
}

int compare_versions(const ParsedVersion& lhs, const ParsedVersion& rhs) {
    if (lhs.major != rhs.major) return lhs.major < rhs.major ? -1 : 1;
    if (lhs.minor != rhs.minor) return lhs.minor < rhs.minor ? -1 : 1;
    if (lhs.patch != rhs.patch) return lhs.patch < rhs.patch ? -1 : 1;
    const auto lc = static_cast<std::uint8_t>(lhs.channel);
    const auto rc = static_cast<std::uint8_t>(rhs.channel);
    if (lc != rc) return lc < rc ? -1 : 1;
    if (lhs.date != rhs.date) return lhs.date < rhs.date ? -1 : 1;
    if (lhs.build != rhs.build) return lhs.build < rhs.build ? -1 : 1;
    return 0;
}

bool is_update_available(std::string_view current_version, std::string_view candidate_version) {
    const auto current = parse_version(current_version);
    const auto candidate = parse_version(candidate_version);
    if (!current.has_value() || !candidate.has_value()) return false;
    return compare_versions(*current, *candidate) < 0;
}

}  // namespace stsync::core
