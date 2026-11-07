#include "native_receive_hash_gate.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

#define CHECK(condition) do { if (!(condition)) throw std::runtime_error("Hash gate test failed: " #condition); } while (false)

using namespace stsync::desktop::testing;
using namespace std::chrono_literals;

template <class Predicate>
static void wait_until(Predicate predicate) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    CHECK(predicate());
}

// Assertion failures on the test thread always cancel before joining.
class GateWorker {
public:
    explicit GateWorker(std::shared_ptr<NativeReceiveHashGate> gate)
        : m_gate(std::move(gate)), m_thread([this] {
            m_gate->after_progress(1, 4);
            m_returned.store(true, std::memory_order_release);
        }) {}
    ~GateWorker() {
        m_gate->cancel();
        if (m_thread.joinable()) m_thread.join();
    }
    bool returned() const { return m_returned.load(std::memory_order_acquire); }
private:
    std::shared_ptr<NativeReceiveHashGate> m_gate;
    std::atomic_bool m_returned{false};
    std::thread m_thread;
};

static void test_only_partial_progress_blocks() {
    auto gate = std::make_shared<NativeReceiveHashGate>();
    gate->after_progress(0, 4);
    gate->after_progress(4, 4);
    gate->after_progress(5, 4);
    CHECK(!gate->snapshot().reached);
    GateWorker worker(gate);
    wait_until([&] { return gate->snapshot().reached; });
    CHECK(gate->snapshot().checked_bytes == 1 && gate->snapshot().total_bytes == 4);
    std::this_thread::sleep_for(5ms);
    CHECK(!worker.returned());
    gate->release();
    wait_until([&] { return worker.returned(); });
    // Later progress never rearms a one-shot gate.
    gate->after_progress(2, 4);
    CHECK(gate->snapshot().checked_bytes == 1 && gate->snapshot().released);
}

static void test_cancellation_without_release() {
    auto gate = std::make_shared<NativeReceiveHashGate>();
    GateWorker worker(gate);
    wait_until([&] { return gate->snapshot().reached; });
    gate->cancel();
    wait_until([&] { return worker.returned(); });
    CHECK(gate->snapshot().cancelled && !gate->snapshot().released);
}

static void test_cancel_or_release_before_arrival() {
    NativeReceiveHashGate cancelled;
    cancelled.cancel();
    cancelled.after_progress(1, 4);
    CHECK(cancelled.snapshot().cancelled && !cancelled.snapshot().reached);
    NativeReceiveHashGate released;
    released.release();
    released.after_progress(1, 4);
    CHECK(released.snapshot().released && !released.snapshot().reached);
}

static void test_worker_teardown_before_scope() {
    ScopedNativeReceiveHashGate scope;
    auto worker = std::make_unique<GateWorker>(native_receive_hash_gate);
    wait_until([&] { return scope.snapshot().reached; });
    worker.reset();
    CHECK(scope.snapshot().cancelled && !scope.snapshot().released);
}

static void test_exception_releases_before_worker_teardown() {
    std::unique_ptr<GateWorker> worker;
    std::shared_ptr<NativeReceiveHashGate> captured;
    struct ExpectedException {};
    try {
        ScopedNativeReceiveHashGate scope;
        captured = native_receive_hash_gate;
        worker = std::make_unique<GateWorker>(captured);
        wait_until([&] { return scope.snapshot().reached; });
        throw ExpectedException{};
    } catch (const ExpectedException&) {
    }
    CHECK(!native_receive_hash_gate && captured->snapshot().released);
    wait_until([&] { return worker->returned(); });
}

static void test_nested_bindings_remain_worker_local() {
    CHECK(!native_receive_hash_gate);
    ScopedNativeReceiveHashGate outer;
    GateWorker first(native_receive_hash_gate);
    wait_until([&] { return outer.snapshot().reached; });
    {
        ScopedNativeReceiveHashGate inner;
        CHECK(native_receive_hash_gate == inner.gate() && inner.gate() != outer.gate());
        GateWorker second(native_receive_hash_gate);
        wait_until([&] { return inner.snapshot().reached; });
        inner.release();
        wait_until([&] { return second.returned(); });
        CHECK(!first.returned());
    }
    CHECK(native_receive_hash_gate == outer.gate());
    CHECK(!outer.snapshot().released && !outer.snapshot().cancelled && !first.returned());
    outer.release();
    wait_until([&] { return first.returned(); });
}

static void test_binding_is_thread_local() {
    ScopedNativeReceiveHashGate scope;
    bool unbound = false;
    std::thread other([&] { unbound = !native_receive_hash_gate; });
    other.join();
    CHECK(unbound && native_receive_hash_gate == scope.gate());
}

int main() {
    try {
        for (int repetition = 0; repetition < 50; ++repetition) {
            test_only_partial_progress_blocks();
            test_cancellation_without_release();
            test_cancel_or_release_before_arrival();
            test_worker_teardown_before_scope();
            test_exception_releases_before_worker_teardown();
            test_nested_bindings_remain_worker_local();
            test_binding_is_thread_local();
            CHECK(!native_receive_hash_gate);
        }
        std::cout << "PASS 7 hash gate regressions x 50 repetitions (350 cases)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
