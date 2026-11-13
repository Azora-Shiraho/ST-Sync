#pragma once
#include "vss_snapshot_identity.hpp"
#include <string_view>
namespace stsync::desktop::detail {
inline constexpr char vss_intent_hex[]="0123456789abcdef";
    inline bool valid_vss_intent_expectation(const VssSnapshotExpectation& ids) {
        for (const auto& id : {ids.snapshot, ids.snapshot_set, ids.provider}) {
            bool nonzero = false;
            for (const auto b : id) nonzero = nonzero || b != 0;
            if (!nonzero) return false;
        }
        const auto& v = ids.original_volume;
        if (v.size() != 49 || v.substr(0, 11) != L"\\\\?\\Volume{" || v.substr(47) != L"}\\") return false;
        for (std::size_t i = 11; i < 47; ++i) {
            const auto p = i - 11;
            const auto c = v[i];
            if (p == 8 || p == 13 || p == 18 || p == 23) { if (c != L'-') return false; }
            else if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'))) return false;
        }
        return true;
    }
inline std::string pending_vss_intent_record(const VssSnapshotExpectation& ids) {
    if(!valid_vss_intent_expectation(ids))return {};
        std::string record = "STSYNC-VSS-INTENT-1\n";
        for (const auto& id : {ids.snapshot, ids.snapshot_set, ids.provider}) {
            for (const auto b : id) { record += vss_intent_hex[b >> 4]; record += vss_intent_hex[b & 15]; }
            record += '\n';
        }
        for (const auto c : ids.original_volume) record += static_cast<char>(c);
        record += "\nPENDING\n";
    return record;
}
    inline bool has_complete_vss_intent_record(std::string_view bytes) {
        // Strict parsing is only for display; NOT sufficient to recover access.
        constexpr std::string_view prefix = "STSYNC-VSS-INTENT-1\n";
        constexpr std::string_view suffix = "\nPENDING\nCONFIRMED-ABSENT\n";
        constexpr std::size_t volume_length = 49;
        if (bytes.size() != prefix.size() + 3 * 33 + volume_length + suffix.size() ||
            !bytes.starts_with(prefix) || !bytes.ends_with(suffix)) return false;
        VssSnapshotExpectation ids;
        std::size_t p = prefix.size();
        for (auto* id : {&ids.snapshot, &ids.snapshot_set, &ids.provider}) {
            for (auto& b : *id) {
                const auto hi = std::string_view(vss_intent_hex).find(bytes[p++]);
                const auto lo = std::string_view(vss_intent_hex).find(bytes[p++]);
                if (hi == std::string_view::npos || lo == std::string_view::npos) return false;
                b = static_cast<std::uint8_t>((hi << 4) | lo);
            }
            if (bytes[p++] != '\n') return false;
        }
        for (std::size_t i = 0; i < volume_length; ++i) ids.original_volume += static_cast<wchar_t>(bytes[p++]);
        return valid_vss_intent_expectation(ids);
    }
}
