package stsync.android

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.util.function.BooleanSupplier
import stsync.bridge.StsyncBridge

/** Owns paged snapshots and the phone-side durable result, not the old daily share. */
internal class PairedWholeEndpoint(private val context: Context) {
    data class Scope(val peer: String, val pin: String, val epoch: String, val grant: PairedWholeDataGrant.Grant)
    data class Job(
        val id: String, val generation: Long, val pcMapping: String, val pcRoot: String,
        val phoneMapping: String, val phoneRoot: String, val remote: List<String>, val local: List<String>,
    ) {
        val matched get() = local.filter(remote.toSet()::contains)
    }
    data class Snapshot(val identity: String, val rows: JSONArray, val held: Int)
    private data class Result(val before: Job, val pcFinal: String, val phoneFinal: String, val outcome: String)
    private class Refused(val code: String) : IllegalStateException(code)

    private val receipts = context.getSharedPreferences("paired-whole-outcomes-v1", Context.MODE_PRIVATE)
    private var scopeHeld: Scope? = null
    private var job: Job? = null
    private var snapshot: Snapshot? = null
    private var scanIncludeCache: Boolean = false

    fun resolve(outer: JSONObject, scope: Scope, current: () -> Boolean, stopped: () -> Boolean,
                commitAuthorized: ((() -> Unit) -> Unit), cleanFinishAllowed: (Job, Boolean) -> Boolean): JSONObject {
        // The typed shared JSON decoder has already validated the entire control body.
        val wire = outer.getJSONObject("paired_whole")
        val op = wire.getString("op")
        val base = JSONObject().put("id", wire.getString("id")).put("job", wire.getString("job"))
            .put("generation", wire.getString("generation")).put("policy", POLICY)
            .put("pc_mapping", wire.getString("pc_mapping")).put("pc_root", wire.getString("pc_root"))
        fun denied(code: String) = JSONObject().put("op", "reject").put("reason", code)
            .put("id", wire.getString("id")).put("job", wire.getString("job"))
            .put("generation", wire.getString("generation")).put("policy", POLICY)
            .put("pc_mapping", wire.getString("pc_mapping")).put("pc_root", wire.getString("pc_root"))
        return try {
            require(current())
            val answer = when (op) {
                "open" -> RuntimeLease.exclusive(context) { open(base, wire, scope, current, stopped, commitAuthorized) }
                "scan" -> RuntimeLease.exclusive(context) { scan(base, wire, scope, current, stopped) }
                "seal" -> RuntimeLease.exclusive(context) { seal(base, wire, scope, current, stopped,
                    commitAuthorized, cleanFinishAllowed) }
                "result_query" -> query(base, wire, scope, current)
                else -> denied("invalid_frame")
            }
            // Reject late results after pairing/reconfiguration; an old reply
            // never adopts a newer session's authority.
            if (current()) answer else denied("scope_changed")
        } catch (error: Refused) {
            denied(error.code)
        } catch (_: Exception) {
            denied("storage_unavailable")
        }
    }

    private fun open(base: JSONObject, wire: JSONObject, scope: Scope, current: () -> Boolean,
                     stopped: () -> Boolean, commitAuthorized: ((() -> Unit) -> Unit)): JSONObject {
        if (!stopped()) throw Refused("runtime_active")
        val root = scope.grant.scope.data.absolutePath
        val local = StsyncBridge.nativePairedRoster(root, BooleanSupplier { current() && stopped() })
            ?.let { names(JSONArray(it)) } ?: throw Refused("scope_changed")
        val remote = names(wire.getJSONArray("accounts"))
        val created = binding(scope, wire, local, remote, false)
        val key = receiptKey(scope, created)
        val reserved = receipts.getString("$key/fence", null)?.let { JSONObject(it) }
        if (reserved != null) {
            val obsolete = reserved.getString("generation").toLong()
            if (created.generation < obsolete || (created.generation == obsolete &&
                    (reserved.getString("job") != created.id || !catalogMatches(reserved, created))))
                throw Refused("scope_changed")
        }
        commitAuthorized {
            if (reserved == null || created.generation > reserved.getString("generation").toLong()) {
                val row = putBinding(JSONObject(), created)
                    .put("remote", JSONArray(remote)).put("local", JSONArray(local))
                check(receipts.edit().putString("$key/fence", row.toString()).commit())
            }
            scopeHeld = scope
            job = created
            snapshot = null
            scanIncludeCache = false
        }
        return putBinding(base, created).put("op", "roster").put("accounts", JSONArray(local))
    }

    private fun scan(base: JSONObject, wire: JSONObject, scope: Scope,
                     current: () -> Boolean, stopped: () -> Boolean): JSONObject {
        val bound = active(scope, wire)
        if (!stopped()) throw Refused("runtime_active")
        val starting = !wire.has("snapshot")
        val offset = wire.getString("offset").toInt()
        val state = if (starting) {
            require(offset == 0)
            val includeCache = wire.optBoolean("include_cache", false)
            scanIncludeCache = includeCache
            observe(scope, bound, includeCache, current, stopped).also { snapshot = it }
        } else snapshot?.takeIf { it.identity == wire.getString("snapshot") }
            ?: throw Refused("scope_changed")
        require(offset in 0..state.rows.length())
        val rows = JSONArray()
        for (i in offset until minOf(offset + PAGE, state.rows.length())) rows.put(state.rows.getJSONArray(i))
        return putBinding(base, bound).put("op", "page").put("snapshot", state.identity)
            .put("offset", offset.toString()).put("total", state.rows.length().toString())
            .put("held", state.held.toString()).put("entries", rows)
    }

    private fun seal(base: JSONObject, wire: JSONObject, scope: Scope, current: () -> Boolean,
                     stopped: () -> Boolean, commitAuthorized: ((() -> Unit) -> Unit),
                     cleanFinishAllowed: (Job, Boolean) -> Boolean): JSONObject {
        val bound = active(scope, wire)
        val key = receiptKey(scope, bound)
        val result = Result(bound, wire.getString("pc_final"), wire.getString("phone_final"), wire.getString("outcome"))
        val existing = receipts.getString("$key/final", null)?.let { saved ->
            val objectRow = JSONObject(saved)
            if (jobMatches(objectRow, bound)) objectRow else null
        }
        if (existing != null) {
            if (existing.getString("pc_final") != result.pcFinal ||
                existing.getString("phone_final") != result.phoneFinal ||
                existing.getString("outcome") != result.outcome) throw Refused("result_changed")
            return answer(base, result)
        }
        if (!stopped() || !cleanFinishAllowed(bound, result.outcome == "partial")) throw Refused("result_pending")
        val checked = observe(scope, bound, scanIncludeCache, current, stopped)
        if (checked.identity != result.phoneFinal ||
            (checked.held != 0 && result.outcome == "complete")) throw Refused("result_changed")
        val row = answer(JSONObject(), result)
        commitAuthorized {
            if (!stopped() || !cleanFinishAllowed(bound, result.outcome == "partial")) throw Refused("result_pending")
            check(receipts.edit().putString("$key/final", row.toString()).commit())
        }
        return answer(base, result)
    }

    private fun query(base: JSONObject, wire: JSONObject, scope: Scope, current: () -> Boolean): JSONObject {
        val fromWire = binding(scope, wire, emptyList(), emptyList(), true)
        val key = receiptKey(scope, fromWire)
        val saved = receipts.getString("$key/final", null)?.let { JSONObject(it) }
        val found = saved?.takeIf { jobMatches(it, fromWire) }
        require(current())
        if (found == null) return putBinding(base, fromWire).put("op", "result").put("outcome", "missing")
        return answer(base, Result(fromWire, found.getString("pc_final"), found.getString("phone_final"),
            found.getString("outcome")))
    }

    fun fileAuthorization(scope: Scope, current: () -> Boolean, stopped: () -> Boolean): PairedWholeFiles.Authorization? {
        val selected = job ?: return null
        if (scopeHeld != scope || !current()) return null
        val closed = receipts.getString("${receiptKey(scope, selected)}/final", null)
            ?.let { jobMatches(JSONObject(it), selected) } ?: false
        return PairedWholeFiles.Authorization(scope, selected, snapshot, current, stopped, closed)
    }

    private fun active(scope: Scope, wire: JSONObject): Job {
        val currentJob = job ?: throw Refused("scope_changed")
        if (scope != scopeHeld || !jobMatches(wire, currentJob)) throw Refused("scope_changed")
        return currentJob
    }

    private fun observe(scope: Scope, bound: Job, includeCache: Boolean, current: () -> Boolean, stopped: () -> Boolean): Snapshot {
        val matched = JSONArray(bound.matched).toString()
        val data = StsyncBridge.nativePairedInventory(scope.grant.scope.data.absolutePath,
            JSONArray(bound.local).toString(), matched, BooleanSupplier { current() && stopped() }, includeCache)
            ?: throw Refused(if (StsyncBridge.lastErrorDetail() == "quota_exceeded") "quota_exceeded" else "scope_changed")
        val parsed = JSONObject(data)
        val rows = parsed.getJSONArray("entries")
        val held = parsed.getInt("held")
        val digest = StsyncBridge.nativePairedInventoryId(bound.pcMapping, bound.pcRoot, bound.phoneMapping,
            bound.phoneRoot, true, matched, rows.toString(), held) ?: throw Refused("manifest_invalid")
        return Snapshot(digest, rows, held)
    }

    private fun binding(scope: Scope, wire: JSONObject, local: List<String>, remote: List<String>,
                        verifyRoot: Boolean): Job {
        if (verifyRoot && (wire.getString("phone_mapping") != scope.grant.mapping ||
                wire.getString("phone_root") != scope.grant.root)) throw Refused("scope_changed")
        return Job(wire.getString("job"), wire.getString("generation").toLong(), wire.getString("pc_mapping"),
            wire.getString("pc_root"), scope.grant.mapping, scope.grant.root, remote, local)
    }

    private fun jobMatches(row: JSONObject, b: Job) =
        row.getString("job") == b.id && row.getString("generation") == b.generation.toString() &&
            row.getString("pc_mapping") == b.pcMapping && row.getString("pc_root") == b.pcRoot &&
            row.getString("phone_mapping") == b.phoneMapping && row.getString("phone_root") == b.phoneRoot

    private fun catalogMatches(row: JSONObject, b: Job) =
        row.getString("pc_mapping") == b.pcMapping && row.getString("pc_root") == b.pcRoot &&
            names(row.getJSONArray("remote")) == b.remote && names(row.getJSONArray("local")) == b.local

    private fun names(rows: JSONArray) = (0 until rows.length()).map(rows::getString)

    private fun putBinding(o: JSONObject, b: Job) = o.put("job", b.id).put("generation", b.generation.toString())
        .put("pc_mapping", b.pcMapping).put("pc_root", b.pcRoot).put("phone_mapping", b.phoneMapping)
        .put("phone_root", b.phoneRoot)

    private fun answer(out: JSONObject, result: Result) = putBinding(out, result.before)
        .put("op", "result").put("pc_final", result.pcFinal).put("phone_final", result.phoneFinal)
        .put("outcome", result.outcome)

    private fun receiptKey(scope: Scope, binding: Job) = NativeInbox.sha256Hex(
        listOf(scope.peer, scope.pin, scope.epoch, binding.pcMapping, binding.pcRoot,
            binding.phoneMapping, binding.phoneRoot).joinToString("\u0000").toByteArray(Charsets.UTF_8))

    companion object {
        const val CAPABILITY = "sync.paired.whole.v1"
        const val POLICY = "tavern.instance-portable.v1"
        const val PAGE = 24
        // Enabled only in a build that owns the full batch writes and matching
        // receipt semantics, never merely because the page codec is available.
        const val LIVE = BuildConfig.PAIRED_WHOLE_ENABLED
    }
}
