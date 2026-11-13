#include "capture_revocation.hpp"
#include "owned_vss_capture.hpp"
#include <test_support.hpp>
#include <type_traits>
using namespace stsync::desktop::snapshot;
using stsync::desktop::detail::VssAsyncStopRequest;
static_assert(!std::is_copy_constructible_v<CaptureRevocation>);
static_assert(!std::is_copy_assignable_v<CaptureRevocation>);
static_assert(!std::is_move_constructible_v<CaptureRevocation>);
static_assert(!std::is_move_assignable_v<CaptureRevocation>);
static_assert(!std::is_default_constructible_v<BorrowedOwnedSnapshot>);
static_assert(!std::is_copy_constructible_v<BorrowedOwnedSnapshot>);
static_assert(!std::is_move_constructible_v<BorrowedOwnedSnapshot>);
STSYNC_TEST(capture_revocation_uses_real_cancel_and_cannot_be_reset) {
    std::atomic_bool cancel{};
    CaptureRevocation state(cancel, std::chrono::steady_clock::now()+std::chrono::minutes(1), [] {return true;});
    STSYNC_CHECK(!state.stop_reason());
    cancel.store(true); STSYNC_CHECK(state.stop_reason()==VssAsyncStopRequest::UserCancelled);
    cancel.store(false); STSYNC_CHECK(state.stop_reason()==VssAsyncStopRequest::UserCancelled);
}
STSYNC_TEST(capture_revocation_missing_checker_is_never_current) {
    std::atomic_bool cancel{};
    CaptureRevocation state(cancel, std::chrono::steady_clock::now()+std::chrono::minutes(1), {});
    STSYNC_CHECK(state.stop_reason()==VssAsyncStopRequest::UserCancelled);
}
STSYNC_TEST(capture_revocation_throw_cannot_escape_or_later_recover) {
    std::atomic_bool cancel{}; bool fault=true;
    CaptureRevocation state(cancel, std::chrono::steady_clock::now()+std::chrono::minutes(1), [&] {if(fault)throw 1;return true;});
    STSYNC_CHECK(state.stop_reason()==VssAsyncStopRequest::UserCancelled);
    fault=false; STSYNC_CHECK(state.stop_reason()==VssAsyncStopRequest::UserCancelled);
}
STSYNC_TEST(capture_revocation_changed_binding_never_regrants) {
    std::atomic_bool cancel{}; bool current=true;
    CaptureRevocation state(cancel, std::chrono::steady_clock::now()+std::chrono::minutes(1), [&] {return current;});
    STSYNC_CHECK(!state.stop_reason());
    current=false; STSYNC_CHECK(state.stop_reason().has_value());
    current=true; STSYNC_CHECK(state.stop_reason().has_value());
}
STSYNC_TEST(capture_revocation_expired_fixed_deadline_never_calls_checker) {
    std::atomic_bool cancel{}; int calls=0;
    CaptureRevocation state(cancel, std::chrono::steady_clock::now()-std::chrono::seconds(1), [&] {++calls;return true;});
    STSYNC_CHECK(state.stop_reason()==VssAsyncStopRequest::DeadlineExpired);
    STSYNC_CHECK(calls==0);
}
STSYNC_TEST(capture_default_outcome_is_not_confirmed_drained) {
    const SnapshotCaptureOutcome outcome;
    STSYNC_CHECK(!outcome.resources_drained);
}
