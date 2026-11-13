#pragma once
#include "engine/vss_async_completion.hpp"
#include <atomic>
#include <chrono>
#include <functional>
namespace stsync::desktop::snapshot {
// Denial-only, single-threaded latch. A true callback never supplies source
// authority; the caller must already own the real binding and its lifetime.
class CaptureRevocation final {
public:
    CaptureRevocation(const CaptureRevocation&) = delete;
    CaptureRevocation& operator=(const CaptureRevocation&) = delete;
    CaptureRevocation(CaptureRevocation&&) = delete;
    CaptureRevocation& operator=(CaptureRevocation&&) = delete;
    CaptureRevocation(const std::atomic_bool& cancelled,
        std::chrono::steady_clock::time_point deadline, std::function<bool()> still_current)
        : cancelled_(cancelled), deadline_(deadline), still_current_(std::move(still_current)) {}
    std::optional<detail::VssAsyncStopRequest> stop_reason() noexcept {
        if (reason_) return reason_;
        if (cancelled_.load(std::memory_order_acquire))
            return reason_ = detail::VssAsyncStopRequest::UserCancelled;
        if (std::chrono::steady_clock::now() >= deadline_)
            return reason_ = detail::VssAsyncStopRequest::DeadlineExpired;
        try {
            if (!still_current_ || !still_current_())
                reason_ = detail::VssAsyncStopRequest::UserCancelled;
        } catch (...) { reason_ = detail::VssAsyncStopRequest::UserCancelled; }
        return reason_;
    }
private:
    const std::atomic_bool& cancelled_;
    const std::chrono::steady_clock::time_point deadline_;
    const std::function<bool()> still_current_;
    std::optional<detail::VssAsyncStopRequest> reason_;
};
}
