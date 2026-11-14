#pragma once

// Service probe: port occupancy and service availability of one instance.
//
// A live process and a reachable service are separate facts: the process can run
// while the service is still starting, and the port can be held by a program
// this application does not manage. The probe reports both, so the run state
// machine can refuse to take over a process it did not start.

#include <cstdint>
#include <string>

namespace stsync::desktop {

enum class PortState : std::uint8_t {
    kFree = 0,
    kInUse,
    kUnknown,
};

struct PortProbe {
    PortState state{PortState::kUnknown};
    std::string detail;  // Simplified Chinese
};

struct ServiceProbe {
    bool reachable{false};
    int status_code{0};
    std::uint32_t latency_ms{0};
    std::string detail;  // Simplified Chinese
};

// A Windows loopback refusal can arrive after approximately two seconds.
// Callers run this bounded probe off the UI thread; a timeout stays unknown.
PortProbe probe_port(std::uint16_t port, std::uint32_t timeout_ms = 3000);

// Asks the service for its entry page. Only the status line is used; the body is
// discarded, so a large response cannot stall the interface.
ServiceProbe probe_http(const std::string& url, std::uint32_t timeout_ms = 1500);

// Convenience for one instance: the address shown by the interface.
std::string local_service_url(std::uint16_t port);

}  // namespace stsync::desktop
