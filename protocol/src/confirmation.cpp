#include "stsync/protocol/confirmation.hpp"

#include <algorithm>
#include "stsync/core/sha256.hpp"

namespace stsync::protocol {
std::string confirmation_code(std::string_view initiator_pin, std::string_view responder_pin,
    std::string_view session, std::string_view request, std::string_view nonce) {
    const auto pin_valid = [](std::string_view pin) {
        return pin.size() == 64 && std::all_of(pin.begin(), pin.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
    };
    if (!pin_valid(initiator_pin) || !pin_valid(responder_pin) || initiator_pin == responder_pin)
        return {};
    std::string transcript = "ST-Sync identity.compare.v1";
    for (const auto field : {initiator_pin, responder_pin, session, request, nonce}) {
        if (field.empty() || field.size() > 128) return {};
        transcript += ":" + std::to_string(field.size()) + ":" + std::string(field);
    }
    auto hex = core::sha256_hex(transcript).substr(0, 12);
    std::transform(hex.begin(), hex.end(), hex.begin(), [](char c) {
        return c >= 'a' && c <= 'f' ? static_cast<char>(c - 'a' + 'A') : c;
    });
    return hex.substr(0, 4) + " " + hex.substr(4, 4) + " " + hex.substr(8, 4);
}
}
