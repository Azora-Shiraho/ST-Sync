package stsync.android

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.StandardOpenOption
import java.nio.file.attribute.BasicFileAttributes
import java.security.MessageDigest
import java.util.UUID

/** Fixed packaged identities supplied only by application code, never Binder/Intent. */
internal data class PrivateDiagnosticIdentity(
    val manifestAsset: String, val manifestSha256: String,
    val htmlAsset: String, val htmlSha256: String,
    val baselineSha256: String,
    val controlAsset: String, val controlSha256: String,
    val hostAsset: String, val hostSha256: String,
)
internal data class PrivateDiagnosticDirectory(val root: File, val source: File, val data: File)

/** Copy exact allowlisted bytes; never enumerate or copy live user data. */
internal class PrivateDiagnosticSource(private val context: Context, private val identity: PrivateDiagnosticIdentity = FIXED) {
    private fun hash(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes).joinToString("") { "%02x".format(it) }
    private fun noLinks(file: File) {
        var current: File? = file.absoluteFile
        while (current != null) {
            require(!Files.isSymbolicLink(current.toPath())) { "Diagnostic path contains a link" }
            current = current.parentFile
        }
    }
    private fun bounded(input: java.io.InputStream, limit: Int): ByteArray {
        val output = java.io.ByteArrayOutputStream(); val buffer = ByteArray(65536)
        while (true) { val count = input.read(buffer); if (count < 0) break
            require(output.size().toLong() + count <= limit) { "Diagnostic asset exceeds limit" }
            output.write(buffer, 0, count)
        }
        return output.toByteArray()
    }
    private fun asset(name: String, digest: String, limit: Int): ByteArray {
        require(digest.matches(Regex("[0-9a-f]{64}")))
        val bytes = context.assets.open(name).use { bounded(it, limit) }
        require(hash(bytes) == digest) { "Diagnostic asset identity mismatch" }
        return bytes
    }
    private fun manifestBytes(): ByteArray {
        val packed = asset(identity.manifestAsset, identity.manifestSha256, 4 * 1024 * 1024)
        return java.util.zip.GZIPInputStream(packed.inputStream()).use { bounded(it, 8 * 1024 * 1024) }
    }
    private data class Entry(val name: String, val size: Long, val digest: String)
    fun prepare(checkCancelled: () -> Unit): PrivateDiagnosticDirectory {
        checkCancelled()
        val manifest = JSONObject(manifestBytes().toString(Charsets.UTF_8))
        require(manifest.getInt("schema") == 1 && manifest.getString("upstreamCommit") == CandidateRuntimeAssets.UPSTREAM &&
            manifest.getString("baselineDigest") == identity.baselineSha256 && identity.baselineSha256 == CandidateRuntimeAssets.BASELINE_HASH)
        val array = manifest.getJSONArray("files")
        require(array.length() in 1..30000)
        val seen = HashSet<String>()
        var total = 0L
        val entries = (0 until array.length()).map { index ->
            val row = array.getJSONObject(index); val name = row.getString("path")
            require(name.isNotEmpty() && !name.startsWith('/') && !name.contains('\\') && !name.contains(':') &&
                name.none { it.code < 32 || it.code == 127 } && name.split('/').all { it.isNotEmpty() && it != "." && it != ".." } && seen.add(name))
            // These paths must never be authorized by the packaged list either.
            require(name.split('/').first() !in setOf("data", "logs", "sessions", ".git", "plugins") &&
                name !in setOf("config.yaml", "runtime.log", "host.js", "instance-config.json"))
            val size = row.getLong("size"); val digest = row.getString("sha256")
            require(size in 0..(128L * 1024 * 1024) && digest.matches(Regex("[0-9a-f]{64}")))
            total = Math.addExact(total, size); require(total <= 768L * 1024 * 1024)
            Entry(name, size, digest)
        }
        require(total == manifest.getLong("totalBytes") && entries.any { it.name == "server.js" } &&
            entries.any { it.name == "package-lock.json" } && entries.any { it.name.startsWith("node_modules/") })
        for (entry in entries) {
            var ancestor = entry.name.substringBeforeLast('/', "")
            while (ancestor.isNotEmpty()) {
                require(ancestor !in seen) { "Manifest file/directory collision" }
                ancestor = ancestor.substringBeforeLast('/', "")
            }
        }
        val html = asset(identity.htmlAsset, identity.htmlSha256, 4 * 1024 * 1024)
        val control = asset(identity.controlAsset, identity.controlSha256, 65536)
        val host = asset(identity.hostAsset, identity.hostSha256, 65536)
        require("public/scripts/stsync-diagnostic-control.js" !in seen)
        // Context supplies the trusted root. Resolve Android platform aliases
        // (for example /data/user/0) once, never caller-selected paths.
        val appRoot = context.filesDir.canonicalFile
        val original = File(appRoot, "embedded/tavern").absoluteFile
        noLinks(original); require(original.isDirectory)
        val parent = File(appRoot, "diagnostics/private-command").absoluteFile
        noLinks(parent); Files.createDirectories(parent.toPath()); noLinks(parent)
        require(parent.usableSpace >= total + 32L * 1024 * 1024) { "Diagnostic copy requires additional free space" }
        val root = File(parent, UUID.randomUUID().toString()); Files.createDirectory(root.toPath())
        val source = File(root, "tavern"); Files.createDirectory(source.toPath())
        val data = File(root, "data") // Fixed host creates this fresh directory itself.
        // On any failure the new incomplete directory remains quarantined; no
        // existing tree is removed and callers must never start this directory.
        for (entry in entries) {
            checkCancelled()
            val from = File(original, entry.name); noLinks(from)
            require(from.canonicalPath.startsWith(original.canonicalPath + File.separator))
            val before = Files.readAttributes(from.toPath(), BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
            require(before.isRegularFile && before.size() == entry.size)
            val target = File(source, entry.name); Files.createDirectories(target.parentFile!!.toPath())
            val digest = MessageDigest.getInstance("SHA-256"); var count = 0L
            Files.newByteChannel(from.toPath(), StandardOpenOption.READ, LinkOption.NOFOLLOW_LINKS).use { input ->
                Files.newOutputStream(target.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use { output ->
                    val buffer = java.nio.ByteBuffer.allocate(65536)
                    while (true) {
                        checkCancelled(); buffer.clear(); val read = input.read(buffer); if (read < 0) break
                        if (read == 0) continue
                        count += read; require(count <= entry.size)
                        digest.update(buffer.array(), 0, read); output.write(buffer.array(), 0, read)
                    }
                }
            }
            val after = Files.readAttributes(from.toPath(), BasicFileAttributes::class.java, LinkOption.NOFOLLOW_LINKS)
            noLinks(from)
            require(count == entry.size && before.fileKey() == after.fileKey() && before.size() == after.size() &&
                before.lastModifiedTime() == after.lastModifiedTime() && after.isRegularFile &&
                digest.digest().joinToString("") { "%02x".format(it) } == entry.digest) { "Diagnostic source changed or mismatched" }
        }
        CandidateRuntimeAssets.load(context).verifyInstalled(source)
        checkCancelled()
        val index = File(source, "public/index.html")
        require(index.isFile && !Files.isSymbolicLink(index.toPath()))
        index.writeBytes(html) // Explicit fixed diagnostic HTML, after source qualification.
        require(hash(index.readBytes()) == identity.htmlSha256)
        val controlFile = File(source, "public/scripts/stsync-diagnostic-control.js")
        Files.newOutputStream(controlFile.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use { it.write(control) }
        require(hash(controlFile.readBytes()) == identity.controlSha256)
        Files.newOutputStream(File(root, "host.cjs").toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use { it.write(host) }
        return PrivateDiagnosticDirectory(root, source, data)
    }
    companion object {
        val FIXED = PrivateDiagnosticIdentity(
            "diagnostic-runtime-manifest.bin", "b55c91e420deeef7561c96f2d64f5869cf6c51823f248f4a063aa2871e415889",
            "diagnostic-index.html", "d011db7954eb1d6678c637d816c82a1eeac2cfbcff043c7134b730eb904c4a44",
            "34c244517306c85e2d1adbbe5a6895cce4aa83a17c38163a75183dad96f7f185",
            "diagnostic-control.js", "bbdeb4e387111dd7ca07064e3f7762eed0a6296c7f7f2a4e32efb402fda05dc2",
            "diagnostic-host.cjs", "5bf78c5e43b11cfcc35acb86b4d5662d7ee30ce66146ec8ef97299f798ed60d2")
    }

}
