#pragma once
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
namespace stsync::desktop {
namespace detail { class VssIntentAdmission; }
class ManagedLiveSourceHold;
class OwnedHelperProcess;
// Read-only cross-thread observation of one real diagnostic child. Not a VSS
// cleanup proof. Only the held-task owner can prepare, only the launcher can
// advance, and only actual process HANDLE signaling can record Exited.
class HelperLifecycleCustody final {
public:
    enum class Phase { Prepared, Launching, Running, Exited, NoChild, Unknown };
    Phase phase() const noexcept { return phase_.load(); }
    ~HelperLifecycleCustody();
    bool process_ended() const noexcept;
    bool cancelled() const noexcept { return cancelled_.load()||std::chrono::steady_clock::now().time_since_epoch().count()>=active_deadline_.load(); }
private:
    HelperLifecycleCustody(std::string binding,std::chrono::steady_clock::time_point deadline,
        std::shared_ptr<detail::VssIntentAdmission> recovery):binding_(std::move(binding)),deadline_(deadline),active_deadline_(deadline.time_since_epoch().count()),recovery_(std::move(recovery)){}
    bool claim(const std::string& binding,std::chrono::steady_clock::time_point deadline) noexcept {
        if(cancelled()||binding!=binding_||deadline>deadline_)return false;
        auto expected=Phase::Prepared;return phase_.compare_exchange_strong(expected,Phase::Launching);
    }
    bool enter_snapshot_copy() noexcept {
        if(cancelled()||phase()!=Phase::Running||copy_started_.exchange(true))return false;
        active_deadline_.store((deadline_+std::chrono::minutes(30)-std::chrono::seconds(30)).time_since_epoch().count());
        return true;
    }
    std::atomic_bool copy_started_{};
    void cancel() noexcept { cancelled_.store(true);auto p=Phase::Prepared;phase_.compare_exchange_strong(p,Phase::NoChild); }
    void no_child() noexcept { auto p=Phase::Launching;phase_.compare_exchange_strong(p,Phase::NoChild); }
    void started() noexcept { phase_.store(Phase::Running); }
    void exited() noexcept { phase_.store(Phase::Exited); }
    void unknown() noexcept { phase_.store(Phase::Unknown); }
    void observe_process(void*) noexcept;
    std::atomic<void*> process_{};
    mutable std::atomic<Phase> phase_{Phase::Prepared};
    std::atomic_bool cancelled_{};
    const std::string binding_;
    const std::chrono::steady_clock::time_point deadline_;
    std::atomic<std::chrono::steady_clock::duration::rep> active_deadline_;
    const std::shared_ptr<detail::VssIntentAdmission> recovery_;
    friend class ManagedLiveSourceHold;
    friend class OwnedHelperProcess;
};
}
