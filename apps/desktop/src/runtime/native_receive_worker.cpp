#include "runtime/native_receive_worker.hpp"
#include "runtime/native_receive.hpp"
#include "stsync/protocol/frame.hpp"

#ifdef STSYNC_NATIVE_RECEIVE_TEST_GATE
#include "native_receive_hash_gate.hpp"
#endif

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

namespace stsync::desktop {
struct NativeReceiveWorker::Work {
    Request request;
    std::function<void()> changed;
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::atomic_bool cancelled{false};
#ifdef STSYNC_NATIVE_RECEIVE_TEST_GATE
    const std::shared_ptr<testing::NativeReceiveHashGate> hash_gate{testing::native_receive_hash_gate};
#endif
    Snapshot state;
    QByteArray chunk;
    bool finish_requested{false};
    std::thread thread;

    explicit Work(Request value, std::function<void()> notify)
        : request(std::move(value)), changed(std::move(notify)) {
        state.generation = request.generation;
        state.total_bytes = request.entry.size_bytes;
    }
    void run() {
        // Declared in this scope so all resources are released before drained.
        {
            NativeReceive receive;
            QString error;
            const auto stop = [this] { return cancelled.load(std::memory_order_acquire); };
            const auto progress = [this](quint64 bytes, quint64 total) {
                {
                    std::lock_guard lock(mutex);
                    state.checked_bytes = bytes;
                    state.total_bytes = total;
                }
#ifdef STSYNC_NATIVE_RECEIVE_TEST_GATE
                if (hash_gate) hash_gate->after_progress(bytes, total);
#endif
            };
            const bool prepared = receive.begin(request.space, request.peer, request.mapping,
                request.root, request.entry, &error, stop, progress);
            {
                std::lock_guard lock(mutex);
                state.id = receive.id(); state.path = receive.path(); state.bytes = receive.bytes();
                state.error = error;
                state.phase = stop() ? Phase::Cancelled : !prepared ? Phase::Failed :
                    receive.complete() ? Phase::Complete : Phase::Ready;
            }
            if (changed) changed();
            if (prepared && !receive.complete()) {
                for (;;) {
                    QByteArray bytes;
                    bool ending = false;
                    {
                        std::unique_lock lock(mutex);
                        wake.wait(lock, [&] { return stop() || !chunk.isEmpty() || finish_requested; });
                        if (stop()) { state.phase = Phase::Cancelled; break; }
                        bytes = std::move(chunk);
                        ending = finish_requested;
                        finish_requested = false;
                    }
                    const bool ok = ending ? receive.finish(&error, stop) : receive.append(bytes, &error);
                    {
                        std::lock_guard lock(mutex);
                        state.bytes = receive.bytes(); state.error = error;
                        // A successful commit is a fact even if cancellation arrived
                        // during commit. The session still suppresses stale receipts.
                        state.phase = receive.complete() ? Phase::Complete : stop() ? Phase::Cancelled :
                            !ok ? Phase::Failed : Phase::Ready;
                        if (ok && !ending) ++state.written_chunks;
                        if (state.phase != Phase::Ready) break;
                    }
                    if (changed) changed();
                }
            }
        }
        {
            std::lock_guard lock(mutex);
            chunk.clear();
            state.drained = true;
        }
        if (changed) changed();
    }
};

NativeReceiveWorker::NativeReceiveWorker(Request request, std::function<void()> changed)
    : m_work(std::make_unique<Work>(std::move(request), std::move(changed))) {
    auto* const work = m_work.get();
    work->thread = std::thread([work] { work->run(); });
}
NativeReceiveWorker::~NativeReceiveWorker() {
    cancel();
    // Normal cancellation is polled to drained before destruction. This final
    // ownership fence must not detach a writer or release its lock early.
    if (m_work->thread.joinable()) m_work->thread.join();
}
NativeReceiveWorker::Snapshot NativeReceiveWorker::snapshot() const {
    std::lock_guard lock(m_work->mutex);
    return m_work->state;
}
bool NativeReceiveWorker::append(QByteArray bytes) {
    std::lock_guard lock(m_work->mutex);
    if (m_work->cancelled.load() || m_work->state.phase != Phase::Ready || bytes.isEmpty() ||
        static_cast<std::size_t>(bytes.size()) > protocol::kMaxFileChunkPayload) return false;
    m_work->state.phase = Phase::Writing;
    m_work->chunk = std::move(bytes);
    m_work->wake.notify_one();
    return true;
}
bool NativeReceiveWorker::finish() {
    std::lock_guard lock(m_work->mutex);
    if (m_work->cancelled.load() || m_work->state.phase != Phase::Ready) return false;
    m_work->state.phase = Phase::Finishing;
    m_work->finish_requested = true;
    m_work->wake.notify_one();
    return true;
}
void NativeReceiveWorker::cancel() {
    m_work->cancelled.store(true, std::memory_order_release);
#ifdef STSYNC_NATIVE_RECEIVE_TEST_GATE
    if (m_work->hash_gate) m_work->hash_gate->cancel();
#endif
    m_work->wake.notify_one();
}
}
