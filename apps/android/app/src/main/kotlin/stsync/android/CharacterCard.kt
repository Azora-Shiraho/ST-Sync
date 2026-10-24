package stsync.android

import org.json.JSONObject
import java.io.DataInputStream
import java.io.File
import java.util.Base64
import java.util.zip.CRC32

// Checks the same V1/V2/V3 metadata envelopes as the desktop adapter.
object CharacterCard {
    fun validate(file: File): Boolean = runCatching {
        require(file.length() in 45..(32L * 1024 * 1024))
        DataInputStream(file.inputStream().buffered()).use { input ->
            val signature = ByteArray(8).also { input.readFully(it) }
            require(signature.contentEquals(byteArrayOf(-119,80,78,71,13,10,26,10)))
            var first = true
            var ended = false
            val metadata = mutableMapOf<String, String>()
            while (!ended) {
                val size = input.readInt()
                require(size in 0..(32 * 1024 * 1024))
                val type = ByteArray(4).also { input.readFully(it) }
                val name = String(type, Charsets.US_ASCII)
                if (first) require(name == "IHDR" && size == 13)
                else require(name != "IHDR")
                first = false
                val bytes = ByteArray(size).also { input.readFully(it) }
                val crc = CRC32().apply { update(type); update(bytes) }
                require(input.readInt().toLong().and(0xffffffffL) == crc.value)
                if (name == "tEXt") {
                    val separator = bytes.indexOf(0)
                    if (separator > 0) {
                        val key = String(bytes, 0, separator, Charsets.ISO_8859_1)
                        if (key == "chara" || key == "ccv3") {
                            require(!metadata.containsKey(key))
                            metadata[key] = String(bytes, separator + 1, size - separator - 1, Charsets.US_ASCII)
                        }
                    }
                }
                if (name == "IEND") { require(size == 0); ended = true }
            }
            require(input.read() == -1)
            val encoded = metadata["ccv3"] ?: metadata["chara"] ?: error("missing character metadata")
            val card = JSONObject(String(Base64.getDecoder().decode(encoded), Charsets.UTF_8))
            when (card.optString("spec")) {
                "chara_card_v3" -> require(card.optString("spec_version").toDouble().let { it >= 3 && it < 4 } && card.optJSONObject("data") != null)
                "chara_card_v2" -> {
                    require(card.optString("spec_version") == "2.0")
                    val data = card.getJSONObject("data")
                    require(listOf("name", "description", "personality", "scenario", "first_mes", "mes_example", "creator_notes", "system_prompt", "post_history_instructions", "alternate_greetings", "tags", "creator", "character_version", "extensions").all(data::has))
                    require(data.optJSONArray("alternate_greetings") != null && data.optJSONArray("tags") != null && data.optJSONObject("extensions") != null)
                    if (data.has("character_book") && !data.isNull("character_book")) {
                        val book = data.getJSONObject("character_book")
                        require(book.optJSONObject("extensions") != null && book.optJSONArray("entries") != null)
                    }
                }
                else -> require(listOf("name", "description", "personality", "scenario", "first_mes", "mes_example").all(card::has))
            }
        }
        true
    }.getOrDefault(false)
}
