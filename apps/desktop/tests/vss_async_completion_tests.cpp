#include "engine/vss_async_completion.hpp"
#include <test_support.hpp>
#include <array>
#include <type_traits>

namespace {
using namespace stsync::desktop::detail;
namespace code = stsync::desktop::detail::vss_async_status;
constexpr std::uint32_t access_denied = 0x80070005U;
constexpr std::uint32_t unexpected_hresult = 0x8000ffffU;
void finished(VssAsyncCompletion& state) { state.observe_query(code::ok, code::finished); }
void check_stopped_after_finish(VssAsyncCompletion& state) {
    finished(state);
    STSYNC_CHECK(state.terminal_observed());
    STSYNC_CHECK(!state.needs_query());
    STSYNC_CHECK(!state.may_inspect_result());
}
}

STSYNC_TEST(vss_completion_starts_pending_without_cancel_permission) {
    VssAsyncCompletion state;
    STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Pending);
    STSYNC_CHECK(state.needs_query());
    STSYNC_CHECK(!state.may_inspect_result());
    STSYNC_CHECK(!state.claim_cancel_attempt());
    STSYNC_CHECK(!state.terminal_hresult());
}
STSYNC_TEST(vss_completion_wait_ok_does_not_finish) {
    VssAsyncCompletion state;
    state.observe_wait(code::ok);
    STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Pending);
    STSYNC_CHECK(!state.may_inspect_result());
    finished(state);
    STSYNC_CHECK(state.may_inspect_result());
}
STSYNC_TEST(vss_completion_pending_success_bit_is_not_finished) {
    VssAsyncCompletion state;
    state.observe_query(code::ok, code::pending);
    STSYNC_CHECK(state.needs_query());
    STSYNC_CHECK(!state.may_inspect_result());
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::None);
}
STSYNC_TEST(vss_completion_only_explicit_finished_allows_inspection) {
    VssAsyncCompletion state;
    finished(state);
    STSYNC_CHECK(state.may_inspect_result());
    STSYNC_CHECK(state.terminal_hresult() == std::optional<std::uint32_t>{code::finished});
    STSYNC_CHECK(!state.claim_cancel_attempt());
}
STSYNC_TEST(vss_completion_query_failure_discards_output) {
    VssAsyncCompletion state;
    state.observe_query(access_denied, code::finished);
    STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Unknown);
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::QueryError);
    STSYNC_CHECK(state.first_error_hresult() == std::optional<std::uint32_t>{access_denied});
    STSYNC_CHECK(!state.terminal_hresult());
    check_stopped_after_finish(state);
}
STSYNC_TEST(vss_completion_nonzero_query_success_is_not_accepted) {
    VssAsyncCompletion state;
    state.observe_query(1, code::finished);
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::QueryError);
    STSYNC_CHECK(state.needs_query());
    check_stopped_after_finish(state);
}
STSYNC_TEST(vss_completion_missing_output_is_not_zero) {
    VssAsyncCompletion state;
    state.observe_query(code::ok, {});
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::MissingResult);
    STSYNC_CHECK(!state.first_error_hresult());
    check_stopped_after_finish(state);
}
STSYNC_TEST(vss_completion_s_ok_and_unknown_positive_outputs_fail_closed) {
    for (const auto value : {0U, 1U, 0x0004230cU, 0x7fffffffU}) {
        VssAsyncCompletion state;
        state.observe_query(code::ok, value);
        STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Unknown);
        STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::UnexpectedStatus);
        STSYNC_CHECK(state.first_error_hresult() == std::optional<std::uint32_t>{value});
        check_stopped_after_finish(state);
    }
}
STSYNC_TEST(vss_completion_operation_failure_is_terminal_not_success) {
    VssAsyncCompletion state;
    state.observe_query(code::ok, access_denied);
    STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Failed);
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::OperationFailed);
    STSYNC_CHECK(state.terminal_hresult() == std::optional<std::uint32_t>{access_denied});
    STSYNC_CHECK(!state.may_inspect_result());
}
STSYNC_TEST(vss_completion_cancelled_status_is_terminal_not_success) {
    VssAsyncCompletion state;
    state.observe_query(code::ok, code::cancelled);
    STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Cancelled);
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::OperationCancelled);
    STSYNC_CHECK(!state.may_inspect_result());
}
STSYNC_TEST(vss_completion_wait_errors_are_sticky_but_do_not_prevent_drain) {
    for (const auto value : {access_denied, code::finished, code::pending, 1U}) {
        VssAsyncCompletion state;
        state.observe_wait(value);
        STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Unknown);
        STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::WaitError);
        state.observe_query(code::ok, code::pending);
        STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Pending);
        check_stopped_after_finish(state);
    }
}
STSYNC_TEST(vss_completion_all_local_stops_survive_late_success) {
    for (const auto reason : {VssAsyncStopRequest::UserCancelled,
                              VssAsyncStopRequest::DeadlineExpired,
                              VssAsyncStopRequest::OwnerClosing}) {
        VssAsyncCompletion state;
        state.request_stop(reason);
        STSYNC_CHECK(state.claim_cancel_attempt());
        STSYNC_CHECK(!state.claim_cancel_attempt());
        check_stopped_after_finish(state);
    }
}
STSYNC_TEST(vss_completion_cancel_status_never_substitutes_for_query) {
    for (const auto value : {code::ok, code::cancelled, code::finished, access_denied, 1U}) {
        VssAsyncCompletion state;
        state.request_stop(VssAsyncStopRequest::UserCancelled);
        STSYNC_CHECK(state.claim_cancel_attempt());
        state.observe_cancel(value);
        STSYNC_CHECK(state.cancel_result() == std::optional<std::uint32_t>{value});
        STSYNC_CHECK(state.needs_query());
        STSYNC_CHECK(!state.may_inspect_result());
        STSYNC_CHECK(!state.claim_cancel_attempt());
        check_stopped_after_finish(state);
    }
}
STSYNC_TEST(vss_completion_first_cancel_result_is_not_overwritten) {
    VssAsyncCompletion state;
    state.request_stop(VssAsyncStopRequest::DeadlineExpired);
    STSYNC_CHECK(state.claim_cancel_attempt());
    state.observe_cancel(access_denied);
    state.observe_cancel(code::ok);
    STSYNC_CHECK(state.cancel_result() == std::optional<std::uint32_t>{access_denied});
    STSYNC_CHECK(state.first_error_hresult() == std::optional<std::uint32_t>{access_denied});
    state.observe_query(code::ok, code::cancelled);
    STSYNC_CHECK(state.terminal_observed());
}
STSYNC_TEST(vss_completion_unclaimed_cancel_result_is_ignored) {
    VssAsyncCompletion state;
    state.observe_cancel(code::finished);
    STSYNC_CHECK(!state.cancel_attempted());
    STSYNC_CHECK(!state.cancel_result());
    STSYNC_CHECK(state.needs_query());
}
STSYNC_TEST(vss_completion_first_stop_and_first_native_error_are_retained) {
    VssAsyncCompletion state;
    state.request_stop(VssAsyncStopRequest::OwnerClosing);
    state.request_stop(VssAsyncStopRequest::UserCancelled);
    state.observe_query(access_denied, {});
    state.observe_wait(unexpected_hresult);
    STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::OwnerClosing);
    STSYNC_CHECK(state.first_error_hresult() == std::optional<std::uint32_t>{access_denied});
    check_stopped_after_finish(state);
}
STSYNC_TEST(vss_completion_terminal_observation_is_not_reopened) {
    for (const auto value : {code::finished, code::cancelled, access_denied}) {
        VssAsyncCompletion state;
        state.observe_query(code::ok, value);
        const auto phase = state.phase();
        const auto stop = state.first_stop();
        state.observe_query(code::ok, code::pending);
        state.observe_query(access_denied, code::finished);
        state.observe_wait(unexpected_hresult);
        STSYNC_CHECK_EQ(state.phase(), phase);
        STSYNC_CHECK_EQ(state.first_stop(), stop);
        STSYNC_CHECK(state.terminal_hresult() == std::optional<std::uint32_t>{value});
    }
}
STSYNC_TEST(vss_completion_stop_after_success_withdraws_result_use) {
    VssAsyncCompletion state;
    finished(state);
    STSYNC_CHECK(state.may_inspect_result());
    state.request_stop(VssAsyncStopRequest::UserCancelled);
    STSYNC_CHECK(!state.may_inspect_result());
    STSYNC_CHECK(state.terminal_observed());
    STSYNC_CHECK(!state.claim_cancel_attempt());
}
STSYNC_TEST(vss_completion_type_has_no_reset_or_duplicate_ownership) {
    static_assert(!std::is_copy_constructible_v<VssAsyncCompletion>);
    static_assert(!std::is_move_constructible_v<VssAsyncCompletion>);
    static_assert(std::is_nothrow_default_constructible_v<VssAsyncCompletion>);
    static_assert(noexcept(std::declval<VssAsyncCompletion&>().observe_query(0, 0)));
    static_assert(noexcept(std::declval<VssAsyncCompletion&>().request_stop(VssAsyncStopRequest::OwnerClosing)));
    static_assert(noexcept(std::declval<VssAsyncCompletion&>().claim_cancel_attempt()));
    static_assert(sizeof(VssAsyncCompletion) <= 64);
}
STSYNC_TEST(vss_completion_adversarial_sequences_keep_terminal_and_sticky_stop) {
    // Replay all 8^5 input sequences without copying a live operation state.
    for (unsigned trace = 0; trace != 32768; ++trace) {
        VssAsyncCompletion state;
        auto actions = trace;
        bool was_terminal = false;
        VssAsyncPhase terminal_phase{};
        VssAsyncStop stop = VssAsyncStop::None;
        unsigned cancel_claims = 0;
        for (unsigned step = 0; step != 5; ++step, actions /= 8) {
            switch (actions % 8) {
            case 0: state.observe_query(code::ok, code::pending); break;
            case 1: finished(state); break;
            case 2: state.observe_query(code::ok, code::cancelled); break;
            case 3: state.observe_query(code::ok, access_denied); break;
            case 4: state.observe_query(access_denied, code::finished); break;
            case 5: state.request_stop(VssAsyncStopRequest::UserCancelled); break;
            case 6: state.observe_wait(code::ok); break;
            case 7: state.observe_query(code::ok, 0); break;
            }
            if (was_terminal) STSYNC_CHECK_EQ(state.phase(), terminal_phase);
            if (stop != VssAsyncStop::None) STSYNC_CHECK_EQ(state.first_stop(), stop);
            if (state.first_stop() != VssAsyncStop::None) STSYNC_CHECK(!state.may_inspect_result());
            if (state.may_inspect_result()) {
                STSYNC_CHECK_EQ(state.phase(), VssAsyncPhase::Finished);
                STSYNC_CHECK_EQ(state.first_stop(), VssAsyncStop::None);
            }
            if (state.claim_cancel_attempt()) {
                ++cancel_claims;
                state.observe_cancel(code::finished);
                STSYNC_CHECK(!state.may_inspect_result());
            }
            STSYNC_CHECK(cancel_claims <= 1);
            was_terminal = state.terminal_observed();
            terminal_phase = state.phase();
            stop = state.first_stop();
        }
    }
}
