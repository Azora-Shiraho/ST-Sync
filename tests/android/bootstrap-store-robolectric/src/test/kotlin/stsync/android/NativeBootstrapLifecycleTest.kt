package stsync.android

import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.SQLiteMode
import java.io.File

// Real NativeNode and Session lifecycle wiring with injected session state and
// fake socket I/O. This does not exercise authentication, TLS, NSD, or JNI.
// The production bootstrap release gate remains false.
private class NativeLifecycleSocket(private val flushBarrier: AuthorityRendezvous? = null) : javax.net.ssl.SSLSocket() {
    val flushed = java.util.concurrent.atomic.AtomicBoolean(false)
    val socketClosed = java.util.concurrent.atomic.AtomicBoolean(false)
    private val sink = object : java.io.OutputStream() {
        override fun write(value: Int) = Unit
        override fun flush() { flushed.set(true); flushBarrier?.hold() }
    }
    override fun getInputStream(): java.io.InputStream = java.io.ByteArrayInputStream(byteArrayOf())
    override fun getOutputStream(): java.io.OutputStream = sink
    override fun close() { socketClosed.set(true) }
    override fun isClosed(): Boolean = socketClosed.get()
    override fun getSupportedCipherSuites(): Array<String> = emptyArray()
    override fun getEnabledCipherSuites(): Array<String> = emptyArray()
    override fun setEnabledCipherSuites(suites: Array<out String>?) = Unit
    override fun getSupportedProtocols(): Array<String> = emptyArray()
    override fun getEnabledProtocols(): Array<String> = emptyArray()
    override fun setEnabledProtocols(protocols: Array<out String>?) = Unit
    override fun getSession(): javax.net.ssl.SSLSession = error("Authentication is outside this lifecycle probe")
    override fun addHandshakeCompletedListener(listener: javax.net.ssl.HandshakeCompletedListener?) = Unit
    override fun removeHandshakeCompletedListener(listener: javax.net.ssl.HandshakeCompletedListener?) = Unit
    override fun startHandshake(): Unit = error("Authentication is outside this lifecycle probe")
    override fun setUseClientMode(mode: Boolean) = Unit
    override fun getUseClientMode(): Boolean = false
    override fun setNeedClientAuth(need: Boolean) = Unit
    override fun getNeedClientAuth(): Boolean = false
    override fun setWantClientAuth(want: Boolean) = Unit
    override fun getWantClientAuth(): Boolean = false
    override fun setEnableSessionCreation(flag: Boolean) = Unit
    override fun getEnableSessionCreation(): Boolean = false
}

private class LifecycleCertificate : java.security.cert.X509Certificate() {
    override fun checkValidity() = Unit
    override fun checkValidity(date: java.util.Date?) = Unit
    override fun getVersion() = 3
    override fun getSerialNumber(): java.math.BigInteger = java.math.BigInteger.ONE
    override fun getIssuerDN(): java.security.Principal = javax.security.auth.x500.X500Principal("CN=Lifecycle fixture")
    override fun getSubjectDN(): java.security.Principal = issuerDN
    override fun getNotBefore() = java.util.Date(0)
    override fun getNotAfter() = java.util.Date(Long.MAX_VALUE)
    override fun getTBSCertificate() = byteArrayOf()
    override fun getSignature() = byteArrayOf()
    override fun getSigAlgName() = "NONE"
    override fun getSigAlgOID() = "0.0"
    override fun getSigAlgParams() = byteArrayOf()
    override fun getIssuerUniqueID(): BooleanArray? = null
    override fun getSubjectUniqueID(): BooleanArray? = null
    override fun getKeyUsage(): BooleanArray? = null
    override fun getBasicConstraints() = -1
    override fun getEncoded() = byteArrayOf()
    override fun verify(key: java.security.PublicKey?): Unit = error("No TLS authentication in lifecycle probe")
    override fun verify(key: java.security.PublicKey?, provider: String?): Unit = error("No TLS authentication in lifecycle probe")
    override fun getPublicKey(): java.security.PublicKey = error("No TLS authentication in lifecycle probe")
    override fun toString() = "Unused lifecycle fixture certificate"
    override fun getCriticalExtensionOIDs(): MutableSet<String>? = null
    override fun getNonCriticalExtensionOIDs(): MutableSet<String>? = null
    override fun getExtensionValue(oid: String?): ByteArray? = null
    override fun hasUnsupportedCriticalExtension() = false
}

private enum class NativeLifecyclePath { SESSION_CLOSE, NODE_CLOSE, REVOKE }

/** Only lifecycle state is injected; production close/revoke bodies execute unchanged. */
private class NativeLifecycleFixture(fixture: AuthorityReceiverFixture, flushBarrier: AuthorityRendezvous? = null) : AutoCloseable {
    val node = NativeNode(fixture.context)
    val socket = NativeLifecycleSocket(flushBarrier)
    private val prefs = fixture.context.getSharedPreferences("native-pairs", android.content.Context.MODE_PRIVATE)
    private val session: java.io.Closeable
    init {
        // NativeNode constructs its own disabled receiver. Stop and join that
        // worker before replacing it, so the probe cannot leak it or its store.
        val original = node.bootstrap
        original.shutdown()
        val worker = field(InstanceBootstrapReceiver::class.java, "worker").get(original) as Thread
        worker.join(10000); assertFalse("Original node receiver leaked", worker.isAlive)
        field(NativeNode::class.java, "bootstrap").set(node, fixture.receiver)
        val sessionType = NativeNode::class.java.declaredClasses.single { it.simpleName == "Session" }
        val constructor = sessionType.getDeclaredConstructor(NativeNode::class.java, javax.net.ssl.SSLSocket::class.java,
            java.security.cert.X509Certificate::class.java, String::class.java).apply { isAccessible = true }
        session = constructor.newInstance(node, socket, LifecycleCertificate(), "fixture-own-id") as java.io.Closeable
        field(sessionType, "peerId").set(session, "peer")
        field(sessionType, "peerPin").set(session, "fixture-pin")
        field(sessionType, "peerCapabilities").set(session, setOf(BootstrapProtocol.CAPABILITY))
        field(sessionType, "bootstrapConnection").set(session, fixture.connection)
        field(NativeNode::class.java, "session").set(node, session)
        assertTrue(prefs.edit().putString("peer", "fixture-pin").commit())
        assertFalse(BootstrapProtocol.RELEASE_ENABLED)
    }
    private fun field(type: Class<*>, name: String) = type.getDeclaredField(name).apply { isAccessible = true }
    fun revoke(path: NativeLifecyclePath) = when (path) {
        NativeLifecyclePath.SESSION_CLOSE -> session.close()
        NativeLifecyclePath.NODE_CLOSE -> node.close()
        NativeLifecyclePath.REVOKE -> node.revoke("peer")
    }
    fun assertPairRemoved() = assertFalse("Real revoke must remove the stored pairing", prefs.contains("peer"))
    fun rejectMintFromClosedSession() {
        field(session.javaClass, "closed").setBoolean(session, true)
        assertLoopRejectsWithoutMint()
    }
    fun rejectMintFromReplacedSession() {
        val constructor = session.javaClass.getDeclaredConstructor(NativeNode::class.java, javax.net.ssl.SSLSocket::class.java,
            java.security.cert.X509Certificate::class.java, String::class.java).apply { isAccessible = true }
        val replacement = constructor.newInstance(node, NativeLifecycleSocket(), LifecycleCertificate(), "replacement-own-id")
        field(NativeNode::class.java, "session").set(node, replacement)
        assertLoopRejectsWithoutMint()
    }
    fun rejectMintAfterPairingPinChanges() {
        assertTrue(prefs.edit().putString("peer", "replacement-fixture-pin").commit())
        assertLoopRejectsWithoutMint()
    }
    fun allowMintForCurrentFixtureSession() {
        socket.close() // Exercise attachment without entering network frame parsing.
        val authority = field(InstanceBootstrapReceiver::class.java, "authority").get(node.bootstrap)
        val generation = field(BootstrapAuthority::class.java, "generation")
        val before = generation.getLong(authority)
        session.javaClass.getDeclaredMethod("loop").apply { isAccessible = true }.invoke(session)
        assertEquals("Valid injected session must reach the real attachment", before + 1, generation.getLong(authority))
        assertTrue(node.bootstrap.awaitIdle())
        assertFalse("Closed fixture socket must trigger matching detach", node.bootstrap.stateFlow.value.available)
    }
    private fun assertLoopRejectsWithoutMint() {
        // If the mint guard is removed, a closed fake socket avoids readFrame,
        // so this negative control fails on generation rather than missing JNI.
        socket.close()
        val authority = field(InstanceBootstrapReceiver::class.java, "authority").get(node.bootstrap)
        val generation = field(BootstrapAuthority::class.java, "generation")
        val before = generation.getLong(authority)
        val method = session.javaClass.getDeclaredMethod("loop").apply { isAccessible = true }
        val failure = runCatching { method.invoke(session) }.exceptionOrNull()
        assertEquals("Rejected session must not mint a new bootstrap connection", before, generation.getLong(authority))
        assertTrue("Real loop must reject the invalid session before attachment: $failure",
            failure is java.lang.reflect.InvocationTargetException && failure.targetException is IllegalArgumentException)
    }
    override fun close() {
        node.release()
        val worker = field(NativePush::class.java, "worker").get(node.push) as Thread
        worker.join(10000); assertFalse("NativePush worker leaked", worker.isAlive)
    }
}

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
@SQLiteMode(SQLiteMode.Mode.NATIVE)
class NativeBootstrapLifecycleTest {
    @Test fun validInjectedCurrentSessionReachesMintWithoutNetworkOrAuthentication() {
        AuthorityReceiverFixture().use { fixture ->
            NativeLifecycleFixture(fixture).use { it.allowMintForCurrentFixtureSession() }
        }
    }
    @Test fun closedSessionCannotMintBootstrapConnection() {
        AuthorityReceiverFixture().use { fixture ->
            NativeLifecycleFixture(fixture).use { it.rejectMintFromClosedSession() }
        }
    }
    @Test fun replacedSessionCannotMintBootstrapConnection() {
        AuthorityReceiverFixture().use { fixture ->
            NativeLifecycleFixture(fixture).use { it.rejectMintFromReplacedSession() }
        }
    }
    @Test fun changedPairingPinPreventsSessionFromMintingBootstrapConnection() {
        AuthorityReceiverFixture().use { fixture ->
            NativeLifecycleFixture(fixture).use { it.rejectMintAfterPairingPinChanges() }
        }
    }

    private fun closeBeforeT2(path: NativeLifecyclePath) {
        AuthorityReceiverFixture().use { fixture ->
            fixture.allFiles()
            val afterT1 = fixture.barrier()
            val flush = fixture.barrier()
            fixture.afterFinish = { afterT1.hold() }
            NativeLifecycleFixture(fixture, flush).use { native ->
                fixture.complete(); afterT1.awaitEntered()
                val closing = AuthorityCall { native.revoke(path) }
                try {
                    flush.awaitEntered() // Real Session.close has reached socket I/O.
                    assertTrue(native.socket.flushed.get()); assertFalse(native.socket.socketClosed.get())
                    afterT1.release(); fixture.phase("completion_pending"); fixture.candidate()
                    assertEquals(0, fixture.authorizations.get())
                } finally { flush.release(); afterT1.release() }
                closing.await(); assertTrue(native.socket.socketClosed.get())
                if (path == NativeLifecyclePath.REVOKE) native.assertPairRemoved()
            }
            fixture.reopen(); fixture.candidate()
        }
    }
    @Test fun sessionCloseInvalidatesBeforeBlockingSocketFlush() = closeBeforeT2(NativeLifecyclePath.SESSION_CLOSE)
    @Test fun nodeCloseInvalidatesBeforeBlockingSocketFlush() = closeBeforeT2(NativeLifecyclePath.NODE_CLOSE)
    @Test fun nodeRevokeInvalidatesBeforeBlockingSocketFlush() = closeBeforeT2(NativeLifecyclePath.REVOKE)

    private fun closeAfterT2(path: NativeLifecyclePath) {
        AuthorityReceiverFixture().use { fixture ->
            fixture.allFiles()
            val fence = fixture.barrier()
            fixture.afterAuthorized = { fence.hold() }
            NativeLifecycleFixture(fixture).use { native ->
                fixture.complete(); fence.awaitEntered()
                assertEquals(1L, fixture.permitCount())
                val closing = AuthorityCall { native.revoke(path) }
                try {
                    fence.assertMonitorBlocks(closing.thread); closing.assertPending()
                    assertFalse("Socket I/O must follow authority invalidation", native.socket.flushed.get())
                } finally { fence.release() }
                closing.await(); fixture.successful()
                assertTrue(native.socket.flushed.get()); assertTrue(native.socket.socketClosed.get())
                if (path == NativeLifecyclePath.REVOKE) native.assertPairRemoved()
            }
            fixture.reopen()
            assertEquals("ready_for_import", fixture.store.job(fixture.id)!!.state)
            assertEquals(1L, fixture.permitCount())
            fixture.store.materializeVerified(fixture.id, File(fixture.context.filesDir, "native-close-export"))
        }
    }
    @Test fun sessionCloseWaitsForRealCommittedT2AndReadback() = closeAfterT2(NativeLifecyclePath.SESSION_CLOSE)
    @Test fun nodeCloseWaitsForRealCommittedT2AndReadback() = closeAfterT2(NativeLifecyclePath.NODE_CLOSE)
    @Test fun nodeRevokeWaitsForRealCommittedT2AndReadback() = closeAfterT2(NativeLifecyclePath.REVOKE)

    @Test fun nodeRevokeDoesNotWaitForFullReceiverQueueBeforeClosingSocket() {
        AuthorityReceiverFixture().use { fixture ->
            val request = fixture.receiving()
            val ack = fixture.barrier()
            fixture.transport.beforeSend = { if (it.op == "file_ack") ack.hold() }
            NativeLifecycleFixture(fixture).use { native ->
                fixture.chunk(request, fixture.payloads[0].copyOfRange(0, 3)); ack.awaitEntered()
                val rejected = List(8) { fixture.startQueued() }
                val closing = AuthorityCall { native.revoke(NativeLifecyclePath.REVOKE) }
                try {
                    closing.await()
                    assertTrue(native.socket.socketClosed.get()); native.assertPairRemoved()
                } finally { ack.release() }
                fixture.phase("interrupted")
                assertFalse(fixture.receiver.isActive()); assertFalse(fixture.receiver.ownsStream(request.bootstrap.getInt("stream_id")))
                assertEquals("interrupted", fixture.store.job(fixture.id)!!.state)
                rejected.forEach { assertNull(fixture.store.job(it)) }
            }
        }
    }
}
