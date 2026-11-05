#pragma once
#ifndef STSYNC_RECOVERY_PROTOTYPE_BUILD
#error "Recovery prototype is test-only; enable its dedicated test target."
#endif
#include "engine/recovery_barrier.hpp"
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <string>
#include <thread>
#include <utility>

namespace stsync::desktop {
// Owner-thread recovery lifetime primitive. Completion never releases the
// barrier: the owner must publish a successful generation before accepting it.
// A failed/cancelled generation stays quarantined until same-root recovery succeeds.
class RecoveryJob {
public:
    struct Result { bool consistent{false}; bool cancelled{false}; std::string detail; };
    using Cancelled = std::function<bool()>;
    using Work = std::function<Result(const std::string&, const Cancelled&)>;
    explicit RecoveryJob(RecoveryBarrier& barrier) : m_barrier(barrier) {}
    ~RecoveryJob() { cancel(); drain(); }
    RecoveryJob(const RecoveryJob&) = delete;
    RecoveryJob& operator=(const RecoveryJob&) = delete;
    bool start(std::string canonical_root, Work work) {
        if (m_lease || m_thread.joinable() || canonical_root.empty() || !work) return false;
        auto lease = m_barrier.recovery(canonical_root);
        if (!lease) return false;
        m_lease = std::move(lease);
        m_root = std::move(canonical_root);
        m_cancel = false; m_done = false; m_result = {};
        m_generation = m_barrier.generation();
        try {
            m_thread = std::thread([this, work = std::move(work)] {
                try {
                    m_result = work(m_root, [this] { return m_cancel.load(); });
                    if (m_cancel.load()) { m_result.consistent = false; m_result.cancelled = true; }
                } catch (const std::exception& error) {
                    m_result = {false, false, error.what()};
                } catch (...) {
                    m_result = {false, false, "Recovery worker failed"};
                }
                m_done.store(true, std::memory_order_release);
            });
        } catch (...) { m_lease.reset(); throw; }
        return true;
    }
    const RecoveryBarrier::Lease& lease() const { return m_lease; }
    void cancel() { m_cancel.store(true); }
    bool done() const { return m_done.load(std::memory_order_acquire); }
    bool running() const { return m_lease && !done(); }
    std::uint64_t generation() const { return m_generation; }
    const std::string& root() const { return m_root; }
    // Owner-thread only. Never reads worker results until release/acquire done.
    const Result* result() const { return done() ? &m_result : nullptr; }
    bool accept(std::uint64_t generation, const std::string& root) {
        if (!m_lease || !done() || generation != m_generation || root != m_root ||
            !m_result.consistent || m_result.cancelled) return false;
        drain();
        if (!m_barrier.resolve(m_lease, m_root)) return false;
        m_lease.reset(); return true;
    }
    // Abandon worker ownership after drain; the barrier retains its quarantine.
    // This never reenables writers or permits recovery of another root.
    bool discard_after_drain() {
        if (!done()) return false;
        drain(); m_lease.reset(); return true;
    }
private:
    void drain() { if (m_thread.joinable()) m_thread.join(); }
    RecoveryBarrier& m_barrier;
    RecoveryBarrier::Lease m_lease;
    std::thread m_thread;
    std::atomic<bool> m_cancel{false}, m_done{false};
    std::string m_root;
    std::uint64_t m_generation{0};
    Result m_result;
};
}
