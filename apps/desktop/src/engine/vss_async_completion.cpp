#include "engine/vss_async_completion.hpp"

#if defined(_WIN32)
#include <windows.h>
#include <vss.h>
#include <vsserror.h>
static_assert(static_cast<std::uint32_t>(S_OK) == stsync::desktop::detail::vss_async_status::ok);
static_assert(static_cast<std::uint32_t>(VSS_S_ASYNC_PENDING) == stsync::desktop::detail::vss_async_status::pending);
static_assert(static_cast<std::uint32_t>(VSS_S_ASYNC_FINISHED) == stsync::desktop::detail::vss_async_status::finished);
static_assert(static_cast<std::uint32_t>(VSS_S_ASYNC_CANCELLED) == stsync::desktop::detail::vss_async_status::cancelled);
#endif

namespace stsync::desktop::detail {
namespace {
bool failed(std::uint32_t value) noexcept { return (value & 0x80000000U) != 0; }
}

bool VssAsyncCompletion::terminal_observed() const noexcept {
    return phase_ == VssAsyncPhase::Finished || phase_ == VssAsyncPhase::Cancelled ||
           phase_ == VssAsyncPhase::Failed;
}

bool VssAsyncCompletion::may_inspect_result() const noexcept {
    return phase_ == VssAsyncPhase::Finished && first_stop_ == VssAsyncStop::None;
}

void VssAsyncCompletion::stop(VssAsyncStop reason,
                              std::optional<std::uint32_t> error) noexcept {
    if (first_stop_ == VssAsyncStop::None) first_stop_ = reason;
    if (!first_error_ && error) first_error_ = error;
}

void VssAsyncCompletion::observe_wait(std::uint32_t result) noexcept {
    if (terminal_observed()) return;
    // A successful Wait never establishes completion. The monotonic deadline
    // belongs to the native caller; do not invent a timeout HRESULT mapping.
    if (result != vss_async_status::ok) {
        stop(VssAsyncStop::WaitError, result);
        phase_ = VssAsyncPhase::Unknown;
    }
}

void VssAsyncCompletion::observe_query(std::uint32_t call_result,
                                      std::optional<std::uint32_t> result) noexcept {
    if (terminal_observed()) return;
    if (call_result != vss_async_status::ok) {
        stop(VssAsyncStop::QueryError, call_result);
        phase_ = VssAsyncPhase::Unknown;
        return;
    }
    if (!result) {
        stop(VssAsyncStop::MissingResult);
        phase_ = VssAsyncPhase::Unknown;
        return;
    }
    if (*result == vss_async_status::pending) {
        phase_ = VssAsyncPhase::Pending;
        return;
    }
    if (*result == vss_async_status::finished) {
        phase_ = VssAsyncPhase::Finished;
    } else if (*result == vss_async_status::cancelled) {
        phase_ = VssAsyncPhase::Cancelled;
        stop(VssAsyncStop::OperationCancelled);
    } else if (failed(*result)) {
        phase_ = VssAsyncPhase::Failed;
        stop(VssAsyncStop::OperationFailed, result);
    } else {
        phase_ = VssAsyncPhase::Unknown;
        stop(VssAsyncStop::UnexpectedStatus, result);
        return;
    }
    terminal_result_ = result;
}

void VssAsyncCompletion::request_stop(VssAsyncStopRequest reason) noexcept {
    switch (reason) {
    case VssAsyncStopRequest::UserCancelled: stop(VssAsyncStop::UserCancelled); break;
    case VssAsyncStopRequest::DeadlineExpired: stop(VssAsyncStop::DeadlineExpired); break;
    case VssAsyncStopRequest::OwnerClosing: stop(VssAsyncStop::OwnerClosing); break;
    }
}

bool VssAsyncCompletion::claim_cancel_attempt() noexcept {
    if (first_stop_ == VssAsyncStop::None || terminal_observed() || cancel_attempted_)
        return false;
    cancel_attempted_ = true;
    return true;
}

void VssAsyncCompletion::observe_cancel(std::uint32_t result) noexcept {
    if (!cancel_attempted_ || cancel_result_) return;
    cancel_result_ = result;
    // Cancel S_OK means cancellation succeeded according to the Windows API.
    // Our deliberately stricter policy still requires a subsequent successful
    // QueryStatus before treating the async object as drained. No cancel return
    // (including FINISHED) can restore use after a local stop/fault.
    if (failed(result) && !first_error_) first_error_ = result;
}

} // namespace stsync::desktop::detail
