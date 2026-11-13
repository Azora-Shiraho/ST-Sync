package stsync.android

import java.io.File
import java.security.MessageDigest
import org.json.JSONObject

fun main(args: Array<String>) {
    require(args.size == 1) { "pass tests/fixtures/bootstrap/v2-codec.json" }
    val golden = JSONObject(File(args[0]).readText())
    val scope = BootstrapProtocol.Scope("peer", "job", "mapping", "root", "", setOf("source", "other"),
        1000, 1000, version = 2, treePolicy = BootstrapProtocol.TREE_POLICY_V2)
    check(scope.digest() == golden.getString("scope_digest"))
    check(scope.copy(version = 1, treePolicy = "").digest() != scope.digest())
    check(scope.copy(maxBytes = 8000).digest() == scope.digest())
    for (bad in listOf(scope.copy(version = 1), scope.copy(treePolicy = ""), scope.copy(treePolicy = "unknown"), scope.copy(version = 3))) {
        check(runCatching { bad.digest() }.isFailure)
    }
    check(BootstrapProtocol.wireVersion(golden) == 2)
    for (bad in listOf(JSONObject().put("version", 2), JSONObject().put("version", "2").put("tree_policy", BootstrapProtocol.TREE_POLICY_V2),
        JSONObject().put("version", 1).put("tree_policy", ""), JSONObject().put("version", 3))) {
        check(runCatching { BootstrapProtocol.wireVersion(bad) }.isFailure)
    }
    val v1 = setOf(BootstrapProtocol.CAPABILITY); val v2 = setOf(BootstrapProtocol.CAPABILITY_V2)
    check(BootstrapProtocol.negotiated(v1, v1))
    check(BootstrapProtocol.negotiated(v2, v2, 2))
    check(!BootstrapProtocol.negotiated(v1, v2, 2))
    check(!BootstrapProtocol.negotiated(v2, v1, 2))
    check(!BootstrapProtocol.negotiated(v2, v2, 1))
    check(!BootstrapProtocol.negotiated(v2, v2, 3))
    for (path in listOf(".git/config", "node_modules/a.js", "data/.cache/a", "__pycache__/a")) {
        check(BootstrapProtocol.pathV2(path) == path)
        check(runCatching { BootstrapProtocol.path(path) }.isFailure)
    }
    for (path in listOf(".stsync/private", "data/_sync-report/a", "../a", "/root", "a:b", "a\\b", "a?b", "NUL.txt", "trailing.", "a\ud800")) {
        check(runCatching { BootstrapProtocol.pathV2(path) }.isFailure) { path }
    }
    val entries = golden.getJSONArray("entries"); val canonical = golden.getJSONArray("entry_canonical")
    val hash = MessageDigest.getInstance("SHA-256")
    for (i in 0 until entries.length()) {
        val value = entries.getJSONObject(i); val entry = BootstrapProtocol.entry(value, 2)
        check(entry.canonical(2) == canonical.getString(i))
        check(BootstrapProtocol.entry(entry.json(2), 2) == entry)
        check(runCatching { BootstrapProtocol.entry(value) }.isFailure)
        if (entry.kind == "directory") check(runCatching { entry.json() }.isFailure)
        else check(runCatching { BootstrapProtocol.entry(entry.json()) }.isFailure)
        check(runCatching { BootstrapProtocol.entry(JSONObject(value.toString()).put("unknown", true), 2) }.isFailure)
        hash.update((entry.canonical(2) + "\n").toByteArray(Charsets.UTF_8))
        if (entry.kind == "directory") {
            check(entry.objectId.isEmpty() && entry.digest.isEmpty() && entry.size == 0L)
            check(entry.json(2).length() == 4)
            check(runCatching { entry.copy(size = 1).json(2) }.isFailure)
            check(runCatching { entry.copy(digest = "sha256:" + "0".repeat(64)).json(2) }.isFailure)
        }
    }
    check(BootstrapProtocol.hex(hash) == golden.getString("index_digest"))
    val totals = BootstrapProtocol.totals(golden.getJSONObject("totals"), 2)
    check(totals == BootstrapProtocol.Totals(3, 1, 2, 3))
    check(runCatching { BootstrapProtocol.totals(golden.getJSONObject("totals")) }.isFailure)
    check(runCatching { BootstrapProtocol.totals(JSONObject(golden.getJSONObject("totals").toString()).put("total_directories", "3"), 2) }.isFailure)
    check(runCatching { BootstrapProtocol.entry(JSONObject(entries.getJSONObject(2).toString()).put("kind", "symlink"), 2) }.isFailure)
    check(!BootstrapProtocol.RELEASE_ENABLED)
    println("Bootstrap v2 codec golden, strict kinds, preserved dependency paths, totals and bilateral negotiation passed; release remains disabled")
}
