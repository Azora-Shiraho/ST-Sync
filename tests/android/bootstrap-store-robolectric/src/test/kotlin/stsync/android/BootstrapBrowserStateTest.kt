package stsync.android

import org.json.JSONObject
import org.json.JSONArray
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
class BootstrapBrowserStateTest {
    private val binding = BootstrapBrowserState.Binding("boot", "job", "alice", "chat", "instance", "doc", "nonce")
    private fun envelope(payload: JSONObject = JSONObject().put("composerDraft", "草稿")
        .put("tokenCounts", JSONObject().put("1-123+0", 42))
        .put("itemizedPrompts", JSONArray().put(JSONObject().put("mesId", 1).put("rawPrompt", "prompt")))): JSONObject {
        val raw = payload.toString(); val bytes = raw.toByteArray()
        return JSONObject().put("schema", 1).put("kind", "stsync-browser-state-v1")
            .put("binding", JSONObject(binding.fields())).put("payloadJson", raw).put("payloadBytes", bytes.size)
            .put("sha256", BootstrapFiles.digest(bytes).removePrefix("sha256:"))
    }
    private fun rejects(value: JSONObject) = assertTrue(runCatching { BootstrapBrowserState.validate(value.toString().toByteArray(), binding) }.isFailure)
    @Test fun validatesFixedDraftAndNonCredentialCounts() {
        val value = envelope(); val result = BootstrapBrowserState.validate(value.toString().toByteArray(), binding)
        assertEquals(value.getString("payloadJson"), result.payloadJson)
    }
    @Test fun rejectsUnknownAuthenticationFieldsAndBadDigest() {
        rejects(envelope().put("cookie", "secret"))
        rejects(envelope().put("sha256", "0".repeat(64)))
        rejects(envelope(JSONObject().put("composerDraft", "").put("tokenCounts", JSONObject().put("access_token", 1)).put("itemizedPrompts", JSONArray())))
        rejects(envelope(JSONObject().put("composerDraft", "").put("tokenCounts", JSONObject()).put("itemizedPrompts", JSONArray().put(JSONObject().put("mesId", 1).put("apiKey", "secret")))))
    }
    @Test fun rejectsMismatchedEveryBindingAndOversizeDraft() {
        for (key in binding.fields().keys) rejects(envelope().apply { getJSONObject("binding").put(key, "wrong") })
        rejects(envelope(JSONObject().put("composerDraft", "x".repeat(1024 * 1024 + 1)).put("tokenCounts", JSONObject()).put("itemizedPrompts", JSONArray())))
    }
    @Test fun rejectsDuplicateFieldsAndMalformedUtf8() {
        val raw = envelope().toString().replace("\"schema\":1", "\"schema\":1,\"schema\":1")
        assertTrue(runCatching { BootstrapBrowserState.validate(raw.toByteArray(), binding) }.isFailure)
        assertTrue(runCatching { BootstrapBrowserState.validate(byteArrayOf(0xc3.toByte(), 0x28), binding) }.isFailure)
    }
}
