package stsync.android

import android.content.Context
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.Uri
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Log
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import org.json.JSONObject
import stsync.bridge.StsyncBridge
import java.io.DataInputStream
import java.io.DataOutputStream
import java.math.BigInteger
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.cert.X509Certificate
import java.util.Date
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket
import javax.net.ssl.TrustManager
import javax.net.ssl.X509TrustManager
import javax.security.auth.x500.X500Principal

// Foreground authenticated connections and scoped file reads. No deployment APIs.
class NativeNode(private val context: Context) : AutoCloseable {
    data class Status(val detail: String = "连接已暂停", val fingerprint: String = "",
                      val port: Int = 0, val pendingPeer: String = "", val peers: List<String> = emptyList(),
                      val confirmationCode: String = "", val pendingName: String = "电脑",
                      val connectedPeer: String = "", val sharesRevision: Int = 0)
    private val prefs = context.getSharedPreferences("native-pairs", Context.MODE_PRIVATE)
    private val shares = NativeShares(context)
    fun sharedName(peer: String): String = shares.grant(peer)?.name ?: "尚未选择"
    @Synchronized fun shareFolder(peer: String, uri: Uri) {
        require(prefs.contains(peer))
        shares.allow(peer, uri)
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }
    @Synchronized fun removeShare(peer: String) {
        shares.remove(peer)
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }
    private val names = context.getSharedPreferences("native-peer-names", Context.MODE_PRIVATE)
    fun peerName(id: String): String = names.getString(id, "已保存的电脑") ?: "已保存的电脑"
    private val state = MutableStateFlow(Status(peers = prefs.all.keys.sorted()))
    val status = state.asStateFlow()
    @Volatile private var server: SSLServerSocket? = null
    @Volatile private var connection: SSLSocket? = null
    @Volatile private var approval: CountDownLatch? = null
    @Volatile private var accepted = false
    @Volatile private var started = false
    @Volatile private var stopped = false
    private var registration: NsdManager.RegistrationListener? = null
    private val nsd = context.getSystemService(NsdManager::class.java)
    private val connectivity = context.getSystemService(ConnectivityManager::class.java)
    private var networkCallback: ConnectivityManager.NetworkCallback? = null

    @Synchronized fun start() {
        if (started) return
        started = true
        stopped = false
        Thread({
            try {
                StsyncBridge.load()
                val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
                val alias = "stsync-native-v1"
                if (!store.containsAlias(alias)) {
                    val generator = KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_RSA, "AndroidKeyStore")
                    generator.initialize(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_DECRYPT)
                        .setKeySize(2048)
                        .setDigests(KeyProperties.DIGEST_NONE, KeyProperties.DIGEST_SHA256,
                            KeyProperties.DIGEST_SHA384, KeyProperties.DIGEST_SHA512)
                        .setSignaturePaddings(KeyProperties.SIGNATURE_PADDING_RSA_PKCS1, KeyProperties.SIGNATURE_PADDING_RSA_PSS)
                        // Conscrypt performs the TLS 1.3 PSS encoding before its
                        // Keystore raw RSA upcall; that operation needs NoPadding.
                        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE,
                            KeyProperties.ENCRYPTION_PADDING_RSA_PKCS1)
                        .setCertificateSubject(X500Principal("CN=ST-Sync Android"))
                        .setCertificateSerialNumber(BigInteger.ONE)
                        .setCertificateNotBefore(Date(System.currentTimeMillis() - 60000))
                        .setCertificateNotAfter(Date(System.currentTimeMillis() + TimeUnit.DAYS.toMillis(3650)))
                        .build())
                    generator.generateKeyPair()
                }
                val certificate = store.getCertificate(alias) as X509Certificate
                val managers = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm()).apply { init(store, null) }
                // Unknown peers reach identity confirmation only; no operation is
                // authorized until the user confirms the exact certificate pin.
                val trust = object : X509TrustManager {
                    override fun getAcceptedIssuers(): Array<X509Certificate> = emptyArray()
                    override fun checkClientTrusted(chain: Array<X509Certificate>, authType: String) {
                        require(chain.isNotEmpty())
                        chain[0].checkValidity()
                    }
                    override fun checkServerTrusted(chain: Array<X509Certificate>, authType: String) =
                        checkClientTrusted(chain, authType)
                }
                val tls = SSLContext.getInstance("TLS").apply { init(managers.keyManagers, arrayOf<TrustManager>(trust), null) }
                val listener = tls.serverSocketFactory.createServerSocket(0) as SSLServerSocket
                listener.enabledProtocols = listener.supportedProtocols.filter { it == "TLSv1.2" || it == "TLSv1.3" }.toTypedArray()
                listener.needClientAuth = true
                synchronized(this) {
                    if (stopped) { listener.close(); return@Thread }
                    server = listener
                }
                val base = Status("请在电脑上选择这部手机", digest(certificate.encoded),
                    listener.localPort, peers = prefs.all.keys.sorted())
                state.value = base
                watchNetwork()
                publish(listener.localPort)
                while (!listener.isClosed) {
                    val socket = listener.accept() as SSLSocket
                    connection = socket
                    try { socket.use { handle(it, certificate, base) } }
                    catch (error: Exception) {
                        Log.w("STSYNC-NATIVE", "Native session failed", error)
                        if (!listener.isClosed) state.value = base.copy(detail = "连接已断开，正在等待电脑重新连接",
                            peers = prefs.all.keys.sorted())
                    }
                    finally { connection = null; approval = null }
                }
            } catch (error: Exception) {
                synchronized(this) {
                    // Closing accept() is expected after pause or revocation.
                    // Preserve that user action instead of reporting a failure.
                    if (!stopped) {
                        Log.e("STSYNC-NATIVE", "Native node startup failed", error)
                        close()
                        state.value = state.value.copy(detail = "暂时无法准备连接，请点击“允许电脑连接”重试", pendingPeer = "")
                    }
                }
            } finally {
                synchronized(this) {
                    if (!stopped) close()
                    started = false
                }
            }
        }, "stsync-native-node").start()
    }

    @Synchronized fun confirm(allow: Boolean, expectedPeer: String = state.value.pendingPeer,
                             expectedCode: String = state.value.confirmationCode) {
        if (expectedPeer.isEmpty() || state.value.pendingPeer != expectedPeer ||
            state.value.confirmationCode != expectedCode) return
        accepted = allow; approval?.countDown()
    }

    @Synchronized fun revoke(peerId: String) {
        // Stop the active session before dropping trust. No in-flight handler
        // may persist a new receipt after the revocation has completed.
        close()
        if (prefs.edit().remove(peerId).commit()) {
            runCatching { shares.remove(peerId) }.onFailure { Log.w("STSYNC-NATIVE", "Grant cleanup failed after revocation", it) }
            names.edit().remove(peerId).apply()
            state.value = state.value.copy(detail = "设备已移除，再次连接需要重新允许",
                peers = prefs.all.keys.sorted())
        }
    }

    @Synchronized fun resetUnpairedIdentity() {
        // Explicit maintenance for this foreground validation node only.
        if (started || prefs.all.isNotEmpty()) return
        KeyStore.getInstance("AndroidKeyStore").apply { load(null); deleteEntry("stsync-native-v1") }
        state.value = Status(detail = "验证身份已清除，下次启动生成新身份")
    }

    private fun handle(socket: SSLSocket, own: X509Certificate, base: Status) {
        socket.soTimeout = StsyncBridge.ackTimeoutMs()
        socket.startHandshake()
        val peer = socket.session.peerCertificates[0] as X509Certificate
        val pin = digest(peer.encoded)
        val peerId = deviceId(peer)
        val ownId = deviceId(own)
        require(peerId != ownId)
        val input = DataInputStream(socket.inputStream)
        val output = DataOutputStream(socket.outputStream)
        var received = 0
        var sent = 0
        var session = ""
        var request = ""
        fun read(type: Int): JSONObject {
            val raw = ByteArray(StsyncBridge.headerSize())
            input.readFully(raw)
            val header = requireNotNull(StsyncBridge.decodeHeader(raw))
            require((type == 0 || header[1] == type.toLong()) && header[2] == 8L && header[4] == 0L && header[5] == received++.toLong())
            require(header[6] in 0..StsyncBridge.maxControlPayload().toLong())
            val bytes = ByteArray(header[6].toInt())
            input.readFully(bytes)
            require(StsyncBridge.validatePayload(header, bytes) == 0)
            val body = JSONObject(requireNotNull(StsyncBridge.normalizeControlMessage(bytes)))
            require(body.getString("protocol").substringBefore('.') == "1")
            require(body.getString("kind") == StsyncBridge.messageTypeName(header[1].toInt()))
            if (session.isNotEmpty()) require(body.getString("session_id") == session && body.getString("request_id") == request)
            return body
        }
        fun send(type: Int, body: JSONObject = JSONObject()) {
            body.put("protocol", StsyncBridge.protocolVersion()).put("kind", StsyncBridge.messageTypeName(type))
                .put("session_id", session).put("request_id", request)
            val bytes = requireNotNull(StsyncBridge.canonicalizeJson(body.toString().toByteArray(Charsets.UTF_8))).toByteArray(Charsets.UTF_8)
            val header = requireNotNull(StsyncBridge.encodeHeader(StsyncBridge.headerVersion(), type, 8,
                StsyncBridge.headerSize(), 0, sent++, bytes.size.toLong(), StsyncBridge.crc32(bytes)))
            output.write(header); output.write(bytes); output.flush()
        }
        val hello = read(1)
        session = hello.getString("session_id"); request = hello.getString("request_id")
        require(session.isNotEmpty() && request.isNotEmpty() && hello.getString("nonce").isNotEmpty())
        require(hello.getString("device_id") == peerId && hello.getJSONArray("capabilities").toString().contains("\"protocol.native\""))
        val previousPin = prefs.getString(peerId, null)
        require(previousPin == null || previousPin == pin)
        send(2, JSONObject().put("device_id", ownId).put("device_name", "ST-Sync Android")
            .put("app_version", "0.1.0").put("platform", "android").put("accepted_nonce", hello.getString("nonce"))
            .put("pairing_required", previousPin == null).put("capabilities", org.json.JSONArray(listOf("protocol.native", "identity.compare.v1", "file.read.manifest", "file.read.content")))
            .put("required_capabilities", org.json.JSONArray()).put("run_intent_revision", "0"))
        send(3)
        read(3)
        socket.soTimeout = StsyncBridge.inactivityTimeoutMs()
        if (previousPin == null) {
            accepted = false
            val latch = CountDownLatch(1)
            approval = latch
            val supportsCode = (0 until hello.getJSONArray("capabilities").length()).any {
                hello.getJSONArray("capabilities").getString(it) == "identity.compare.v1"
            }
            val code = if (supportsCode) requireNotNull(StsyncBridge.confirmationCode(pin,
                digest(own.encoded), session, request, hello.getString("nonce"))) else ""
            state.value = base.copy(detail = "允许此电脑连接", pendingPeer = pin,
                confirmationCode = code, pendingName = hello.getString("device_name").take(80))
            require(latch.await(60, TimeUnit.SECONDS) && accepted)
        }
        send(4)
        read(4)
        synchronized(this) {
            require(!stopped && connection === socket)
            require(prefs.edit().putString(peerId, pin).commit())
            names.edit().putString(peerId, hello.getString("device_name").take(80)).apply()
            state.value = base.copy(detail = "已连接", peers = prefs.all.keys.sorted(), connectedPeer = peerId)
        }
        socket.soTimeout = StsyncBridge.inactivityTimeoutMs()
        var manifest: List<JSONObject> = emptyList()
        var grant: NativeShares.Grant? = null
        val streams = mutableSetOf<Int>()
        while (!socket.isClosed) {
            val command = read(0)
            try {
                require(prefs.getString(peerId, null) == pin)
                when (command.getString("kind")) {
                    "ping" -> send(17)
                    "manifest_request" -> {
                        val g = requireNotNull(shares.grant(peerId))
                        grant = null; manifest = emptyList()
                        val observed = shares.manifest(peerId, g)
                        shares.current(peerId, g)
                        val batches = observed.chunked(32).ifEmpty { listOf(emptyList()) }
                        batches.forEachIndexed { index, entries ->
                            shares.current(peerId, g)
                            send(7, JSONObject().put("mapping_id", g.mapping).put("root_id", g.root)
                                .put("sequence", index.toString()).put("more", index != batches.lastIndex)
                                .put("entries", org.json.JSONArray(entries)))
                        }
                        grant = g; manifest = observed
                    }
                    "file_request" -> {
                        val g = requireNotNull(grant)
                        shares.current(peerId, g)
                        require(command.getString("mapping_id") == g.mapping && command.getString("root_id") == g.root)
                        val entry = manifest.single { it.getString("path") == command.getString("path") }
                        require(command.getString("digest") == entry.getString("digest") &&
                            command.getString("size_bytes") == entry.getString("size_bytes"))
                        val stream = command.getInt("stream_id")
                        require(stream > 0 && streams.size < 4096 && streams.add(stream))
                        val hash = MessageDigest.getInstance("SHA-256")
                        var length = 0L; var sequence = 0
                        shares.open(peerId, g, entry.getString("path")).use { input ->
                            val buffer = ByteArray(64 * 1024)
                            while (true) {
                                val count = input.read(buffer); if (count < 0) break
                                shares.current(peerId, g); require(prefs.getString(peerId, null) == pin)
                                length += count; require(length <= entry.getString("size_bytes").toLong())
                                val bytes = buffer.copyOf(count)
                                hash.update(bytes)
                                val header = requireNotNull(StsyncBridge.encodeHeader(StsyncBridge.headerVersion(),
                                    9, 16, StsyncBridge.headerSize(), stream, sequence++, count.toLong(), StsyncBridge.crc32(bytes)))
                                output.write(header); output.write(bytes); output.flush()
                                // One bounded chunk in flight. TCP delivery does
                                // not replace the receiver's staging receipt.
                                val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(StsyncBridge.ackTimeoutMs().toLong())
                                while (true) {
                                    val remaining = TimeUnit.NANOSECONDS.toMillis(deadline - System.nanoTime())
                                    require(remaining > 0)
                                    socket.soTimeout = remaining.coerceAtMost(StsyncBridge.ackTimeoutMs().toLong()).toInt().coerceAtLeast(1)
                                    val ack = read(0)
                                    if (ack.getString("kind") == "ping") { send(17); continue }
                                    require(ack.getString("kind") == "task_status" &&
                                        ack.getString("task_id") == command.getString("task_id") &&
                                        ack.getString("mapping_id") == g.mapping && ack.getInt("state") == 3 &&
                                        ack.getString("transferred_bytes").toLong() == length &&
                                        ack.getString("total_bytes") == entry.getString("size_bytes") &&
                                        ack.getString("generation") == "0")
                                    break
                                }
                                socket.soTimeout = StsyncBridge.inactivityTimeoutMs()
                            }
                        }
                        val digest = "sha256:" + hash.digest().joinToString("") { "%02x".format(it) }
                        require(length == entry.getString("size_bytes").toLong() && digest == entry.getString("digest"))
                        shares.current(peerId, g)
                        send(10, JSONObject().put("task_id", command.getString("task_id"))
                            .put("mapping_id", g.mapping).put("root_id", g.root).put("path", entry.getString("path"))
                            .put("size_bytes", length.toString()).put("digest", digest).put("stream_id", stream))
                    }
                    else -> error("Unsupported operation")
                }
            } catch (error: Exception) {
                Log.w("STSYNC-NATIVE", "Authorized file operation rejected", error)
                send(15, JSONObject().put("category", 5).put("category_name", "authorization_denied").put("retryable", false)
                    .put("detail", "请在手机上选择共享文件夹，并重新读取清单"))
            }
        }
    }

    @Synchronized private fun publish(port: Int) {
        if (stopped) return
        val listener = object : NsdManager.RegistrationListener {
            override fun onServiceRegistered(info: NsdServiceInfo) {}
            override fun onRegistrationFailed(info: NsdServiceInfo, errorCode: Int) {
                state.value = state.value.copy(detail = "附近设备查找暂不可用，请检查 Wi-Fi 后重试")
            }
            override fun onServiceUnregistered(info: NsdServiceInfo) {}
            override fun onUnregistrationFailed(info: NsdServiceInfo, errorCode: Int) {}
        }
        registration = listener
        nsd.registerService(NsdServiceInfo().apply {
            serviceName = "${android.os.Build.MODEL.take(32)} · ST-Sync"
            serviceType = "_stsync._tcp."
            this.port = port
        }, NsdManager.PROTOCOL_DNS_SD, listener)
    }

    @Synchronized private fun watchNetwork() {
        if (stopped) return
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onLost(network: Network) {
                synchronized(this@NativeNode) {
                    if (stopped) return
                    // Discard the old TLS session immediately. A blocked read
                    // must not occupy the single foreground node after a switch.
                    approval?.countDown()
                    runCatching { connection?.close() }
                    state.value = state.value.copy(detail = "Wi-Fi 已断开，请恢复网络并保持应用打开", pendingPeer = "", confirmationCode = "", connectedPeer = "")
                }
            }
        }
        connectivity.registerNetworkCallback(NetworkRequest.Builder()
            .addTransportType(NetworkCapabilities.TRANSPORT_WIFI).build(), callback)
        networkCallback = callback
    }

    @Synchronized override fun close() {
        stopped = true
        approval?.countDown()
        runCatching { connection?.close() }; connection = null
        runCatching { server?.close() }; server = null
        registration?.let { runCatching { nsd.unregisterService(it) } }; registration = null
        networkCallback?.let { runCatching { connectivity.unregisterNetworkCallback(it) } }; networkCallback = null
        state.value = state.value.copy(detail = "连接已暂停", port = 0, pendingPeer = "", confirmationCode = "", connectedPeer = "")
    }

    companion object {
        private fun digest(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
        // DER SubjectPublicKeyInfo, matching Qt's public-key export.
        private fun deviceId(cert: X509Certificate): String = digest(cert.publicKey.encoded)
    }
}
