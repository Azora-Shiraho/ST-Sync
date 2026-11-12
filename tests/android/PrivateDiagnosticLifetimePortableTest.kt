package stsync.android

import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import org.json.JSONObject

private class BlockingRuntime : PrivateDiagnosticSession.Runtime {
    val reading = CountDownLatch(1)
    val closed = CountDownLatch(1)
    @Volatile var readFails = false
    override fun state() = if (closed.count == 0L) 3 else 2
    override fun read(): JSONObject? {
        reading.countDown()
        if (readFails) error("injected read failure")
        closed.await(2, TimeUnit.SECONDS)
        return null
    }
    override fun send(value: JSONObject) = false
    override fun close() { closed.countDown() }
}
private fun scenario(reason: String, failRead: Boolean, ignoreGraceful: Boolean) {
    val runtime = BlockingRuntime(); runtime.readFails = failRead
    val running = CountDownLatch(1); val stopped = CountDownLatch(1)
    val signals = AtomicInteger(); val forced = AtomicInteger()
    val lifetime = PrivateDiagnosticLifetime(signal = { force ->
        signals.incrementAndGet()
        if (force) forced.incrementAndGet()
        if (force || !ignoreGraceful) stopped.countDown()
        true
    }, graceMs = 100)
    val session = PrivateDiagnosticSession(runtime, lifetime::cancel) {}
    val runner = Thread { lifetime.run { running.countDown(); stopped.await(); 1 } }
    runner.start(); check(running.await(1, TimeUnit.SECONDS))
    val reader = Thread { session.readLoop() }; reader.start()
    check(runtime.reading.await(1, TimeUnit.SECONDS))
    if (!failRead) session.cancel(reason)
    runner.join(1500); reader.join(1500)
    check(!runner.isAlive && !reader.isAlive) { "Both threads must terminate: $reason" }
    check(lifetime.awaitEnded(50)); check(session.state() == "failed")
    check(signals.get() >= 1)
    check(forced.get() == if (ignoreGraceful) 1 else 0)
    println("PASS $reason: reader and runner joined; forced=${forced.get()}")
}
fun main() {
    var signals = 0
    val early = PrivateDiagnosticLifetime({ signals++; true }, 10)
    early.cancel()
    check(runCatching { early.run { error("must not enter") } }.isFailure)
    Thread.sleep(50); check(signals == 0)
    println("PASS cancellation before private entry: no run and no signals")
    scenario("explicit-cancel", false, false)
    scenario("reader-failure", true, false)
    scenario("invalid-command", false, false)
    scenario("caller-disconnected", false, false)
    scenario("force-after-grace", false, true)
    val done = PrivateDiagnosticLifetime({ error("must not signal completed run") }, 10)
    check(done.run { 0 } == 0); done.cancel(); Thread.sleep(50)
    println("PASS returned invocation: no late signal")
    val raceSignals = AtomicInteger()
    repeat(100) {
        val stopped = CountDownLatch(1)
        val life = PrivateDiagnosticLifetime({ stopped.countDown(); raceSignals.incrementAndGet(); true }, 20)
        val runner = Thread { runCatching { life.run { stopped.await(); 0 } } }
        runner.start(); life.cancel(); runner.join(1000); check(!runner.isAlive)
    }
    println("PASS 100 start/cancel races: no retained runner")
}
