package stsync.android

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract as Documents
import org.json.JSONObject
import stsync.bridge.StsyncBridge
import java.io.InputStream
import java.security.MessageDigest
import java.util.UUID

// Local grants are keyed by the authenticated device. Remote messages never
// choose a local path or URI. A new selection rotates the root identity.
class NativeShares(private val context: Context) {
    private val embeddedUri = Uri.parse("stsync-private://embedded-characters")
    private fun embeddedRoot(): java.io.File {
        val root = java.io.File(context.filesDir, "embedded/data/default-user/characters")
        var part: java.io.File? = root
        while (part != null && part != context.filesDir) { require(!java.nio.file.Files.isSymbolicLink(part.toPath())); part = part.parentFile }
        require(root.isDirectory)
        return root
    }
    @Synchronized fun allowEmbedded(peer: String) {
        embeddedRoot()
        val previous = grant(peer)
        val record = JSONObject().put("uri", embeddedUri.toString()).put("name", "内置酒馆角色")
            .put("mapping", previous?.mapping ?: UUID.randomUUID().toString()).put("root", UUID.randomUUID().toString())
        require(prefs.edit().putString(peer, record.toString()).commit())
        previous?.let { releaseUnused(it.uri) }
    }
    data class Grant(val uri: Uri, val mapping: String, val root: String, val name: String)
    private val prefs = context.getSharedPreferences("native-shares", Context.MODE_PRIVATE)
    @Synchronized fun grant(peer: String): Grant? = runCatching { prefs.getString(peer, null)?.let {
        val o = JSONObject(it)
        Grant(Uri.parse(o.getString("uri")), o.getString("mapping"), o.getString("root"), o.getString("name"))
    } }.getOrNull()
    fun displayPath(peer: String): String? = grant(peer)?.let { saved ->
        runCatching {
            val documentId = Documents.getTreeDocumentId(saved.uri)
            val volume = documentId.substringBefore(':')
            val relative = documentId.substringAfter(':', "")
            val root = if (volume.equals("primary", ignoreCase = true)) {
                "/storage/emulated/0"
            } else {
                "/storage/" + volume
            }
            if (relative.isEmpty()) root else "$root/$relative"
        }.getOrNull()
    }
    @Synchronized fun allow(peer: String, uri: Uri) {
        require(uri.scheme == "content" && uri.authority == "com.android.externalstorage.documents")
        val name = document(uri, Documents.getTreeDocumentId(uri)).second
        context.contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION)
        val previous = grant(peer)
        val record = JSONObject().put("uri", uri.toString()).put("name", name)
            .put("mapping", previous?.mapping ?: UUID.randomUUID().toString())
            .put("root", UUID.randomUUID().toString())
        require(prefs.edit().putString(peer, record.toString()).commit())
        previous?.let { releaseUnused(it.uri) }
    }
    @Synchronized fun remove(peer: String) {
        val previous = grant(peer)
        require(prefs.edit().remove(peer).commit())
        previous?.let { releaseUnused(it.uri) }
    }
    private fun releaseUnused(uri: Uri) {
        if (prefs.all.values.none { runCatching { JSONObject(it as String).getString("uri") == uri.toString() }.getOrDefault(true) })
            runCatching { context.contentResolver.releasePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
    }
    private fun document(tree: Uri, id: String): Pair<String, String> {
        val uri = Documents.buildDocumentUriUsingTree(tree, id)
        return requireNotNull(context.contentResolver.query(uri, arrayOf(Documents.Document.COLUMN_MIME_TYPE,
            Documents.Document.COLUMN_DISPLAY_NAME), null, null, null)).use { c ->
            require(c.moveToFirst()); c.getString(0) to c.getString(1)
        }
    }
    private fun children(tree: Uri, id: String): List<Triple<String, String, String>> {
        val uri = Documents.buildChildDocumentsUriUsingTree(tree, id)
        return requireNotNull(context.contentResolver.query(uri, arrayOf(Documents.Document.COLUMN_DOCUMENT_ID,
            Documents.Document.COLUMN_DISPLAY_NAME, Documents.Document.COLUMN_MIME_TYPE), null, null, null)).use { c ->
            val result = mutableListOf<Triple<String, String, String>>()
            while (c.moveToNext()) { require(result.size < 4096); result += Triple(c.getString(0), c.getString(1), c.getString(2)) }
            result
        }
    }
    fun current(peer: String, expected: Grant) {
        require(grant(peer) == expected)
        if (expected.uri == embeddedUri) { embeddedRoot(); return }
        require(context.contentResolver.persistedUriPermissions.any { it.uri == expected.uri && it.isReadPermission })
    }
    fun manifest(peer: String, g: Grant): List<JSONObject> {
        current(peer, g)
        if (g.uri == embeddedUri) return embeddedRoot().listFiles().orEmpty().filter {
            it.isFile && !java.nio.file.Files.isSymbolicLink(it.toPath()) && it.name.endsWith(".png", true) && StsyncBridge.nativePathAllowed(it.name)
        }.also { require(it.size <= 4096) }.map { file ->
            current(peer, g)
            JSONObject().put("path", file.name).put("present", true).put("size_bytes", file.length().toString())
                .put("mtime_ns", "0").put("digest", NativeInbox.sha256File(file))
        }
        val result = mutableListOf<JSONObject>()
        val visited = mutableSetOf<String>()
        var total = 0L
        fun walk(id: String, prefix: String, depth: Int) {
            require(depth <= 64 && visited.add(id))
            for ((child, name, mime) in children(g.uri, id)) {
                current(peer, g)
                require(!name.contains('/') && !name.contains('\\'))
                val path = if (prefix.isEmpty()) name else "$prefix/$name"
                if (!StsyncBridge.nativePathAllowed(path)) continue
                if (mime == Documents.Document.MIME_TYPE_DIR) { walk(child, path, depth + 1); continue }
                require(result.size < 4096)
                val digest = MessageDigest.getInstance("SHA-256")
                var size = 0L
                requireNotNull(context.contentResolver.openInputStream(Documents.buildDocumentUriUsingTree(g.uri, child))).use { input ->
                    val buffer = ByteArray(64 * 1024)
                    while (true) {
                        val count = input.read(buffer); if (count < 0) break
                        current(peer, g); size += count; require(size <= 8L * 1024 * 1024 * 1024)
                        digest.update(buffer, 0, count)
                    }
                }
                total += size; require(total <= 64L * 1024 * 1024 * 1024)
                result += JSONObject().put("path", path).put("present", true).put("size_bytes", size.toString())
                    .put("mtime_ns", "0").put("digest", "sha256:" + digest.digest().joinToString("") { "%02x".format(it) })
            }
        }
        walk(Documents.getTreeDocumentId(g.uri), "", 0)
        return result.sortedBy { it.getString("path") }
    }
    fun open(peer: String, g: Grant, path: String): InputStream {
        current(peer, g)
        require(StsyncBridge.nativePathAllowed(path))
        if (g.uri == embeddedUri) {
            require(!path.contains('/') && !path.contains('\\') && path.endsWith(".png", true))
            val file = java.io.File(embeddedRoot(), path)
            require(file.isFile && !java.nio.file.Files.isSymbolicLink(file.toPath()))
            return file.inputStream()
        }
        var id = Documents.getTreeDocumentId(g.uri)
        val parts = path.split('/')
        for ((index, part) in parts.withIndex()) {
            val child = children(g.uri, id).single { it.second == part }
            require((child.third == Documents.Document.MIME_TYPE_DIR) == (index != parts.lastIndex))
            id = child.first
        }
        current(peer, g)
        return requireNotNull(context.contentResolver.openInputStream(Documents.buildDocumentUriUsingTree(g.uri, id)))
    }
}
