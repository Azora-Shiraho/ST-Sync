// Standalone synthetic transport translation unit. NEVER link with the native
// pipe implementation or production library; no injection API exists there.
#include "runtime/helper_capture_channel.hpp"
#include <test_support.hpp>
#include <chrono>
#include <stdexcept>
using namespace stsync::desktop;
namespace {
std::string input, output;
bool send_ok = true, receive_ok = true;
int closes = 0, sends = 0, receives = 0;
auto deadline() { return std::chrono::steady_clock::now() + std::chrono::seconds(5); }
std::string frame(const char* kind, const char* sequence = "1") {
    return "{\"binding\":\"" + std::string(64, 'a') + "\",\"kind\":\"" + kind +
        "\",\"sequence\":\"" + sequence + "\",\"version\":1}";
}
std::unique_ptr<WindowsPrivatePipe> pipe() {
    input.clear(); output.clear(); send_ok = receive_ok = true; closes = sends = receives = 0;
    std::string error; return WindowsPrivatePipe::create(error);
}
}
namespace stsync::desktop {
struct WindowsPrivatePipe::Impl {};
WindowsPrivatePipe::WindowsPrivatePipe(std::unique_ptr<Impl> p): impl_(std::move(p)) {}
WindowsPrivatePipe::~WindowsPrivatePipe() = default;
std::unique_ptr<WindowsPrivatePipe> WindowsPrivatePipe::create(std::string&) {
    return std::unique_ptr<WindowsPrivatePipe>(new WindowsPrivatePipe(std::make_unique<Impl>()));
}
bool WindowsPrivatePipe::send_line(std::string_view value, std::uint32_t, std::string&) {
    ++sends; output = value; return send_ok;
}
bool WindowsPrivatePipe::receive_line(std::string& value, std::uint32_t, std::string&) {
    ++receives; value = input; return receive_ok;
}
void WindowsPrivatePipe::close() { ++closes; }
}
STSYNC_TEST(helper_channel_replay_never_reopens) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'), deadline());
    input = frame("capture-current"); STSYNC_CHECK(c.check());
    STSYNC_CHECK(output == frame("capture-check"));
    STSYNC_CHECK(!c.check());
    input = frame("capture-current", "2"); STSYNC_CHECK(!c.check());
    STSYNC_CHECK(receives == 2);
}
STSYNC_TEST(helper_channel_sequence_advances_exactly) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'), deadline());
    input = frame("capture-current"); STSYNC_CHECK(c.check());
    input = frame("capture-current", "2"); STSYNC_CHECK(c.check());
    STSYNC_CHECK(output == frame("capture-check", "2"));
}
STSYNC_TEST(helper_channel_expiry_and_wrong_side_send_nothing) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'),
        std::chrono::steady_clock::now());
    STSYNC_CHECK(!c.check()); STSYNC_CHECK(sends == 0 && receives == 0);
    HelperCaptureChannel d(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    STSYNC_CHECK(!d.check()); STSYNC_CHECK(!d.serve_check([] { return true; }));
    STSYNC_CHECK(sends == 0 && receives == 0);
}
STSYNC_TEST(helper_channel_rejects_binding_and_noncanonical_frames) {
    for (const auto& suffix : {std::string(" "), std::string("\n"), std::string("{}")}) {
        HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'), deadline());
        input = frame("capture-current") + suffix; STSYNC_CHECK(!c.check());
        input = frame("capture-current"); STSYNC_CHECK(!c.check());
    }
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'b'), deadline());
    input = frame("capture-current"); STSYNC_CHECK(!c.check());
}
STSYNC_TEST(helper_channel_invalid_local_binding_is_terminal) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'A'), deadline());
    STSYNC_CHECK(!c.check()); STSYNC_CHECK(sends == 0);
}
STSYNC_TEST(helper_channel_controller_rechecks_actual_holder_three_times) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    input = frame("capture-check"); int calls = 0;
    STSYNC_CHECK(c.serve_check([&] { ++calls; return true; }));
    STSYNC_CHECK(calls == 3 && output == frame("capture-current"));
}
STSYNC_TEST(helper_channel_controller_wrong_binding_never_sends_reply) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    input = frame("capture-check", "01"); int calls = 0;
    STSYNC_CHECK(!c.serve_check([&] { ++calls; return true; }));
    STSYNC_CHECK(calls == 1 && sends == 0);
}
STSYNC_TEST(helper_channel_controller_revoke_at_each_boundary_is_sticky) {
    for (int boundary = 1; boundary <= 3; ++boundary) {
        HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
        input = frame("capture-check"); int calls = 0;
        STSYNC_CHECK(!c.serve_check([&] { return ++calls != boundary; }));
        STSYNC_CHECK(!c.serve_check([] { return true; }));
        STSYNC_CHECK(sends == (boundary == 3 ? 1 : 0));
    }
}
STSYNC_TEST(helper_channel_controller_missing_or_throwing_callback_denies) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    STSYNC_CHECK(!c.serve_check({}));
    HelperCaptureChannel d(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    STSYNC_CHECK(!d.serve_check([]()->bool { throw std::runtime_error("test"); }));
    STSYNC_CHECK(sends == 0 && receives == 0);
}
STSYNC_TEST(helper_channel_transport_failure_never_reconnects) {
    HelperCaptureChannel c(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'), deadline());
    receive_ok = false; STSYNC_CHECK(!c.check()); receive_ok = true;
    input = frame("capture-current"); STSYNC_CHECK(!c.check()); STSYNC_CHECK(receives == 1);
}
