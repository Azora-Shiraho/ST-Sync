#pragma once

#include <cstdint>
#include <optional>

namespace stsync::desktop::detail {

// Raw 32-bit HRESULT representations; the Windows translation unit checks the
// constants against the installed SDK. Do not use SUCCEEDED for VSS statuses.
namespace vss_async_status {
inline constexpr std::uint32_t ok = 0;
inline constexpr std::uint32_t pending = 0x00042309;
inline constexpr std::uint32_t finished = 0x0004230a;
inline constexpr std::uint32_t cancelled = 0x0004230b;
} // namespace vss_async_status

enum class VssAsyncPhase { Pending, Unknown, Finished, Cancelled, Failed };
enum class VssAsyncStop {
    None, UserCancelled, DeadlineExpired, OwnerClosing,
    WaitError, QueryError, MissingResult, UnexpectedStatus, OperationFailed,
    OperationCancelled
};
enum class VssAsyncStopRequest { UserCancelled, DeadlineExpired, OwnerClosing };

// Pure, allocation-free policy for ONE already obtained IVssAsync object.
// This is production-source code, not a fake OS provider or source proof issuer.
// It neither starts VSS operations nor owns/releases COM or snapshot resources.
// Public observations are untrusted as authority; only a future concrete native
// requester may associate this policy with its private OS objects.
//
// The owner serializes all calls on its COM worker. It must never feed callbacks
// from another operation/generation. There is no reset, copy, or move operation.
// Wait/Cancel are performed OUTSIDE this object and never on the UI thread.
// A stop/fault permanently forbids result use but does not stop status polling.
// A terminal observation permits only async draining, NOT snapshot deletion:
// ownership reconciliation, active readers and source authorization are separate.
class VssAsyncCompletion final {
public:
    VssAsyncCompletion() noexcept = default;
    VssAsyncCompletion(const VssAsyncCompletion&) = delete;
    VssAsyncCompletion& operator=(const VssAsyncCompletion&) = delete;
    VssAsyncCompletion(VssAsyncCompletion&&) = delete;
    VssAsyncCompletion& operator=(VssAsyncCompletion&&) = delete;

    void observe_wait(std::uint32_t call_result) noexcept;
    // A failed call's output is never read, even if it appears to say FINISHED.
    // An unavailable output is distinct from HRESULT S_OK (which is NOT one of
    // the three documented generic VSS asynchronous operation statuses).
    void observe_query(std::uint32_t call_result,
                       std::optional<std::uint32_t> operation_result) noexcept;
    void request_stop(VssAsyncStopRequest reason) noexcept;

    // Claim BEFORE calling IVssAsync::Cancel. At most one claim per operation;
    // failed/unknown cancellation is reconciled by QueryStatus, never retried.
    bool claim_cancel_attempt() noexcept;
    void observe_cancel(std::uint32_t call_result) noexcept;

    VssAsyncPhase phase() const noexcept { return phase_; }
    VssAsyncStop first_stop() const noexcept { return first_stop_; }
    bool terminal_observed() const noexcept;
    bool needs_query() const noexcept { return !terminal_observed(); }
    bool may_inspect_result() const noexcept;
    bool cancel_attempted() const noexcept { return cancel_attempted_; }
    std::optional<std::uint32_t> cancel_result() const noexcept { return cancel_result_; }
    std::optional<std::uint32_t> first_error_hresult() const noexcept { return first_error_; }
    std::optional<std::uint32_t> terminal_hresult() const noexcept { return terminal_result_; }

private:
    void stop(VssAsyncStop reason, std::optional<std::uint32_t> error = {}) noexcept;
    VssAsyncPhase phase_{VssAsyncPhase::Pending};
    VssAsyncStop first_stop_{VssAsyncStop::None};
    std::optional<std::uint32_t> first_error_, terminal_result_, cancel_result_;
    bool cancel_attempted_{};
};

} // namespace stsync::desktop::detail
