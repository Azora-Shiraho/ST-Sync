package stsync.android
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[34], manifest=Config.NONE)
class PrivateDiagnosticSessionTest {
    class Runtime: PrivateDiagnosticSession.Runtime {
        var closed=false; var ready=2; val sent=mutableListOf<JSONObject>()
        override fun state()=ready
        override fun read():JSONObject?=null
        override fun send(value:JSONObject):Boolean { sent.add(value);return true }
        override fun close(){closed=true;ready=3}
    }
    private val page="a".repeat(43)
    private fun login()=JSONObject().put("kind","diagnostic-login").put("user","runtime-fixture").put("password","x".repeat(32)).put("url","http://127.0.0.1:18888/").put("productionEligible",false)
    private fun ready()=JSONObject().put("kind","private-page-ready").put("user","runtime-fixture").put("page",page).put("productionEligible",false)
    @Test fun uidBoundary(){assertTrue(PrivateDiagnosticController.trustedUid(android.os.Process.myUid()));assertFalse(PrivateDiagnosticController.trustedUid(android.os.Process.myUid()+1))}
    @Test fun rejectsUnadvertisedPage(){val r=Runtime();val s=PrivateDiagnosticSession(r){};s.receive(login());assertThrows(IllegalArgumentException::class.java){s.begin(page,1000)};assertTrue(r.sent.isEmpty())}
    @Test fun rejectsProductionClaim(){val s=PrivateDiagnosticSession(Runtime()){};assertThrows(IllegalArgumentException::class.java){s.receive(login().put("productionEligible",true))}}
    @Test fun rejectsUnknownFields(){val s=PrivateDiagnosticSession(Runtime()){};assertThrows(IllegalArgumentException::class.java){s.receive(login().put("cmd","x"))}}
    @Test fun rejectsRemoteLogin(){val s=PrivateDiagnosticSession(Runtime()){};assertThrows(IllegalArgumentException::class.java){s.receive(login().put("url","http://example.com/"))}}
    @Test fun beginUsesOnlyAdvertisedPage(){val r=Runtime();val s=PrivateDiagnosticSession(r){};s.receive(login());s.receive(ready());s.begin(page,1000);assertEquals("begin-scoped",r.sent.single().getString("kind"));assertEquals(page,r.sent.single().getString("page"));assertThrows(IllegalArgumentException::class.java){s.begin(page,1000)}}
    @Test fun failureClosesAndNeverClaims(){val r=Runtime();val events=mutableListOf<JSONObject>();val s=PrivateDiagnosticSession(r){events.add(it)};s.receive(JSONObject().put("kind","diagnostic-failed").put("reason","isolated-startup-failed").put("productionEligible",false));assertTrue(r.closed);assertEquals("failed",s.state());assertFalse(events.single().getBoolean("exportReady"))}
    @Test fun cancellationIsIdempotent(){val r=Runtime();val events=mutableListOf<JSONObject>();val s=PrivateDiagnosticSession(r){events.add(it)};s.cancel();s.cancel();assertEquals(1,events.size);assertTrue(r.closed);assertThrows(IllegalStateException::class.java){s.checkActive()}}
    @Test fun closedBeforeReadyFails(){val r=Runtime();r.ready=3;val s=PrivateDiagnosticSession(r){};s.readLoop(1);assertTrue(r.closed);assertEquals("failed",s.state())}
    @Test fun currentFalseRevokes(){val r=Runtime();val s=PrivateDiagnosticSession(r){};s.receive(login());s.receive(ready());s.begin(page,1000);val id=r.sent.single().getString("job")
        s.receive(JSONObject().put("kind","private-command-started").put("job",id).put("productionEligible",false))
        s.receive(JSONObject().put("kind","private-command-claimed").put("job",id).put("observation","at-send-only").put("deadline",System.currentTimeMillis()+1000).put("productionEligible",false).put("fullStateComplete",false).put("exportReady",false))
        s.receive(JSONObject().put("kind","private-command-observation").put("job",id).put("observation","at-send-only").put("current",false).put("productionEligible",false).put("fullStateComplete",false).put("exportReady",false));assertTrue(r.closed);assertEquals("failed",s.state())
    }
}
