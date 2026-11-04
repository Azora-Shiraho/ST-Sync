package stsync.android

import java.io.File
import org.json.JSONObject
import stsync.bridge.StsyncBridge

fun main(args: Array<String>) {
    StsyncBridge.load()
    val directory = File(args.single())
    val fixtures = directory.listFiles()!!.filter { it.extension == "json" }.sortedBy { it.name }
    require(fixtures.isNotEmpty())
    for (fixture in fixtures) {
        val input = fixture.readText()
        val expected = JSONObject(input)
        val actual = JSONObject(requireNotNull(StsyncBridge.normalizeControlMessage(input.toByteArray(Charsets.UTF_8))) { fixture.name })
        check(actual.has("bootstrap")) { "JNI dropped bootstrap: ${fixture.name}" }
        check(BootstrapProtocol.canonical(actual.getJSONObject("bootstrap")) == BootstrapProtocol.canonical(expected.getJSONObject("bootstrap"))) { fixture.name }
        check(actual.getString("task_id") == expected.getString("task_id"))
    }
    println("${fixtures.size} actual Kotlin/JNI bootstrap roundtrips preserved extension and task identity")
}
