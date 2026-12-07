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
import org.json.JSONArray
import org.json.JSONObject
import stsync.bridge.StsyncBridge
import java.io.Closeable
import java.io.DataInputStream
import java.io.File
import java.io.DataOutputStream
import java.math.BigInteger
import java.security.KeyPairGenerator
import java.security.KeyStore
import java.security.MessageDigest
import java.security.cert.X509Certificate
import java.util.Date
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import javax.net.ssl.KeyManagerFactory
import javax.net.ssl.SSLContext
import javax.net.ssl.SSLServerSocket
import javax.net.ssl.SSLSocket
import javax.net.ssl.TrustManager
import javax.net.ssl.X509TrustManager
import javax.security.auth.x500.X500Principal

// Foreground authenticated connections with scoped file reads (section 13) and
// computer shared-folder reads (section 14). No deployment APIs.
class NativeNode(private val context: Context) : AutoCloseable {
    data class Status(
        val detail: String = "连接已暂停",
        val fingerprint: String = "",
        val port: Int = 0,
        val pendingPeer: String = "",
        val peers: List<String> = emptyList(),
        val confirmationCode: String = "",
        val pendingName: String = "电脑",
        val connectedPeer: String = "",
        val connectedName: String = "",
        val peerCapabilities: List<String> = emptyList(),
        val sharesRevision: Int = 0,
        val preparing: Boolean = false,
        val certificateIssue: String = "",
    )

    private val prefs = context.getSharedPreferences("native-pairs", Context.MODE_PRIVATE)
    private val wholeEpochs = context.getSharedPreferences("paired-whole-epochs-v1", Context.MODE_PRIVATE)
    private val wholeGrants = PairedWholeDataGrant(context)
    private val wholeEndpoint = PairedWholeEndpoint(context)
    private val wholeFiles = PairedWholeFiles(context)
    private var wholeCapabilityRevision = 0L
    private val wholeBusy = java.util.concurrent.atomic.AtomicBoolean(false)
    private val shares = NativeShares(context)
    private val inbox = NativeInbox(context)
    private val pairedApplyBusy = java.util.concurrent.atomic.AtomicBoolean(false)
    val push = NativePush(inbox) { id -> peerName(id) }
    val bootstrap = InstanceBootstrapReceiver(context)
    private val sourceSelection = MutableStateFlow<BootstrapSourceSelection?>(null)
    val bootstrapSource = sourceSelection.asStateFlow()

    fun refreshBootstrapSource() {
        val current = synchronized(this) {
            sourceSelection.value = null
            session?.takeIf { state.value.connectedPeer == it.peerId }
        } ?: return
        Thread({ runCatching { current.queryBootstrapSource() }.onFailure {
            synchronized(this) { if (session === current) sourceSelection.value = null }
        } }, "stsync-bootstrap-scope").apply { isDaemon = true; start() }
    }

    fun requestRemoteSync(peerId: String): Boolean {
        val current = synchronized(this) {
            session?.takeIf { !stopped && state.value.connectedPeer == peerId && it.peerId == peerId }
        } ?: return false
        return runCatching {
            current.sendControl(13, "", JSONObject().put("op", "request_sync"))
            true
        }.getOrDefault(false)
    }
    private val names = context.getSharedPreferences("native-peer-names", Context.MODE_PRIVATE)

    fun sharedName(peer: String): String = shares.grant(peer)?.name ?: "尚未选择"
    fun sharedPath(peer: String): String = shares.displayPath(peer) ?: sharedName(peer)
    fun hasShare(peer: String): Boolean = shares.grant(peer) != null
    fun peerName(id: String): String {
        val alias = names.getString("alias:$id", null)?.trim()
        if (!alias.isNullOrEmpty()) return alias
        val raw = (names.getString(id, "已保存的电脑") ?: "已保存的电脑").trim()
        return raw.removeSuffix(" · st-sync").removeSuffix("· st-sync").trim().ifEmpty { "已保存的电脑" }
    }

    @Synchronized
    fun setPeerAlias(peer: String, alias: String) {
        val trimmed = alias.trim()
        names.edit().apply {
            if (trimmed.isEmpty()) remove("alias:$peer") else putString("alias:$peer", trimmed)
        }.apply()
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }

    // Last successful connection time, kept next to the display name.
    fun lastSeen(peer: String): String {
        val millis = names.getLong("last:" + peer, 0L)
        if (millis <= 0L) return "尚未连接"
        return "最近连接：" + java.text.SimpleDateFormat("M月d日 HH:mm", java.util.Locale.getDefault())
            .format(java.util.Date(millis))
    }

    @Synchronized
    fun shareFolder(peer: String, uri: Uri) {
        require(prefs.contains(peer))
        shares.allow(peer, uri)
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }
    @Synchronized
    fun shareEmbeddedData(peer: String) {
        require(prefs.contains(peer))
        shares.allowEmbeddedData(peer)
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }

    @Synchronized
    fun shareEmbeddedSetup(peer: String) {
        require(prefs.contains(peer))
        shares.allowEmbeddedSetup(peer)
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }

    @Synchronized
    fun removeShare(peer: String) {
        shares.remove(peer)
        state.value = state.value.copy(sharesRevision = state.value.sharesRevision + 1)
    }

    private val state = MutableStateFlow(Status(peers = prefs.all.keys.sorted()))
    val status = state.asStateFlow()

    @Volatile
    private var server: SSLServerSocket? = null

    @Volatile
    private var session: Session? = null

    @Volatile
    private var approval: CountDownLatch? = null

    @Volatile
    private var accepted = false

    @Volatile
    private var started = false

    @Volatile
    private var stopped = false

    private var registration: NsdManager.RegistrationListener? = null
    private val nsd = context.getSystemService(NsdManager::class.java)
    private val connectivity = context.getSystemService(ConnectivityManager::class.java)
    private var networkCallback: ConnectivityManager.NetworkCallback? = null

    @Synchronized
    fun start() {
        if (started) return
        started = true
        stopped = false
        state.value = state.value.copy(detail = "正在准备连接…", preparing = true)
        Thread({
            try {
                StsyncBridge.load()
                val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
                val alias = "stsync-native-v1"
                if (!store.containsAlias(alias)) {
                    val generator = KeyPairGenerator.getInstance(KeyProperties.KEY_ALGORITHM_RSA, "AndroidKeyStore")
                    generator.initialize(
                        KeyGenParameterSpec.Builder(
                            alias,
                            KeyProperties.PURPOSE_SIGN or KeyProperties.PURPOSE_DECRYPT,
                        )
                            .setKeySize(2048)
                            .setDigests(
                                KeyProperties.DIGEST_NONE, KeyProperties.DIGEST_SHA256,
                                KeyProperties.DIGEST_SHA384, KeyProperties.DIGEST_SHA512,
                            )
                            .setSignaturePaddings(
                                KeyProperties.SIGNATURE_PADDING_RSA_PKCS1,
                                KeyProperties.SIGNATURE_PADDING_RSA_PSS,
                            )
                            // Conscrypt performs the TLS 1.3 PSS encoding before its
                            // Keystore raw RSA upcall; that operation needs NoPadding.
                            .setEncryptionPaddings(
                                KeyProperties.ENCRYPTION_PADDING_NONE,
                                KeyProperties.ENCRYPTION_PADDING_RSA_PKCS1,
                            )
                            .setCertificateSubject(X500Principal("CN=ST-Sync Android"))
                            .setCertificateSerialNumber(BigInteger.ONE)
                            .setCertificateNotBefore(Date(System.currentTimeMillis() - 60000))
                            .setCertificateNotAfter(Date(System.currentTimeMillis() + TimeUnit.DAYS.toMillis(3650)))
                            .build(),
                    )
                    generator.generateKeyPair()
                }
                val certificate = store.getCertificate(alias) as X509Certificate
                val managers = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm())
                    .apply { init(store, null) }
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
                val tls = SSLContext.getInstance("TLS").apply {
                    init(managers.keyManagers, arrayOf<TrustManager>(trust), null)
                }
                val listener = tls.serverSocketFactory.createServerSocket(0) as SSLServerSocket
                listener.enabledProtocols =
                    listener.supportedProtocols.filter { it == "TLSv1.2" || it == "TLSv1.3" }.toTypedArray()
                listener.needClientAuth = true
                synchronized(this) {
                    if (stopped) {
                        listener.close()
                        return@Thread
                    }
                    server = listener
                }
                val base = Status(
                    "请在电脑上选择这部手机", digest(certificate.encoded),
                    listener.localPort, peers = prefs.all.keys.sorted(),
                )
                state.value = base
                watchNetwork()
                publish(listener.localPort)
                while (!listener.isClosed) {
                    val socket = listener.accept() as SSLSocket
                    val remoteAddr = socket.inetAddress
                    if (AppPreferences(context).strictLanOnly && !isStrictLanAddress(remoteAddr)) {
                        val hostStr = remoteAddr?.hostAddress ?: "unknown"
                        AppLogStore.record(
                            context,
                            "native-node",
                            AppLogLevel.WARNING,
                            "Strict LAN guard rejected non-LAN peer: $hostStr",
                        )
                        runCatching { socket.close() }
                        state.value = state.value.copy(
                            detail = "已拒绝非局域网地址连接（$hostStr），如需放行请在「设置 → 开发者选项」关闭严格局域网限制",
                        )
                        continue
                    }
                    val current = Session(socket, certificate, deviceId(certificate))
                    synchronized(this) {
                        if (stopped) { current.close(); return@Thread }
                        session = current
                    }
                    try {
                        current.use { if (it.authenticate(base)) it.loop() }
                    } catch (error: Exception) {
                        Log.w("STSYNC-NATIVE", "Native session failed", error)
                        if (!listener.isClosed) {
                            val certificateIssue = NativeCertificateFailure.message(error).orEmpty()
                            state.value = base.copy(
                                detail = certificateIssue.ifEmpty { "连接已断开，正在等待电脑重新连接" },
                                certificateIssue = certificateIssue,
                                peers = prefs.all.keys.sorted(),
                            )
                        }
                    } finally {
                        synchronized(this) {
                            if (session === current) { session = null; approval = null }
                        }
                        current.detachBootstrap()
                        push.detach()
                    }
                }
            } catch (error: Exception) {
                synchronized(this) {
                    // Closing accept() is expected after pause or revocation.
                    // Preserve that user action instead of reporting a failure.
                    if (!stopped) {
                        Log.e("STSYNC-NATIVE", "Native node startup failed", error)
                        close()
                        state.value = state.value.copy(
                            detail = "暂时无法准备连接，请点击“允许电脑连接”重试",
                            pendingPeer = "",
                            preparing = false,
                        )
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

    @Synchronized
    fun confirm(
        allow: Boolean,
        expectedPeer: String = state.value.pendingPeer,
        expectedCode: String = state.value.confirmationCode,
    ) {
        if (expectedPeer.isEmpty() || state.value.pendingPeer != expectedPeer ||
            state.value.confirmationCode != expectedCode
        ) {
            return
        }
        accepted = allow
        approval?.countDown()
    }

    @Synchronized
    fun revoke(peerId: String) {
        // Stop the active session before dropping trust. No in-flight handler
        // may persist a new receipt after the revocation has completed.
        close()
        if (prefs.edit().remove(peerId).commit()) {
            runCatching { shares.remove(peerId) }
                .onFailure { Log.w("STSYNC-NATIVE", "Grant cleanup failed after revocation", it) }
            runCatching { wholeGrants.revoke(peerId) }
            wholeEpochs.edit().remove(peerId).commit()
            names.edit().remove(peerId).apply()
            state.value = state.value.copy(
                detail = "设备已移除，再次连接需要重新允许",
                peers = prefs.all.keys.sorted(),
            )
        }
    }

    @Synchronized
    fun resetUnpairedIdentity() {
        // Explicit maintenance for this foreground validation node only.
        if (started || prefs.all.isNotEmpty()) return
        KeyStore.getInstance("AndroidKeyStore").apply { load(null); deleteEntry("stsync-native-v1") }
        state.value = Status(detail = "验证身份已清除，下次启动生成新身份")
    }

    internal fun updatePeerCapabilities(peerId: String, capabilities: Set<String>) {
        if (state.value.connectedPeer != peerId) return
        state.value = state.value.copy(peerCapabilities = capabilities.sorted())
    }

    // --------------------------------------------------------------- task query ---

    // Answer a peer query over this device's receive task records. The phone
    // only records files it received, so direction "serve" yields an empty list.
    private fun answerTaskQuery(link: Session, body: JSONObject) {
        val queryId = body.optString("query_id")
        val direction = body.optString("direction")
        val ids = body.optJSONArray("task_ids")
        val validDirection = direction.isEmpty() || direction == "receive" || direction == "serve"
        val validIds = ids == null || (0 until ids.length()).all {
            val id = ids.optString(it)
            id.isNotEmpty() && id.length <= 128
        }
        if (queryId.isEmpty() || queryId.length > 128 || !validDirection ||
            ids != null && ids.length() > 64 || !validIds
        ) {
            link.sendError(1, "invalid_frame", false, "任务查询字段无效")
            return
        }
        val wanted = buildSet {
            if (ids != null) for (index in 0 until ids.length()) add(ids.optString(index))
        }
        val records = if (direction == "serve") {
            emptyList()
        } else {
            inbox.records().filter { it.peerId == link.peerId && (wanted.isEmpty() || it.taskId in wanted) }
                .sortedWith(compareByDescending<NativeInbox.Record> { it.updatedUtc }.thenBy { it.taskId })
                .take(MAX_QUERY_ROWS)
        }
        val tasks = JSONArray()
        for (record in records) {
            val state = when {
                record.received -> "verified"
                record.state == "failed" -> "failed"
                record.state == "interrupted" -> "interrupted"
                else -> "pending"
            }
            tasks.put(
                JSONObject()
                    .put("task_id", record.taskId)
                    .put("direction", "receive")
                    .put("mapping_id", record.mappingId)
                    .put("root_id", record.rootId)
                    .put("path", record.path)
                    .put("size_bytes", record.sizeBytes.toString())
                    .put("digest", record.digest)
                    .put("state", state)
                    .put("transferred_bytes", record.transferredBytes.toString())
                    .put("generation", "0")
                    .put("updated_utc", updatedNs(record.updatedUtc)),
            )
        }
        link.sendControlEnvelope(
            13, "",
            JSONObject()
                .put("query_id", queryId)
                .put("state", 9)
                .put("state_name", "completed")
                .put("verified_items", 0)
                .put("failed_items", 0)
                .put("skipped_items", 0)
                .put("pending_items", 0)
                .put("generation", "0")
                .put("tasks", tasks),
            body.optString("request_id"),
        )
    }

    private fun pairedScopeCurrent(link: Session, target: NativeShares.DailyRoot): Boolean =
        synchronized(this) {
            !stopped && session === link && state.value.connectedPeer == link.peerId &&
                prefs.getString(link.peerId, null) == link.peerPin &&
                PairedSyncWire.CAPABILITY in link.peerCapabilities &&
                runCatching { shares.dailyRoot(link.peerId) == target }.getOrDefault(false)
        }

    private fun answerPairedSync(link: Session, body: JSONObject) {
        if (!PairedSyncWire.ENABLED || PairedSyncWire.CAPABILITY !in link.peerCapabilities) {
            link.sendError(2, "unsupported_capability", false, "日常双向同步尚不可用")
            return
        }
        val request = runCatching { PairedSyncWire.parse(body.getJSONObject("paired_sync")) }.getOrElse {
            link.sendError(1, "invalid_frame", false, "同步请求字段无效")
            return
        }
        val requestId = body.opt("request_id") as? String
        val taskId = body.opt("task_id") as? String
        if (requestId == null || !PairedSyncDestination.validId(requestId) || taskId != request.operationId) {
            link.sendError(1, "invalid_frame", false, "同步请求标识无效")
            return
        }
        fun respond(result: PairedSyncDestination.Result, target: NativeShares.DailyRoot? = null,
                    source: NativePush.PairedSource? = null) {
            link.sendControlEnvelope(13, taskId, JSONObject()
                .put("state", 9).put("state_name", "completed").put("generation", request.generation.toString())
                .put("verified_items", if (result.status == "applied") 1 else 0)
                .put("failed_items", if (result.status == "blocked") 1 else 0)
                .put("skipped_items", 0).put("pending_items", 0)
                .put("paired_sync", PairedSyncWire.receipt(request, result, target, source)), requestId)
        }
        if (!pairedApplyBusy.compareAndSet(false, true)) {
            respond(PairedSyncDestination.Result("interrupted", "service_busy"))
            return
        }
        Thread({
            try {
                val target = runCatching { shares.dailyRoot(link.peerId) }.getOrNull()
                val scopeValid = target != null && pairedScopeCurrent(link, target) &&
                    (request.targetMapping == null ||
                        (request.targetMapping == target.mapping && request.targetRoot == target.root))
                if (target == null || !scopeValid) {
                    respond(PairedSyncDestination.Result("blocked", "scope_changed"))
                } else {
                    val receiver = PairedSyncDestination(context)
                    val binding = request.binding
                    val source = push.pairedSource(link)
                    val sourceMatches = source != null && (request.mapping == null ||
                        (request.mapping == source.mapping && request.sourceRoot == source.root))
                    val result = when {
                        request.op == "describe" && !sourceMatches -> {
                            push.requestPairedManifest(link)
                            PairedSyncDestination.Result("interrupted", "stage_missing")
                        }
                        request.op == "describe" -> receiver.authorizeGeneration(link.peerId, request.jobId,
                            request.generation, requireNotNull(source), target, adopt = true,
                            authorized = { pairedScopeCurrent(link, target) })
                        binding == null -> PairedSyncDestination.Result("blocked", "path_rejected")
                        (request.op == "apply" || request.op == "stage") &&
                            !push.authorizesPairedFile(link, binding) ->
                            PairedSyncDestination.Result("blocked", "scope_changed")
                        request.op == "apply" -> receiver.apply(link.peerId, binding, target,
                            authorized = { pairedScopeCurrent(link, target) },
                            commitAuthorized = { commit -> synchronized(this) {
                                require(pairedScopeCurrent(link, target) && push.authorizesPairedFile(link, binding))
                                commit()
                            } })
                        else -> {
                            val admitted = if (request.op == "stage") receiver.authorizeGeneration(
                                link.peerId, binding.jobId, binding.generation,
                                NativePush.PairedSource(binding.mappingId, binding.sourceRootId), target,
                                adopt = false, authorized = { pairedScopeCurrent(link, target) }) else null
                            if (admitted != null && admitted.status != "ready") admitted else {
                                val observed = receiver.status(link.peerId, binding, target,
                                    authorized = { pairedScopeCurrent(link, target) })
                                if (request.op == "stage" && observed.status == "missing" &&
                                    pairedScopeCurrent(link, target)) {
                                    push.requestPairedStage(link, binding)
                                    PairedSyncDestination.Result("interrupted", "stage_missing")
                                } else observed
                            }
                        }
                    }
                    respond(result, if (result.status == "ready") target else null,
                        if (result.status == "ready") source else null)
                }
            } catch (error: Exception) {
                Log.w("STSYNC-NATIVE", "Daily sync request failed", error)
                runCatching { respond(PairedSyncDestination.Result("blocked", "storage_error")) }
            } finally { pairedApplyBusy.set(false) }
        }, "stsync-paired-apply").apply {
            isDaemon = true
            try { start() } catch (error: Exception) {
                pairedApplyBusy.set(false)
                respond(PairedSyncDestination.Result("blocked", "storage_error"))
            }
        }
    }

    // ------------------------------------------------------- shared file source ---

    // Invoked only from an explicit local 'allow sync for this Tavern' action.
    @Synchronized
    internal fun grantWholeTavernAfterConsent(expectedPeer: String): Boolean {
        val link = session ?: return false
        if (link.peerId != expectedPeer || !wholeAuthenticated(link)) return false
        var epoch = wholeEpochs.getString(expectedPeer, null)
        if (epoch == null) {
            epoch = java.util.UUID.randomUUID().toString()
            if (!wholeEpochs.edit().putString(expectedPeer, epoch).commit()) return false
        }
        return runCatching {
            wholeGrants.grantAfterLocalConsent(expectedPeer, link.peerPin, epoch,
                wholeGrants.observeActiveScope()) { wholeAuthenticated(link) }
            val rev = (++wholeCapabilityRevision).toString()
            val caps = capabilityArray()
            Thread({
                runCatching {
                    link.sendControl(5, "", JSONObject()
                        .put("revision", rev)
                        .put("capabilities", caps)
                        .put("required_capabilities", JSONArray()))
                }
            }, "stsync-grant-notify").start()
            state.value=state.value.copy(sharesRevision=state.value.sharesRevision+1)
            true
        }.onFailure {
            Log.w("STSYNC-NATIVE", "grantWholeTavernAfterConsent failed", it)
        }.getOrDefault(false)
    }

    @Synchronized
    internal fun revokeWholeTavern(peer: String) {
        if (prefs.contains(peer)) wholeGrants.revoke(peer)
        state.value=state.value.copy(sharesRevision=state.value.sharesRevision+1)
    }

    @Synchronized
    internal fun hasWholeTavern(peer: String): Boolean {
        val link=session?.takeIf { it.peerId==peer && wholeAuthenticated(it) } ?: return false
        val epoch=wholeEpochs.getString(peer,null) ?: return false
        return wholeGrants.current(peer,link.peerPin,epoch){wholeAuthenticated(link)}!=null
    }

    private fun wholeAuthenticated(link: Session): Boolean = synchronized(this) {
        !stopped && session === link && state.value.connectedPeer == link.peerId &&
            prefs.getString(link.peerId, null) == link.peerPin
    }

    private fun answerAttachedExtras(link: Session, outer: JSONObject) {
        val req = outer.optJSONObject("attached_extras") ?: return
        if (outer.optString("request_id") != link.requestId || !wholeAuthenticated(link)) {
            link.sendError(5, "authorization_denied", false, "附加目录同步授权不可用")
            return
        }
        val reqId = req.optString("id").ifBlank { java.util.UUID.randomUUID().toString() }
        Thread({
            val replyPayload = runCatching {
                AttachedExtrasSyncHandler.handle(context, req)
            }.getOrElse { err ->
                JSONObject()
                    .put("op", "error")
                    .put("ok", false)
                    .put("error", err.message ?: "attached_extras_failed")
            }.put("id", reqId)
            if (wholeAuthenticated(link)) {
                runCatching {
                    link.sendControlEnvelope(13, reqId, JSONObject().put("attached_extras", replyPayload), link.requestId)
                }
            }
        }, "stsync-attached-extras").start()
    }

    private fun answerPairedWhole(link: Session, outer: JSONObject) {
        val fileMessage = outer.has("paired_file")
        val field = if (fileMessage) "paired_file" else "paired_whole"
        val body = outer.getJSONObject(field)
        if (!PairedWholeEndpoint.LIVE || PairedWholeEndpoint.CAPABILITY !in link.peerCapabilities ||
            outer.getString("request_id") != link.requestId || !wholeAuthenticated(link)) {
            link.sendError(5, "authorization_denied", false, "同步授权不可用")
            return
        }
        fun reject(reason: String): JSONObject {
            if (fileMessage) {
                val isPush = body.getString("op") == "push"
                return JSONObject().put("op", if (isPush) "ack" else "status")
                    .put("id", body.getString("id")).put("status", "held").put("reason", reason)
                    .put("source_snapshot", body.getString("source_snapshot")).put("binding", body.getJSONObject("binding"))
                    .apply { if (isPush) put("offset", body.getString("offset")) }
            }
            return JSONObject().put("op", "reject").put("policy", PairedWholeEndpoint.POLICY)
                .put("reason", reason).put("id", body.getString("id")).put("job", body.getString("job"))
                .put("generation", body.getString("generation")).put("pc_mapping", body.getString("pc_mapping"))
                .put("pc_root", body.getString("pc_root"))
        }
        fun answer(message: JSONObject) {
            if (wholeAuthenticated(link))
                link.sendControlEnvelope(13, body.getString("id"),
                    JSONObject().put(field, message), link.requestId)
        }
        if (!wholeBusy.compareAndSet(false, true)) { answer(reject("service_busy")); return }
        val worker = Thread({
            var released = false
            fun send(value: JSONObject) {
                released=true
                wholeBusy.set(false)
                answer(value)
            }
            try {
                val epoch = wholeEpochs.getString(link.peerId, null)
                val grant = synchronized(this) {
                    epoch?.let { value -> wholeGrants.current(link.peerId, link.peerPin, value) {
                        wholeAuthenticated(link)
                    } }
                }
                if (epoch == null || grant == null) { send(reject("scope_changed")); return@Thread }
                val scope = PairedWholeEndpoint.Scope(link.peerId, link.peerPin, epoch, grant)
                fun current(): Boolean = synchronized(this) {
                    wholeAuthenticated(link) && wholeEpochs.getString(link.peerId, null) == epoch &&
                        wholeGrants.current(link.peerId, link.peerPin, epoch) { wholeAuthenticated(link) } == grant
                }
                fun stoppedNow(): Boolean = EmbeddedHost.snapshot(context).let { host ->
                    host.state == "stopped" && host.desiredState == "stopped" &&
                        host.processId == null && !host.httpReady
                }
                if (body.getString("op") != "result_query") {
                    var host = EmbeddedHost.snapshot(context)
                    if (!fileMessage && body.optString("op") == "open" &&
                        (!stoppedNow() || EmbeddedHost.ready(host.port))) {
                        runCatching { EmbeddedHost.pauseForDeployment(context) }
                        host = EmbeddedHost.snapshot(context)
                    }
                    if (!stoppedNow() || EmbeddedHost.ready(host.port)) {
                        send(reject("runtime_active")); return@Thread
                    }
                }
                val persistAuthorized: ((() -> Unit) -> Unit) = { commit -> synchronized(this) {
                    require(current())
                    commit()
                } }
                val message = if (fileMessage) {
                    val authority = wholeEndpoint.fileAuthorization(scope, ::current, ::stoppedNow)
                    if (authority == null) reject("scope_changed")
                    else wholeFiles.operate(body, authority, persistAuthorized)
                } else wholeEndpoint.resolve(outer, scope, ::current, ::stoppedNow,
                    commitAuthorized = persistAuthorized,
                    cleanFinishAllowed = { job, partial -> wholeFiles.permitsSeal(scope, job, partial) })
                send(message)
            } catch (error: Exception) {
                val opName = body.optString("op", field)
                val scopeKey = "paired-sync:${body.optString("job_id").ifBlank { link.peerId.take(8) }}"
                Log.w("STSYNC-NATIVE", "answerPairedWhole failed op=$opName", error)
                AppLogStore.record(
                    context,
                    scopeKey,
                    AppLogLevel.ERROR,
                    "[paired_whole] op=$opName 异常：${error.javaClass.simpleName}: ${error.message}",
                )
                if(!released) runCatching { send(reject("storage_unavailable")) }
            } finally { if(!released) wholeBusy.set(false) }
        }, "stsync-whole-sync").apply { isDaemon = true }
        try { worker.start() } catch (error: Exception) {
            Log.w("STSYNC-NATIVE", "answerPairedWhole worker start failed", error)
            AppLogStore.record(
                context,
                "paired-sync:${link.peerId.take(8)}",
                AppLogLevel.ERROR,
                "[paired_whole] 无法启动同步工作线程：${error.javaClass.simpleName}: ${error.message}",
            )
            wholeBusy.set(false); answer(reject("service_busy"))
        }
    }

    private fun serveManifest(link: Session, base: Status) {
        val peerId = link.peerId
        if (push.stateFlow.value.receiving) {
            link.sendError(15, "service_busy", true, "正在接收电脑文件，请稍后重试")
            return
        }
        val grant = shares.grant(peerId)
        if (grant == null) {
            link.sendError(5, "authorization_denied", false, "请在手机上选择共享文件夹")
            return
        }
        val observed = try {
            shares.manifest(peerId, grant)
        } catch (error: Exception) {
            Log.w("STSYNC-NATIVE", "Manifest scan failed", error)
            link.sendError(5, "authorization_denied", false, "共享文件夹暂时不可读取")
            return
        }
        try {
            shares.current(peerId, grant)
        } catch (error: Exception) {
            link.sendError(5, "authorization_denied", false, "共享授权已失效")
            return
        }
        val batches = observed.chunked(StsyncBridge.maxManifestEntriesPerMessage().coerceAtMost(32))
            .ifEmpty { listOf(emptyList()) }
        try {
            batches.forEachIndexed { index, entries ->
                shares.current(peerId, grant)
                link.sendControl(
                    7, "",
                    JSONObject().put("mapping_id", grant.mapping).put("root_id", grant.root)
                        .put("sequence", index.toString()).put("more", index != batches.lastIndex)
                        .put("entries", JSONArray(entries)),
                )
            }
            state.value = state.value.copy(detail = "已按电脑请求读取共享内容")
        } catch (error: Exception) {
            Log.w("STSYNC-NATIVE", "Manifest delivery failed", error)
            throw error
        }
    }

    private fun serveFile(link: Session, base: Status, command: JSONObject) {
        val peerId = link.peerId
        val grant = shares.grant(peerId)
        if (grant == null) {
            link.sendError(5, "authorization_denied", false, "请在手机上选择共享文件夹")
            return
        }
        try {
            shares.current(peerId, grant)
            require(command.getString("mapping_id") == grant.mapping && command.getString("root_id") == grant.root)
            val path = command.getString("path")
            val digestValue = command.getString("digest")
            require(digestValue.matches(Regex("sha256:[0-9a-f]{64}")))
            val sizeBytes = command.getString("size_bytes").toLong()
            require(sizeBytes in 0..NativeInbox.MAX_FILE_BYTES)
            // Reopen only the requested authorized path. The final digest is
            // checked while streaming, so a changed file never receives a
            // successful terminal receipt.
            val entry = JSONObject().put("path", path).put("digest", digestValue)
                .put("size_bytes", sizeBytes.toString())
            shares.open(peerId, grant, path).close()
            val stream = command.getInt("stream_id")
            require(stream in 1..4096)
            val taskId = command.getString("task_id")
            require(taskId.isNotEmpty() && taskId.length <= 128)
            val hash = MessageDigest.getInstance("SHA-256")
            var length = 0L
            var sequence = 0
            shares.open(peerId, grant, entry.getString("path")).use { input ->
                val buffer = ByteArray(CHUNK_BYTES)
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    shares.current(peerId, grant)
                    require(prefs.getString(peerId, null) == link.peerPin)
                    length += count
                    require(length <= entry.getString("size_bytes").toLong())
                    val bytes = buffer.copyOf(count)
                    hash.update(bytes)
                    link.sendChunk(stream, sequence, bytes)
                    sequence += 1
                    // One bounded chunk in flight. TCP delivery does not replace
                    // the receiver's staging receipt.
                    awaitChunkReceipt(link, command, taskId, grant, length, entry)
                }
            }
            val digest = "sha256:" + hash.digest().joinToString("") { "%02x".format(it) }
            require(length == entry.getString("size_bytes").toLong() && digest == entry.getString("digest"))
            shares.current(peerId, grant)
            link.sendControl(
                10, taskId,
                JSONObject().put("mapping_id", grant.mapping).put("root_id", grant.root)
                    .put("path", entry.getString("path"))
                    .put("size_bytes", length.toString()).put("digest", digest)
                    .put("stream_id", stream),
            )
        } catch (error: Exception) {
            Log.w("STSYNC-NATIVE", "Authorized file operation rejected", error)
            link.sendError(5, "authorization_denied", false, "请在手机上选择共享文件夹，并重新读取清单")
        }
    }

    private fun awaitChunkReceipt(
        link: Session,
        command: JSONObject,
        taskId: String,
        grant: NativeShares.Grant,
        length: Long,
        entry: JSONObject,
    ) {
        val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(StsyncBridge.ackTimeoutMs().toLong())
        while (true) {
            val remaining = TimeUnit.NANOSECONDS.toMillis(deadline - System.nanoTime())
            require(remaining > 0)
            link.setReadTimeout(remaining.coerceAtMost(StsyncBridge.ackTimeoutMs().toLong()).toInt().coerceAtLeast(1))
            val frame = link.readFrame()
            val ack = requireNotNull(frame.control)
            when (ack.getString("kind")) {
                "ping" -> link.sendControl(17, "")
                "pong" -> Unit
                "task_status" -> {
                    require(
                        ack.getString("task_id") == taskId &&
                            ack.getString("mapping_id") == grant.mapping &&
                            ack.getInt("state") == 3 &&
                            NativeInbox.longValue(ack, "transferred_bytes") == length &&
                            NativeInbox.longValue(ack, "total_bytes") == entry.getString("size_bytes").toLong() &&
                            ack.getString("generation") == "0",
                    )
                    link.setReadTimeout(StsyncBridge.inactivityTimeoutMs())
                    return
                }
                else -> throw IllegalArgumentException("未预期的确认消息")
            }
        }
    }

    // ------------------------------------------------------------------ session ---

    private inner class Session(
        private val socket: SSLSocket,
        private val own: X509Certificate,
        private val ownId: String,
    ) : Closeable, NativePush.Transport, InstanceBootstrapReceiver.Transport {
        private val receiveOwners = java.util.concurrent.ConcurrentHashMap<Int, ReceiveOwner>()
        private val input = DataInputStream(socket.inputStream)
        private val output = DataOutputStream(socket.outputStream)
        private val writeLock = Any()
        private val manifestRunning = AtomicBoolean(false)

        @Volatile
        private var manifestWorker: Thread? = null

        @Volatile
        override var peerId: String = ""

        @Volatile
        var peerPin: String = ""

        @Volatile
        var peerName: String = "电脑"

        @Volatile
        var peerCapabilities: Set<String> = emptySet()

        var sessionId: String = ""
            private set
        var requestId: String = ""
            private set

        @Volatile private var bootstrapConnection: BootstrapAuthority.Connection? = null
        private var scopeNonce: String? = null

        fun queryBootstrapSource() {
            synchronized(this@NativeNode) {
                if (stopped || closed || session !== this ||
                    BootstrapProtocol.SCOPE_CAPABILITY !in peerCapabilities) return
                sourceSelection.value = null
                scopeNonce = java.util.UUID.randomUUID().toString()
                sendControl(6, "", JSONObject().put("bootstrap_scope", JSONObject()
                    .put("version", 1).put("op", "query").put("nonce", scopeNonce)))
            }
        }

        private fun acceptBootstrapSource(body: JSONObject) {
            synchronized(this@NativeNode) {
                require(!stopped && !closed && session === this)
                require(BootstrapProtocol.SCOPE_CAPABILITY in peerCapabilities)
                require(body.getString("request_id") == requestId)
                val scope = body.getJSONObject("bootstrap_scope")
                require(scope.keys().asSequence().toSet() == setOf("version", "op", "nonce", "mapping_id", "root_id", "label"))
                require(scope.get("version") == 1 && scope.getString("op") == "scope")
                val nonce = scope.getString("nonce")
                if (nonce != scopeNonce) return
                val mapping = BootstrapProtocol.id(scope.getString("mapping_id"))
                val root = BootstrapProtocol.id(scope.getString("root_id"))
                val label = scope.getString("label")
                require(label.length in 1..256 && label.none { it.code < 32 })
                sourceSelection.value = BootstrapSourceSelection(peerId, mapping, root, label, nonce)
                scopeNonce = null
            }
        }

        private var receivedSequence = 0
        private var sentSequence = 0

        @Volatile
        private var closed = false

        fun startManifestWorker(base: Status): Boolean {
            if (!manifestRunning.compareAndSet(false, true)) return false
            val worker = Thread({
                try {
                    serveManifest(this, base)
                } catch (error: Exception) {
                    if (!closed) Log.w("STSYNC-NATIVE", "Manifest delivery failed", error)
                } finally {
                    manifestWorker = null
                    manifestRunning.set(false)
                }
            }, "stsync-native-manifest")
            worker.isDaemon = true
            manifestWorker = worker
            worker.start()
            return true
        }

        override fun sendControl(type: Int, taskId: String, extra: JSONObject) {
            synchronized(writeLock) {
                val extension = extra.optJSONObject("bootstrap")
                if (extension != null) {
                    val bootstrapVersion = BootstrapProtocol.wireVersion(extension)
                    require(BootstrapProtocol.ENABLED && BootstrapProtocol.negotiated(
                        parseCapabilities(capabilityArray()), peerCapabilities, bootstrapVersion)) {
                        "初始化扩展尚未通过验收或双方未协商该版本"
                    }
                    require(!push.stateFlow.value.receiving) { "请先完成或取消日常接收" }
                } else if (type == 8) {
                    require(!bootstrap.isActive()) { "初始化正在接收，请稍后执行日常同步" }
                }
                if (type == 8) {
                    val stream = if (extension != null) extension.getInt("stream_id") else extra.getInt("stream_id")
                    require(stream in 1..4096)
                    val owner = ReceiveOwner(if (extension != null) "bootstrap" else "daily", taskId)
                    receiveOwners.compute(stream) { _, previous ->
                        require(previous == null || !previous.active) { "接收文件流编号已被占用" }
                        owner
                    }
                    try { sendControlEnvelope(type, taskId, extra, requestId) }
                    catch (error: Exception) { receiveOwners.remove(stream, owner); throw error }
                } else {
                    if (type == 14) receiveOwners.replaceAll { _, owner ->
                        if (owner.task == taskId) owner.copy(active = false) else owner
                    }
                    sendControlEnvelope(type, taskId, extra, requestId)
                }
            }
        }

        fun sendControl(type: Int, taskId: String) {
            sendControl(type, taskId, JSONObject())
        }

        fun sendControlEnvelope(type: Int, taskId: String, extra: JSONObject, envelopeRequestId: String) {
            synchronized(writeLock) {
                check(!closed) { "会话已断开" }
                val body = JSONObject()
                val keys = extra.keys()
                while (keys.hasNext()) {
                    val key = keys.next()
                    body.put(key, extra.get(key))
                }
                body.put("protocol", StsyncBridge.protocolVersion())
                    .put("kind", StsyncBridge.messageTypeName(type))
                    .put("session_id", sessionId)
                    .put("request_id", envelopeRequestId)
                    .put("task_id", taskId)
                    .put("instance_id", "")
                val bytes = requireNotNull(
                    StsyncBridge.canonicalizeJson(body.toString().toByteArray(Charsets.UTF_8)),
                ).toByteArray(Charsets.UTF_8)
                val header = requireNotNull(
                    StsyncBridge.encodeHeader(
                        StsyncBridge.headerVersion(), type, FLAG_CONTROL_JSON,
                        StsyncBridge.headerSize(), 0, sentSequence, bytes.size.toLong(),
                        StsyncBridge.crc32(bytes),
                    ),
                )
                output.write(header)
                output.write(bytes)
                output.flush()
                sentSequence += 1
            }
        }

        fun sendChunk(streamId: Int, sequence: Int, bytes: ByteArray) {
            synchronized(writeLock) {
                check(!closed) { "会话已断开" }
                val header = requireNotNull(
                    StsyncBridge.encodeHeader(
                        StsyncBridge.headerVersion(), TYPE_FILE_CHUNK, FLAG_BINARY_PAYLOAD,
                        StsyncBridge.headerSize(), streamId, sequence, bytes.size.toLong(),
                        StsyncBridge.crc32(bytes),
                    ),
                )
                output.write(header)
                output.write(bytes)
                output.flush()
            }
        }

        fun sendError(category: Int, name: String, retryable: Boolean, detail: String) {
            sendControl(
                15, "",
                JSONObject()
                    .put("category", category)
                    .put("category_name", name)
                    .put("retryable", retryable)
                    .put("detail", detail),
            )
        }

        fun setReadTimeout(milliseconds: Int) {
            socket.soTimeout = milliseconds
        }

        fun readFrame(): Frame {
            val raw = ByteArray(StsyncBridge.headerSize())
            input.readFully(raw)
            val header = requireNotNull(StsyncBridge.decodeHeader(raw)) { "无效的帧头" }
            val type = header[1].toInt()
            val flags = header[2].toInt()
            val stream = header[4].toInt()
            val sequence = header[5].toInt()
            val length = header[6]
            require(length >= 0 && length <= StsyncBridge.maxPayloadFor(type)) { "负载超过上限" }
            val payload = ByteArray(length.toInt())
            input.readFully(payload)
            require(StsyncBridge.validatePayload(header, payload) == 0) { "负载校验失败" }
            if (flags and FLAG_BINARY_PAYLOAD != 0) {
                check(flags and FLAG_CONTROL_JSON == 0 && type == TYPE_FILE_CHUNK) { "非法的二进制帧" }
                return Frame(type, stream, sequence, payload, null)
            }
            // Accept the response and more flags in addition to control_json so
            // a peer that marks responses stays compatible; unknown bits are
            // rejected by the shared frame validation.
            check(flags and FLAG_CONTROL_JSON != 0) { "非法的控制帧" }
            check(stream == 0) { "控制帧使用了文件流" }
            check(sequence == receivedSequence) { "控制流序号不连续" }
            receivedSequence += 1
            val body = JSONObject(requireNotNull(StsyncBridge.normalizeControlMessage(payload)))
            require(body.getString("protocol").substringBefore('.') == "1") { "不支持的协议版本" }
            require(body.getString("kind") == StsyncBridge.messageTypeName(type)) { "消息种类与帧类型不一致" }
            if (sessionId.isNotEmpty()) require(body.getString("session_id") == sessionId) { "会话标识不一致" }
            return Frame(type, stream, sequence, payload, body)
        }

        fun authenticate(base: Status): Boolean {
            socket.soTimeout = StsyncBridge.ackTimeoutMs()
            socket.startHandshake()
            val peerCertificate = socket.session.peerCertificates[0] as X509Certificate
            peerPin = digest(peerCertificate.encoded)
            peerId = deviceId(peerCertificate)
            require(peerId != ownId) { "不允许连接本机身份" }
            val helloFrame = readFrame()
            val hello = requireNotNull(helloFrame.control)
            require(helloFrame.type == 1) { "首条消息不是 hello" }
            sessionId = hello.getString("session_id")
            requestId = hello.getString("request_id")
            require(sessionId.isNotEmpty() && requestId.isNotEmpty() && hello.getString("nonce").isNotEmpty())
            require(hello.getString("device_id") == peerId) { "hello 身份与证书不一致" }
            peerCapabilities = parseCapabilities(hello.optJSONArray("capabilities"))
            require(peerCapabilities.contains(CAPABILITY_PROTOCOL_NATIVE)) { "对方设备不支持同步协议，请更新应用" }
            peerName = hello.optString("device_name", "电脑").take(80)
            val previousPin = prefs.getString(peerId, null)
            require(previousPin == null || previousPin == peerPin) { "对方设备证书与已保存的配对记录不一致" }
            sendControl(
                2, "",
                JSONObject()
                    .put("device_id", ownId)
                    .put("device_name", friendlyDeviceName())
                    .put("app_version", APP_VERSION)
                    .put("platform", "android")
                    .put("accepted_nonce", hello.getString("nonce"))
                    .put("pairing_required", previousPin == null)
                    .put("capabilities", capabilityArray())
                    .put("required_capabilities", JSONArray())
                    .put("run_intent_revision", "0"),
            )
            sendControl(3, "")
            val pairRequest = readFrame()
            require(pairRequest.type == 3 && pairRequest.control != null) { "配对请求缺失" }
            socket.soTimeout = StsyncBridge.inactivityTimeoutMs()
            if (previousPin == null) {
                accepted = false
                val latch = CountDownLatch(1)
                approval = latch
                val supportsCode = peerCapabilities.contains(CAPABILITY_IDENTITY_COMPARE)
                val code = if (supportsCode) {
                    requireNotNull(
                        StsyncBridge.confirmationCode(
                            peerPin, digest(own.encoded), sessionId, requestId, hello.getString("nonce"),
                        ),
                    )
                } else {
                    ""
                }
                state.value = base.copy(
                    detail = "允许此电脑连接", pendingPeer = peerPin,
                    confirmationCode = code, pendingName = peerName,
                )
                require(latch.await(60, TimeUnit.SECONDS) && accepted) { "连接确认超时或被拒绝" }
            }
            sendControl(4, "")
            val pairConfirm = readFrame()
            require(pairConfirm.type == 4 && pairConfirm.control != null) { "配对确认缺失" }
            synchronized(this@NativeNode) {
                require(!stopped && session === this@Session)
                val prior = prefs.getString(peerId, null)
                require(prefs.edit().putString(peerId, peerPin).commit())
                if (prior == null || wholeEpochs.getString(peerId, null) == null)
                    require(wholeEpochs.edit().putString(peerId, java.util.UUID.randomUUID().toString()).commit())
                names.edit().putString(peerId, peerName).putLong("last:" + peerId, System.currentTimeMillis()).apply()
                state.value = base.copy(
                    detail = "已连接", peers = prefs.all.keys.sorted(), connectedPeer = peerId,
                    connectedName = peerName, peerCapabilities = peerCapabilities.sorted(),
                )
            }
            return true
        }

        fun loop() {
            push.attach(this, peerName, peerCapabilities)
            synchronized(this@NativeNode) {
                // Authentication can finish just before local revoke/close.
                // Only the still-current authenticated session may mint a token.
                require(!stopped && !closed && session === this@Session && prefs.getString(peerId, null) == peerPin)
                bootstrapConnection = bootstrap.attach(this, peerCapabilities)
            }
            queryBootstrapSource()
            try {
                while (!closed && !socket.isClosed) {
                    val frame = readFrame()
                    if (frame.control == null) {
                        if (frame.type == TYPE_FILE_CHUNK) {
                            val owner = requireNotNull(receiveOwners[frame.streamId]) { "未授权的接收文件流" }
                            if (owner.active) when (owner.kind) {
                                "bootstrap" -> bootstrap.onChunk(requireNotNull(bootstrapConnection), frame.streamId, frame.sequence, frame.payload)
                                "daily" -> push.onChunk(frame.streamId, frame.sequence, frame.payload)
                            }
                        }
                        continue
                    }
                    val body = frame.control!!
                    if (body.has("bootstrap_scope")) {
                        require(frame.type == 7 && body.getString("kind") == "manifest_response")
                        acceptBootstrapSource(body)
                        continue
                    }
                    if (frame.type == 15 && body.optString("task_id").isNotEmpty()) {
                        receiveOwners.replaceAll { _, owner ->
                            if (owner.task == body.getString("task_id")) owner.copy(active = false) else owner
                        }
                    }
                    if (body.has("bootstrap")) {
                        require(body.getString("request_id") == requestId) { "初始化请求关联不一致" }
                        val bootstrapVersion = BootstrapProtocol.wireVersion(body.getJSONObject("bootstrap"))
                        require(BootstrapProtocol.ENABLED && BootstrapProtocol.negotiated(
                            parseCapabilities(capabilityArray()), peerCapabilities, bootstrapVersion)) {
                            "双方未协商该初始化扩展版本"
                        }
                        if (frame.type == 10) {
                            val stream = body.getJSONObject("bootstrap").getInt("stream_id")
                            val owner = requireNotNull(receiveOwners.remove(stream)) { "初始化文件流归属缺失" }
                            require(owner.kind == "bootstrap" && owner.task == body.getString("task_id")) { "初始化文件流归属不一致" }
                            if (!owner.active) continue
                        }
                        bootstrap.onControl(requireNotNull(bootstrapConnection), frame.type, body)
                        continue
                    }
                    when (body.getString("kind")) {
                        "ping" -> sendControl(17, "")
                        "pong" -> Unit
                        "capability_report" -> {
                            synchronized(this@NativeNode) {
                                require(!stopped && !closed && session === this@Session)
                                peerCapabilities = parseCapabilities(body.optJSONArray("capabilities"))
                                bootstrap.updateCapabilities(requireNotNull(bootstrapConnection), peerCapabilities)
                                updatePeerCapabilities(peerId, peerCapabilities)
                                push.updateCapabilities(peerCapabilities)
                            }
                            queryBootstrapSource()
                        }
                        "manifest_request" -> {
                            if (!startManifestWorker(state.value)) {
                                sendError(15, "service_busy", true, "正在读取共享内容，请稍后重试")
                            }
                        }
                        "file_request" -> serveFile(this, state.value, body)
                        "manifest_response" -> push.onManifestResponse(body)
                        "file_end" -> {
                            val stream = body.getInt("stream_id")
                            val owner = requireNotNull(receiveOwners.remove(stream)) { "日常文件流归属缺失" }
                            require(owner.kind == "daily" && owner.task == body.getString("task_id")) { "日常文件流归属不一致" }
                            if (owner.active) push.onFileEnd(body)
                        }
                        "task_result" -> push.onTaskResult(body)
                        "task_status" -> when {
                            body.has("paired_whole") || body.has("paired_file") -> answerPairedWhole(this, body)
                            body.has("paired_sync") -> answerPairedSync(this, body)
                            body.has("attached_extras") -> answerAttachedExtras(this, body)
                            body.optString("request") == "query" -> answerTaskQuery(this, body)
                        }
                        "error" -> push.onError(body)
                        else -> Log.w("STSYNC-NATIVE", "Unhandled control message: " + body.getString("kind"))
                    }
                }
            } finally {
                detachBootstrap()
                push.detach()
            }
        }

        fun detachBootstrap() { bootstrapConnection?.let { bootstrap.detach(it) } }

        override fun close() {
            // Synchronous permission invalidation precedes potentially blocking
            // flush/socket work. Receiver cleanup is queued without waiting.
            synchronized(this@NativeNode) {
                detachBootstrap()
                closed = true
                scopeNonce = null
                if (session === this) sourceSelection.value = null
            }
            manifestWorker?.interrupt()
            runCatching { output.flush() }
            runCatching { socket.close() }
        }
    }

    private data class ReceiveOwner(val kind: String, val task: String, val active: Boolean = true)

    private class Frame(
        val type: Int,
        val streamId: Int,
        val sequence: Int,
        val payload: ByteArray,
        val control: JSONObject?,
    )

    // ---------------------------------------------------------------- discovery ---

    @Synchronized
    private fun publish(port: Int) {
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
        nsd.registerService(
            NsdServiceInfo().apply {
                serviceName = friendlyDeviceName().take(36)
                serviceType = "_stsync._tcp."
                this.port = port
            },
            NsdManager.PROTOCOL_DNS_SD, listener,
        )
    }

    private fun friendlyDeviceName(): String {
        val resolver = context.contentResolver
        val candidates = listOf(
            runCatching { android.provider.Settings.Global.getString(resolver, "device_name") }.getOrNull(),
            runCatching { android.provider.Settings.Secure.getString(resolver, "bluetooth_name") }.getOrNull(),
        )
        candidates.firstOrNull { !it.isNullOrBlank() }?.trim()?.let { return it.take(48) }
        val brand = android.os.Build.BRAND.orEmpty().trim()
        val model = android.os.Build.MODEL.orEmpty().trim()
        val combined = when {
            brand.isEmpty() -> model
            model.startsWith(brand, ignoreCase = true) -> model
            else -> "${brand.replaceFirstChar { it.uppercaseChar() }} $model"
        }
        return combined.ifBlank { "Android 手机" }.take(48)
    }

    @Synchronized
    private fun watchNetwork() {
        if (stopped) return
        val callback = object : ConnectivityManager.NetworkCallback() {
            override fun onLost(network: Network) {
                synchronized(this@NativeNode) {
                    if (stopped) return
                    // Discard the old TLS session immediately. A blocked read
                    // must not occupy the single foreground node after a switch.
                    approval?.countDown()
                    runCatching { session?.close() }
                    state.value = state.value.copy(
                        detail = "Wi-Fi 已断开，请恢复网络并保持应用打开",
                        pendingPeer = "", confirmationCode = "", connectedPeer = "",
                        connectedName = "", peerCapabilities = emptyList(),
                    )
                    push.detach()
                    // Session.close already invalidated its bootstrap token.
                }
            }
        }
        connectivity.registerNetworkCallback(
            NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).build(),
            callback,
        )
        networkCallback = callback
    }

    @Synchronized
    override fun close() {
        stopped = true
        approval?.countDown()
        runCatching { session?.close() }
        session = null
        runCatching { server?.close() }
        server = null
        registration?.let { runCatching { nsd.unregisterService(it) } }
        registration = null
        networkCallback?.let { runCatching { connectivity.unregisterNetworkCallback(it) } }
        networkCallback = null
        state.value = state.value.copy(
            detail = "连接已暂停", port = 0, pendingPeer = "", confirmationCode = "",
            connectedPeer = "", connectedName = "", peerCapabilities = emptyList(),
            certificateIssue = "",
            preparing = false,
        )
    }

    // Stops the background receive worker as well; call when the activity is
    // actually finishing rather than on a temporary pause.
    fun release() {
        close()
        push.shutdown()
        bootstrap.shutdown()
    }

    private fun parseCapabilities(array: JSONArray?): Set<String> {
        if (array == null) return emptySet()
        val result = mutableSetOf<String>()
        for (index in 0 until array.length()) {
            val name = array.optString(index)
            if (name.isNotEmpty() && name.length <= 128) result += name
        }
        return result
    }

    private fun capabilityArray(): JSONArray = JSONArray(
        listOf(
            CAPABILITY_PROTOCOL_NATIVE,
            CAPABILITY_IDENTITY_COMPARE,
            NativePush.CAPABILITY_READ_MANIFEST,
            NativePush.CAPABILITY_READ_CONTENT,
            NativePush.CAPABILITY_RECEIVE_STAGE,
            NativePush.CAPABILITY_TASK_QUERY,
            BootstrapProtocol.SCOPE_CAPABILITY,
        ) + (if (BootstrapProtocol.ENABLED) BootstrapProtocol.SUPPORTED_CAPABILITIES else emptySet()) +
            (if (PairedSyncWire.ENABLED) setOf(PairedSyncWire.CAPABILITY) else emptySet()) +
            (if (PairedWholeEndpoint.LIVE) setOf(PairedWholeEndpoint.CAPABILITY) else emptySet()),
    )

    companion object {
        private const val APP_VERSION = "0.1.0"
        private const val MAX_QUERY_ROWS = 64
        private const val FLAG_CONTROL_JSON = 8
        private const val FLAG_BINARY_PAYLOAD = 16
        private const val TYPE_FILE_CHUNK = 9
        private const val CHUNK_BYTES = 64 * 1024
        private const val CAPABILITY_PROTOCOL_NATIVE = "protocol.native"
        private const val CAPABILITY_IDENTITY_COMPARE = "identity.compare.v1"

        private fun digest(bytes: ByteArray) =
            MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }

        // DER SubjectPublicKeyInfo, matching Qt's public-key export.
        private fun deviceId(certificate: X509Certificate): String = digest(certificate.publicKey.encoded)

        // Protocol task queries use UTC Unix epoch nanoseconds as a decimal string.
        private fun updatedNs(isoUtc: String): String = runCatching {
            val instant = java.time.Instant.parse(isoUtc)
            (instant.epochSecond * 1_000_000_000L + instant.nano).toString()
        }.getOrDefault("0")

        private fun isStrictLanAddress(addr: java.net.InetAddress?): Boolean {
            if (addr == null) return false
            if (addr.isLoopbackAddress || addr.isLinkLocalAddress || addr.isSiteLocalAddress) return true
            val raw = addr.address
            if (raw.size == 16) {
                val first = raw[0].toInt() and 0xFF
                // IPv6 ULA fc00::/7
                if ((first and 0xFE) == 0xFC) return true
            }
            return false
        }
    }
}
