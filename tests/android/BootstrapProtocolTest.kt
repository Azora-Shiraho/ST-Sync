package stsync.android

import java.security.MessageDigest
import org.json.JSONObject

fun main(args: Array<String>) {
    val scope = BootstrapProtocol.Scope("peer", "job", "mapping", "root", "", setOf("source", "user_data"), 1000, 1000)
    check(scope.digest() == BootstrapFiles.digest("{\"categories\":[\"source\",\"user_data\"],\"mapping_id\":\"mapping\",\"root_id\":\"root\",\"source_relative\":\"\"}".toByteArray()))
    check(scope.digest() == scope.copy(maxBytes = 9000, maxFileBytes = 4000).digest())
    check(scope.digest() != scope.copy(categories = setOf("source")).digest())
    check(scope.digest() != scope.copy(mapping = "elsewhere").digest())
    for (invalid in listOf<Any>(0, -1, 1.0, "01", "-1", "9223372036854775808", " 1", "1.0", "")) {
        check(runCatching { BootstrapProtocol.decimal(JSONObject().put("n", invalid), "n") }.isFailure)
    }
    check(BootstrapProtocol.decimal(JSONObject().put("n", "9223372036854775807"), "n") == Long.MAX_VALUE)
    for (invalid in listOf("CON.txt", "aux", "LPT9.json", "COM0", "LPT0", "bad\ud800", "data/.git/index", "data/node_modules/a", "a?b", "a|b", "a".repeat(256))) {
        check(runCatching { BootstrapProtocol.path(invalid) }.isFailure) { invalid }
    }
    check(BootstrapProtocol.path("logs/user.txt") == "logs/user.txt")
    check(BootstrapProtocol.path("npm-cache/user.txt") == "npm-cache/user.txt")
    val e = BootstrapProtocol.Entry(0, "server.js", "source", "source", 3, BootstrapFiles.digest("abc".toByteArray()))
    check(BootstrapProtocol.entry(e.json()) == e)
    check(runCatching { BootstrapProtocol.entry(e.json().put("size_bytes", 3)) }.isFailure)
    check(runCatching { BootstrapProtocol.entry(e.json().put("object_id", 3)) }.isFailure)
    check(runCatching { BootstrapProtocol.entry(e.json().put("extra", true)) }.isFailure)
    check(BootstrapProtocol.canonical(JSONObject().put("中文", "行\n\t\"\\").put("a", "é")) == "{\"a\":\"é\",\"中文\":\"行\\n\\t\\\"\\\\\"}")
    for (count in listOf(5000, 100000)) {
        // Exercise the exact canonical entry writer with a 32-entry maximum live page.
        // This is a protocol-memory check, not an Android SQLite/device claim.
        val digest = MessageDigest.getInstance("SHA-256")
        var previous = ""
        var seen = 0
        for (start in 0 until count step 32) {
            val page = (start until minOf(start + 32, count)).map { i ->
                e.copy(id = i.toLong(), path = "data/%06d.json".format(i), category = "user_data")
            }
            check(page.size <= 32)
            for (entry in page) {
                val parsed = BootstrapProtocol.entry(entry.json())
                val key = BootstrapProtocol.key(parsed.path)
                check(previous.isEmpty() || BootstrapProtocol.compare(previous, key) < 0)
                digest.update((parsed.canonical() + "\n").toByteArray())
                previous = key; seen++
            }
        }
        check(seen == count)
        println("$count entries, bounded 32-entry pages: ${BootstrapProtocol.hex(digest)}")
    }
    require(args.size == 1) { "pass the shared bootstrap v1 fixture path" }
    val fixture = JSONObject(java.io.File(args[0]).readText())
    val prepare = fixture.getJSONObject("prepare").getJSONObject("bootstrap")
    val ready = fixture.getJSONObject("ready").getJSONObject("bootstrap")
    val fixtureScope = BootstrapProtocol.Scope("peer", prepare.getString("job_id"), prepare.getString("mapping_id"),
        prepare.getString("root_id"), prepare.getString("source_relative"), setOf("source"),
        BootstrapProtocol.decimal(prepare, "max_bytes"), BootstrapProtocol.decimal(prepare, "max_file_bytes"))
    check(fixtureScope.digest() == ready.getString("scope_digest"))
    val fixtureEntries = fixture.getJSONObject("page").getJSONObject("bootstrap").getJSONArray("entries")
    val fixtureDigest = MessageDigest.getInstance("SHA-256")
    for (i in 0 until fixtureEntries.length()) {
        val entry = BootstrapProtocol.entry(fixtureEntries.getJSONObject(i))
        fixtureDigest.update((entry.canonical() + "\n").toByteArray(Charsets.UTF_8))
    }
    check(BootstrapProtocol.hex(fixtureDigest) == ready.getString("index_digest"))
    println("Shared C++/Kotlin bootstrap fixture scope/index digests match")
    check(!BootstrapProtocol.RELEASE_ENABLED)
    println("Bootstrap canonical scope, strict decimals, paths, entries, and capability gate passed")
}
