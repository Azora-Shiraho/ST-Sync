package stsync.android

import org.json.JSONArray
import org.json.JSONObject
import org.json.JSONTokener
import java.nio.ByteBuffer
import java.nio.charset.CodingErrorAction

/** Browser values are data, never authority to select a user, origin, or instance. */
internal object BootstrapBrowserState {
    const val PATH = "stsync-browser-state.sidecar.json"
    const val MAX_PAYLOAD = 8 * 1024 * 1024
    const val MAX_ENVELOPE = MAX_PAYLOAD
    data class Binding(val bootId: String, val job: String, val user: String, val chatId: String,
        val instance: String, val document: String, val nonce: String) {
        fun fields() = mapOf("bootId" to bootId, "job" to job, "user" to user, "chatId" to chatId,
            "instance" to instance, "document" to document, "nonce" to nonce)
    }
    class Validated internal constructor(val bytes: ByteArray, val payloadJson: String, val sha256: String)
    private fun keys(value: JSONObject, expected: Set<String>) {
        require(value.keys().asSequence().toSet() == expected) { "Browser state contains unknown or missing fields" }
    }
    private fun text(value: JSONObject, key: String) = value.get(key) as? String ?: error("Browser state field is not text")
    private fun utf8(value: String): ByteArray {
        require(Charsets.UTF_8.newEncoder().canEncode(value)) { "Browser state contains invalid Unicode" }
        return value.toByteArray(Charsets.UTF_8)
    }
    private fun objectValue(value: String): JSONObject {
        // Bound nesting before invoking the platform parser, including hostile input.
        var depth = 0; var quoted = false; var escaped = false
        for (c in value) {
            if (quoted) { if (escaped) escaped = false else if (c == '\\') escaped = true else if (c == '"') quoted = false }
            else when (c) { '"' -> quoted = true; '{', '[' -> { depth++; require(depth <= 32) }; '}', ']' -> { depth--; require(depth >= 0) } }
        }
        require(depth == 0 && !quoted)
        android.util.JsonReader(java.io.StringReader(value)).use { strict ->
            strict.isLenient = false
            fun scan(level: Int) {
                require(level <= 32)
                when (strict.peek()) {
                    android.util.JsonToken.BEGIN_OBJECT -> {
                        strict.beginObject(); val seen = HashSet<String>()
                        while (strict.hasNext()) { require(seen.add(strict.nextName())) { "Duplicate browser state key" }; scan(level + 1) }
                        strict.endObject()
                    }
                    android.util.JsonToken.BEGIN_ARRAY -> { strict.beginArray(); while (strict.hasNext()) scan(level + 1); strict.endArray() }
                    android.util.JsonToken.STRING, android.util.JsonToken.NUMBER -> strict.nextString()
                    android.util.JsonToken.BOOLEAN -> strict.nextBoolean()
                    android.util.JsonToken.NULL -> strict.nextNull()
                    else -> error("Invalid browser state JSON")
                }
            }
            scan(0); require(strict.peek() == android.util.JsonToken.END_DOCUMENT)
        }
        val reader = JSONTokener(value)
        val result = reader.nextValue() as? JSONObject ?: error("Browser state must be an object")
        require(reader.nextClean() == '\u0000') { "Trailing browser state bytes" }
        return result
    }
    fun validate(bytes: ByteArray, expected: Binding): Validated {
        require(bytes.size in 1..MAX_ENVELOPE)
        val input = Charsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
            .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString()
        val envelope = objectValue(input)
        keys(envelope, setOf("schema", "kind", "binding", "payloadJson", "payloadBytes", "sha256"))
        require(envelope.get("schema") is Int && envelope.getInt("schema") == 1)
        require(text(envelope, "kind") == "stsync-browser-state-v1")
        val binding = envelope.getJSONObject("binding")
        keys(binding, expected.fields().keys)
        expected.fields().forEach { (key, value) ->
            require(value.isNotEmpty() && utf8(value).size <= 4096 && value.none { it.code < 32 || it.code == 127 })
            require(text(binding, key) == value) { "Browser state source binding mismatch" }
        }
        val payloadJson = text(envelope, "payloadJson"); val payloadBytes = utf8(payloadJson)
        require(payloadBytes.size <= MAX_PAYLOAD)
        require(envelope.get("payloadBytes") is Int && envelope.getInt("payloadBytes") == payloadBytes.size)
        val digest = text(envelope, "sha256")
        require(digest.matches(Regex("[0-9a-f]{64}")) && BootstrapFiles.digest(payloadBytes) == "sha256:$digest")
        val payload = objectValue(payloadJson)
        keys(payload, setOf("composerDraft", "tokenCounts", "itemizedPrompts"))
        require(utf8(text(payload, "composerDraft")).size <= 1024 * 1024)
        val counts = payload.getJSONObject("tokenCounts")
        require(counts.length() <= 100000)
        counts.keys().forEach { key ->
            require(key.matches(Regex("^[0-9]{1,3}-[0-9]{1,40}\\+[0-9]+(?:\\.[0-9]+)?$")))
            val count = counts.get(key) as? Number ?: error("Token count is not numeric")
            require(count.toDouble().isFinite() && count.toDouble() in 0.0..9007199254740991.0)
        }
        validatePrompts(payload.getJSONArray("itemizedPrompts"))
        return Validated(bytes.copyOf(), payloadJson, digest)
    }
    private fun validatePrompts(prompts: JSONArray) {
        require(prompts.length() <= 10000)
        val strings = setOf("rawPrompt", "allAnchors", "chatInjects", "summarizeString", "authorsNoteString",
            "smartContextString", "chatVectorsString", "dataBankVectorsString", "worldInfoString", "storyString",
            "beforeScenarioAnchor", "afterScenarioAnchor", "examplesString", "mesSendString", "generatedPromptCache",
            "promptBias", "finalPrompt", "charDescription", "charPersonality", "scenarioText", "main_api", "instruction",
            "userPersona", "tokenizer", "presetName")
        val numbers = setOf("mesId", "this_max_context", "padding", "messagesCount", "examplesCount", "oaiStartTokens",
            "oaiPromptTokens", "oaiBiasTokens", "oaiNudgeTokens", "oaiJailbreakTokens", "oaiImpersonateTokens",
            "oaiExamplesTokens", "oaiConversationTokens", "oaiNsfwTokens", "oaiMainTokens", "oaiTotalTokens")
        for (i in 0 until prompts.length()) {
            val row = prompts.getJSONObject(i)
            require(row.has("mesId"))
            row.keys().forEach { key ->
                when (key) {
                    in strings -> utf8(text(row, key))
                    in numbers -> {
                        val number = row.get(key) as? Number ?: error("Prompt number required")
                        val n = number.toDouble()
                        require(n.isFinite() && kotlin.math.abs(n) <= 9007199254740991.0)
                        if (key == "mesId") require(n >= 0 && n == kotlin.math.floor(n))
                    }
                    else -> error("Unknown prompt field")
                }
            }
        }
    }
}
