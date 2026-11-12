package stsync.android

import java.io.IOException
import java.nio.ByteBuffer
import java.nio.charset.CodingErrorAction
import org.json.JSONObject

object EmbeddedNode {
    init { System.loadLibrary("stsync_node_host") }
    external fun run(root: String, script: String): Int
    /** Dedicated service process only; run once, on its runtime thread. */
    external fun runPrivate(root: String, script: String): Int
    external fun requestStop()
    const val PRIVATE_NOT_STARTED = 0
    const val PRIVATE_STARTING = 1
    const val PRIVATE_READY = 2
    const val PRIVATE_CLOSED = 3
    external fun privateChannelState(): Int
    /** Signals only an entered private invocation, never normal/tool/preparation. */
    external fun terminatePrivate(force: Boolean): Boolean
    external fun closePrivate()
    private external fun sendPrivateBytes(value: ByteArray, timeoutMs: Int): Boolean
    private external fun readPrivateBytes(timeoutMs: Int): ByteArray?

    /** Off the UI thread. A failed/partial write closes the channel, never retries. */
    fun sendPrivateMessage(message: JSONObject, timeoutMs: Int = 1000): Boolean {
        require(timeoutMs in 1..30000 && !message.has("cmd"))
        val bytes = message.toString().toByteArray(Charsets.UTF_8)
        require(bytes.size in 1..4096)
        return sendPrivateBytes(bytes, timeoutMs)
    }
    /** Null means timeout; closure or malformed framing is a failure, not success. */
    fun readPrivateMessage(timeoutMs: Int = 1000): JSONObject? {
        require(timeoutMs in 1..30000)
        val bytes = readPrivateBytes(timeoutMs) ?: return null
        try {
            val text = Charsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(bytes)).toString()
            val result = JSONObject(text)
            require(!result.has("cmd"))
            return result
        } catch (error: Exception) {
            closePrivate()
            throw IOException("Invalid private Node message", error)
        }
    }
}
