#pragma once
#ifndef STSYNC_RECOVERY_PROTOTYPE_BUILD
#error "Recovery prototype is test-only; enable its dedicated test target."
#endif
#include <memory>
#include <mutex>
#include <string>
#include <cstdint>

namespace stsync::desktop {
// Process-wide conservative barrier: recovery of any space excludes all owned
// writers. Tokens may cross threads, but they cannot be forged or double-released.
class RecoveryBarrier {
    struct State { std::mutex mutex; unsigned writers{0}; bool recovering{false}; bool unresolved{false}; std::string root; std::uint64_t generation{0}; };
    struct Token {
        std::shared_ptr<State> state; bool exclusive;
        Token(std::shared_ptr<State> s, bool e) : state(std::move(s)), exclusive(e) {}
        ~Token() { std::lock_guard lock(state->mutex); if (exclusive) state->recovering = false; else --state->writers; }
    };
    std::shared_ptr<State> m_state = std::make_shared<State>();
    std::weak_ptr<Token> m_recoveryToken;
public:
    using Lease = std::shared_ptr<void>;
    Lease writer(const Lease& recovery_permission = {}) {
        std::lock_guard lock(m_state->mutex);
        if (m_state->recovering) {
            const auto owner = m_recoveryToken.lock();
            return owner && recovery_permission.get() == owner.get() ? recovery_permission : Lease{};
        }
        if (m_state->unresolved) return {};
        auto token = std::make_shared<Token>(m_state, false);
        ++m_state->writers;
        return token;
    }
    Lease recovery(const std::string& root = {}) {
        std::lock_guard lock(m_state->mutex);
        if (m_state->recovering || m_state->writers || (m_state->unresolved && m_state->root != root)) return {};
        auto token = std::make_shared<Token>(m_state, true);
        m_state->recovering = true;
        m_state->unresolved = true; m_state->root = root; ++m_state->generation;
        m_recoveryToken = token;
        return token;
    }
    bool resolve(const Lease& lease, const std::string& root) {
        std::lock_guard lock(m_state->mutex);
        const auto owner = m_recoveryToken.lock();
        if (!owner || owner.get() != lease.get() || root != m_state->root) return false;
        m_state->unresolved = false; return true;
    }
    std::uint64_t generation() const { std::lock_guard lock(m_state->mutex); return m_state->generation; }
    bool blocked() const { std::lock_guard lock(m_state->mutex); return m_state->recovering || m_state->unresolved; }
};
inline RecoveryBarrier& application_recovery_barrier() {
    static RecoveryBarrier barrier;
    return barrier;
}
}
