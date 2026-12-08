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
std::uint64_t WindowsPrivatePipe::duplicate_peer_handle(std::uint64_t, std::string&) { return 0; }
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
namespace {
snapshot::SourceDirectoryIdentity source_identity() {
    snapshot::SourceDirectoryIdentity id;
    id.volume_guid_root = L"\\\\?\\Volume{01234567-89ab-cdef-0123-456789abcdef}\\";
    id.volume_serial = 0x123456789abcdef0ULL; id.file_id[0] = 0x12; id.file_id[15] = 0xab;
    return id;
}
std::string identity_request() { return frame("capture-source-identity"); }
std::string identity_response() {
    auto s = identity_request(); s.pop_back();
    return s + ",\"identity\":\"01234567-89ab-cdef-0123-456789abcdef:123456789abcdef0:120000000000000000000000000000ab\"}";
}
}
STSYNC_TEST(helper_channel_source_identity_exact_roundtrip_and_sequence) {
    HelperCaptureChannel helper(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'), deadline());
    input = identity_response();
    const auto id = helper.request_source_identity();
    STSYNC_CHECK(id && snapshot::same_source_directory_identity(*id, source_identity()));
    STSYNC_CHECK(output == identity_request());
    input = frame("capture-current", "2"); STSYNC_CHECK(helper.check());
}
STSYNC_TEST(helper_channel_source_identity_controller_checks_real_owner) {
    HelperCaptureChannel controller(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    input = identity_request(); int calls = 0;
    STSYNC_CHECK(controller.serve_source_identity(source_identity(), [&] { ++calls; return true; }));
    STSYNC_CHECK(calls == 3 && output == identity_response());
}
STSYNC_TEST(helper_channel_source_identity_replay_and_malformed_never_recover) {
    for (const auto& wrong : {frame("capture-current"), identity_response()+" ", std::string("{}")}) {
        HelperCaptureChannel helper(pipe(), HelperCaptureChannel::Side::Helper, std::string(64, 'a'), deadline());
        input = wrong; STSYNC_CHECK(!helper.request_source_identity());
        input = identity_response(); STSYNC_CHECK(!helper.request_source_identity());
    }
}
STSYNC_TEST(helper_channel_source_identity_invalid_owner_never_sends) {
    HelperCaptureChannel controller(pipe(), HelperCaptureChannel::Side::Controller, std::string(64, 'a'), deadline());
    input = identity_request(); auto id = source_identity(); id.file_id.fill(0);
    STSYNC_CHECK(!controller.serve_source_identity(id, [] { return true; }));
    STSYNC_CHECK(sends == 0 && receives == 0);
}
STSYNC_TEST(helper_recovery_wrong_side_or_expired_never_sends) {
    HelperCaptureChannel c(pipe(),HelperCaptureChannel::Side::Controller,std::string(64,'a'),deadline());
    STSYNC_CHECK(!c.request_recovery_custody());STSYNC_CHECK(sends==0&&receives==0);
    HelperCaptureChannel d(pipe(),HelperCaptureChannel::Side::Helper,std::string(64,'a'),std::chrono::steady_clock::now());
    STSYNC_CHECK(!d.request_recovery_custody());STSYNC_CHECK(sends==0&&receives==0);
}
STSYNC_TEST(helper_recovery_bad_frame_revocation_is_sticky) {
    for(auto bad:{frame("capture-current"),frame("recovery-custody","01"),std::string("{}")}){
        HelperCaptureChannel c(pipe(),HelperCaptureChannel::Side::Helper,std::string(64,'a'),deadline());input=bad;
        STSYNC_CHECK(!c.request_recovery_custody());STSYNC_CHECK(output==frame("recovery-custody"));
        const auto count=receives;STSYNC_CHECK(!c.request_recovery_custody());STSYNC_CHECK(receives==count);
    }
}
#ifndef _WIN32
STSYNC_TEST(helper_recovery_valid_wire_is_not_synthetic_custody) {
    // Invalid native handles may be parsed but cannot create an actual receipt.
    HelperCaptureChannel c(pipe(),HelperCaptureChannel::Side::Helper,std::string(64,'a'),deadline());
    snapshot::copy_detail::RecoveryCustodyWire w;w.directory=0x40;w.lock=0x44;w.volume=1;w.directory_id[0]=1;w.lock_id[0]=2;
    auto prefix=frame("recovery-custody");prefix.pop_back();
    input=prefix+",\"custody\":\""+snapshot::copy_detail::recovery_custody_token(w)+"\"}";
    STSYNC_CHECK(!c.request_recovery_custody());STSYNC_CHECK(!c.request_recovery_custody());
}

#endif

STSYNC_TEST(helper_channel_capture_failure_is_bounded_terminal_and_never_acknowledged) {
    HelperCaptureChannel sender(pipe(),HelperCaptureChannel::Side::Helper,std::string(64,'a'),deadline());
    STSYNC_CHECK(sender.report_capture_failure(7,0x80004005U,10,5));
    const auto failure=output;STSYNC_CHECK(failure.size()<256);
    STSYNC_CHECK(!sender.check());
    HelperCaptureChannel receiver(pipe(),HelperCaptureChannel::Side::Controller,std::string(64,'a'),deadline());
    input=failure;int accepted=0;
    STSYNC_CHECK(!receiver.serve_capture_step([&](auto){++accepted;return true;},[]{return true;}));
    STSYNC_CHECK(accepted==0&&sends==0);
    STSYNC_CHECK(receiver.capture_failure()=="vss-stage=capture; hresult=0x80004005; file-error=10; native=0x00000005");
    STSYNC_CHECK(!receiver.serve_capture_step([](auto){return true;},[]{return true;}));
    for(int kind=0;kind<4;++kind){
        HelperCaptureChannel rejected(pipe(),HelperCaptureChannel::Side::Controller,std::string(64,'a'),deadline());
        input=failure;
        if(kind==0)input.replace(input.find("80004005"),8,"00000000");
        if(kind==1)input.replace(input.find("00000007"),8,"000000ff");
        if(kind==2)input[12]='b';
        if(kind==3)input+=' ';
        STSYNC_CHECK(!rejected.serve_capture_step([](auto){return true;},[]{return true;}));
        STSYNC_CHECK(rejected.capture_failure().empty()&&sends==0);
    }
}
