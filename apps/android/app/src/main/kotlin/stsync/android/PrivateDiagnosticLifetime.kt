package stsync.android

import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/** One private invocation only. Cancellation before entry never starts or signals it. */
internal class PrivateDiagnosticLifetime(
    private val signal: (Boolean) -> Boolean,
    private val graceMs: Long = 2000,
) {
    private val lock = Any()
    private val ended = CountDownLatch(1)
    private var cancelled = false
    private var entered = false
    private var watcherStarted = false
    fun run(body: () -> Int): Int {
        synchronized(lock) {
            check(!cancelled && !entered) { "Private runtime cancelled or already entered" }
            entered = true
        }
        try { return body() } finally { ended.countDown() }
    }
    fun cancel() {
        synchronized(lock) {
            cancelled = true
            if (!entered || watcherStarted) return
            watcherStarted = true
        }
        Thread({
            val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(graceMs)
            // The native guard, not this Java ownership flag, decides whether a
            // real private run has entered. It cannot signal ordinary/tool runs.
            var gracefulSent = false
            while (!ended.await(25, TimeUnit.MILLISECONDS)) {
                val force = System.nanoTime() >= deadline
                if (force) { if (signal(true)) return@Thread }
                else if (!gracefulSent) gracefulSent = signal(false)
            }
        }, "diagnostic-private-termination").start()
    }
    fun awaitEnded(timeoutMs: Long) = ended.await(timeoutMs, TimeUnit.MILLISECONDS)
}
