package stsync.android

import android.os.Looper
import androidx.test.core.app.ApplicationProvider
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.time.Duration

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[34], manifest=Config.NONE)
class PrivateDiagnosticOwnerTest {
    private class Driver(val event: (JSONObject) -> Unit): PrivateDiagnosticOwner.Transport {
        var starts=0; var stops=0; var releases=0; var begins=0
        override fun start() { starts++ }
        override fun requestStop() { stops++ }
        override fun release() { releases++ }
        override fun begin(page: String, timeoutMs: Int) { begins++ }
        override fun recheck() {}
        fun emit(kind: String) = event(JSONObject().put("kind", kind).put("productionEligible", false))
        fun login() = event(JSONObject().put("kind","diagnostic-login").put("productionEligible",false)
            .put("user","runtime-fixture").put("password","synthetic").put("url","http://127.0.0.1:18888/"))
    }
    @Test fun applicationOwnerIsStableAcrossContextReacquisition() {
        val context=ApplicationProvider.getApplicationContext<android.app.Application>()
        assertSame(PrivateDiagnosticOwner.forApplication(context),PrivateDiagnosticOwner.forApplication(context.applicationContext))
    }
    @Test fun viewReacquisitionDoesNotStartOrCancelSession() {
        lateinit var driver: Driver
        val owner=PrivateDiagnosticOwner({ Driver(it).also { d -> driver=d } })
        owner.start();driver.login()
        repeat(5) { assertTrue(owner.state.active);assertEquals("synthetic",owner.state.password) }
        assertEquals(1,driver.starts);assertEquals(0,driver.stops)
    }
    @Test fun stopWaitsForDeathAndTimeoutCannotClaimStopped() {
        lateinit var driver: Driver
        val owner=PrivateDiagnosticOwner({ Driver(it).also { d -> driver=d } },stopTimeoutMs=100)
        owner.start();driver.login();owner.stop()
        assertTrue(owner.state.active);assertTrue(owner.state.stopping);assertEquals("",owner.state.password)
        assertThrows(IllegalStateException::class.java){owner.start()}
        driver.emit("diagnostic-runtime-ended")
        assertTrue(owner.state.active);assertEquals(0,driver.releases)
        shadowOf(Looper.getMainLooper()).idleFor(Duration.ofMillis(101))
        assertTrue(owner.state.active);assertTrue(owner.state.status.contains("尚未确认"))
        driver.emit("diagnostic-service-ended")
        assertFalse(owner.state.active);assertEquals(1,driver.releases)
    }
    @Test fun failureIsNotExitAndLateLoginCannotReviveStopping() {
        lateinit var driver: Driver
        val owner=PrivateDiagnosticOwner({ Driver(it).also { d -> driver=d } })
        owner.start();driver.emit("diagnostic-failed");driver.emit("diagnostic-failed");driver.login()
        assertEquals(1,driver.stops)
        assertTrue(owner.state.stopping);assertTrue(owner.state.active);assertEquals("",owner.state.url)
        driver.emit("diagnostic-service-ended");assertFalse(owner.state.active)
    }
    @Test fun oldTransportCallbacksCannotChangeNewSession() {
        val drivers=mutableListOf<Driver>()
        val owner=PrivateDiagnosticOwner({ Driver(it).also(drivers::add) })
        owner.start();drivers[0].emit("diagnostic-service-ended");owner.start()
        drivers[0].login();drivers[0].emit("diagnostic-service-ended")
        assertTrue(owner.state.active);assertEquals("",owner.state.password);assertEquals(1,drivers[1].starts)
    }
    @Test fun factoryFailureDoesNotCrashOrClaimServiceStopped() {
        val owner=PrivateDiagnosticOwner({ throw IllegalStateException("factory-failed") })
        owner.start()
        assertTrue(owner.state.active);assertTrue(owner.state.stopping)
        assertThrows(IllegalStateException::class.java){owner.start()}
    }
    @Test fun productionClaimCannotTerminateOrGrantState() {
        lateinit var driver: Driver
        val owner=PrivateDiagnosticOwner({ Driver(it).also { d -> driver=d } });owner.start()
        driver.event(JSONObject().put("kind","diagnostic-service-ended").put("productionEligible",true))
        assertTrue(owner.state.active)
    }
}
