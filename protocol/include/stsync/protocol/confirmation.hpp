#pragma once

#include <string>
#include <string_view>

namespace stsync::protocol {
// Empty on invalid input. Both peers must compare the entire result before
// granting first-use trust. The transcript binds both TLS certificates.
std::string confirmation_code(std::string_view initiator_pin, std::string_view responder_pin,
    std::string_view session, std::string_view request, std::string_view nonce);
}
