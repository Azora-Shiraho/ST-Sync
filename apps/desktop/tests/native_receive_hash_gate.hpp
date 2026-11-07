#pragma once

#ifndef STSYNC_NATIVE_RECEIVE_TEST_GATE
#error "Native receive hash gates belong only to isolated test targets."
#endif
#ifdef STSYNC_NATIVE_RECEIVE_PRODUCTION_BUILD
#error "Production and test receive gate definitions must not be combined."
#endif

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace stsync::desktop::testing {

// One worker pauses after publishing its first partial hash progress. No worker
// state mutex may be held here: the GUI must still snapshot and cancel it.
class NativeReceiveHashGate {
public:
    struct Snapshot {
        bool reached{false};
        bool released{false};
        bool cancelled{false};
        std::uint64_t checked_bytes{0};
        std::uint64_t total_bytes{0};
    };

    void after_progress(std::uint64_t bytes, std::uint64_t total) {
        if (bytes == 0 || bytes >= total) return;
        std::unique_lock lock(m_mutex);
        if (m_state.reached || m_state.released || m_state.cancelled) return;
        m_state.reached = true;
        m_state.checked_bytes = bytes;
        m_state.total_bytes = total;
        m_wake.wait(lock, [this] { return m_state.released || m_state.cancelled; });
    }

    void release() {
        {
            std::lock_guard lock(m_mutex);
            m_state.released = true;
        }
        m_wake.notify_all();
    }

    void cancel() {
        {
            std::lock_guard lock(m_mutex);
            m_state.cancelled = true;
        }
        m_wake.notify_all();
    }

    Snapshot snapshot() const {
        std::lock_guard lock(m_mutex);
        return m_state;
    }

private:
    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    Snapshot m_state;
};

// Binding is on the constructing thread, never a process-wide next-worker hook.
// Each worker retains its own shared pointer before its thread is launched.
inline thread_local std::shared_ptr<NativeReceiveHashGate> native_receive_hash_gate;

class ScopedNativeReceiveHashGate {
public:
    ScopedNativeReceiveHashGate()
        : m_gate(std::make_shared<NativeReceiveHashGate>()),
          m_previous(std::exchange(native_receive_hash_gate, m_gate)) {}
    ~ScopedNativeReceiveHashGate() {
        native_receive_hash_gate = std::move(m_previous);
        // Failed assertions and other exceptions cannot strand a worker join.
        m_gate->release();
    }
    ScopedNativeReceiveHashGate(const ScopedNativeReceiveHashGate&) = delete;
    ScopedNativeReceiveHashGate& operator=(const ScopedNativeReceiveHashGate&) = delete;

    const std::shared_ptr<NativeReceiveHashGate>& gate() const { return m_gate; }
    void release() const { m_gate->release(); }
    NativeReceiveHashGate::Snapshot snapshot() const { return m_gate->snapshot(); }

private:
    std::shared_ptr<NativeReceiveHashGate> m_gate;
    std::shared_ptr<NativeReceiveHashGate> m_previous;
};

}
