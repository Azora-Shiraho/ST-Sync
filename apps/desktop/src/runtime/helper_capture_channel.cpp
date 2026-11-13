#include "runtime/helper_capture_channel.hpp"
#include <algorithm>
#include <limits>
#include <utility>
namespace stsync::desktop {
HelperCaptureChannel::HelperCaptureChannel(std::unique_ptr<WindowsPrivatePipe> pipe,
        Side side, std::string binding, std::chrono::steady_clock::time_point deadline)
    : pipe_(std::move(pipe)), side_(side), binding_(std::move(binding)), deadline_(deadline) {
    if (!pipe_ || binding_.size() != 64 ||
        !std::all_of(binding_.begin(), binding_.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        })) revoke();
}
HelperCaptureChannel::~HelperCaptureChannel() { revoke(); }
void HelperCaptureChannel::revoke() noexcept {
    revoked_ = true;
    if (pipe_) pipe_->close();
}
bool HelperCaptureChannel::current() const noexcept {
    return !revoked_ && pipe_ && std::chrono::steady_clock::now() < deadline_ &&
        sequence_ != std::numeric_limits<std::uint64_t>::max();
}
std::uint32_t HelperCaptureChannel::remaining() const noexcept {
    if (!current()) return 0;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline_ - std::chrono::steady_clock::now()).count();
    if (ms <= 0) return 0;
    return static_cast<std::uint32_t>(std::min<std::int64_t>(ms, 30000));
}
std::string HelperCaptureChannel::frame(bool response) const {
    // Exact bounded canonical frames: reject extensions, duplicates, altered
    // bindings, noncanonical sequence spelling and replay, without JSON coercion.
    return "{\"binding\":\"" + binding_ + "\",\"kind\":\"" +
        (response ? "capture-current" : "capture-check") +
        "\",\"sequence\":\"" + std::to_string(sequence_) + "\",\"version\":1}";
}
bool HelperCaptureChannel::check() {
    if (side_ != Side::Helper || !current()) { revoke(); return false; }
    try {
        std::string error, response;
        auto wait = remaining();
        if (!wait || !pipe_->send_line(frame(false), wait, error) || !current()) {
            revoke(); return false;
        }
        wait = remaining();
        if (!wait || !pipe_->receive_line(response, wait, error) || !current() || response != frame(true)) {
            revoke(); return false;
        }
        ++sequence_;
        return true;
    } catch (...) { revoke(); return false; }
}
bool HelperCaptureChannel::serve_check(const std::function<bool()>& still_current) {
    if (side_ != Side::Controller || !current()) { revoke(); return false; }
    try {
        if (!still_current || !still_current()) { revoke(); return false; }
        std::string error, request;
        auto wait = remaining();
        if (!wait || !pipe_->receive_line(request, wait, error) || !current() ||
            request != frame(false) || !still_current()) { revoke(); return false; }
        wait = remaining();
        if (!wait || !pipe_->send_line(frame(true), wait, error) || !current() || !still_current()) {
            revoke(); return false;
        }
        ++sequence_;
        return true;
    } catch (...) { revoke(); return false; }
}
}
