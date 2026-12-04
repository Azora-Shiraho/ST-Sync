package stsync.android

import android.content.Context
import android.system.Os
import android.system.OsConstants
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract as Documents
import org.json.JSONObject
import stsync.bridge.StsyncBridge
import java.io.File
import java.io.InputStream
import java.nio.file.Files
import java.security.MessageDigest
import java.util.Locale
import java.util.UUID

// Local grants are keyed by the authenticated device. Remote messages never
// choose a local path or URI. A new selection rotates the root identity.
class NativeShares(private val context: Context) {
    private val embeddedUri = Uri.parse("stsync-private://embedded-user-data")
    private val setupUri = Uri.parse("stsync-private://embedded-setup")
    private val sourceExcluded = setOf(
        ".git", ".stsync", "node_modules", "data", "backups", "logs", "coverage",
        "npm-cache", ".cache", "temp", "tmp", "plugins", "config.yaml", "config.conf",
        "config.json", "settings.json", "auth.json", "api-keys.json", "api_keys.json",
        "secrets.json", "secret.json", "credentials.json", "accounts.json", "tokens.json",
        "whitelist.txt", "certs", "certificates", "credentials", "accounts", "tokens",
    )
    private val publicUserDirectories = setOf(
        "chats", "characters", "groups", "group chats", "worlds", "user", "backgrounds",
        "themes", "user avatars", "context", "instruct", "quickreplies", "assets",
        "openai settings", "koboldai settings", "novelai settings", "textgen settings",
    )
    private val prefs = context.getSharedPreferences("native-shares", Context.MODE_PRIVATE)

    data class Grant(val uri: Uri, val mapping: String, val root: String, val name: String)

    internal data class DailyRoot(val mapping: String, val root: String, val file: File, val identity: String)

    internal fun dailyRoot(peer: String): DailyRoot {
        val g = requireNotNull(grant(peer))
        require(g.uri == embeddedUri)
        val root = embeddedRoot()
        val canonical = root.canonicalFile
        val privateRoot = context.filesDir.canonicalFile
        require(canonical != privateRoot && canonical.toPath().startsWith(privateRoot.toPath()))
        val logicalPrivate = context.filesDir.absoluteFile.toPath().normalize()
        var component = root.absoluteFile.toPath().normalize()
        require(component.startsWith(logicalPrivate) && component != logicalPrivate)
        while (component != logicalPrivate) {
            dailyRootIdentity(component.toFile()) // Lstat verifies each app-controlled ancestor.
            component = requireNotNull(component.parent)
        }
        require(File(canonical, "settings.json").let { it.isFile && !Files.isSymbolicLink(it.toPath()) })
        current(peer, g)
        val identity = dailyRootIdentity(canonical)
        val token = NativeInbox.sha256Hex(listOf(g.root, canonical.path, identity).joinToString("\n").toByteArray(Charsets.UTF_8))
        return DailyRoot(g.mapping, token, canonical, identity)
    }

    companion object {
        internal fun dailyRootIdentity(file: File): String {
            val stat = Os.lstat(file.absolutePath)
            require(OsConstants.S_ISDIR(stat.st_mode))
            return "${stat.st_dev}:${stat.st_ino}"
        }
    }

    private fun activeDataRoot(create: Boolean = false): File {
        val instance = RuntimeStore(context, "embedded").instance()
        val root = instance.dataRoot.takeIf { it.isNotBlank() }?.let(::File)
            ?: File(context.filesDir, "embedded/data")
        val canonicalFiles = context.filesDir.canonicalFile.toPath()
        val canonicalRoot = root.canonicalFile.toPath()
        require(canonicalRoot.startsWith(canonicalFiles) && canonicalRoot != canonicalFiles)
        require(!Files.isSymbolicLink(root.toPath()))
        if (create && !root.exists()) require(root.mkdirs() || root.isDirectory)
        require(root.isDirectory)
        NoMediaGuard.ensureInDirectory(root.parentFile)
        return root
    }

    private fun embeddedRoot(create: Boolean = false): File {
        val dataRoot = activeDataRoot(create)
        val root = File(dataRoot, "default-user")
        if (create && !root.exists()) require(root.mkdirs() || root.isDirectory)
        require(root.isDirectory && !Files.isSymbolicLink(root.toPath()))
        require(root.canonicalFile.toPath().startsWith(dataRoot.canonicalFile.toPath()))
        return root
    }

    private fun setupSourceRoot(): File {
        val instance = RuntimeStore(context, "embedded").instance()
        val root = instance.installPath.takeIf { it.isNotBlank() }?.let(::File)
            ?: File(context.filesDir, "embedded/tavern")
        val canonicalFiles = context.filesDir.canonicalFile.toPath()
        val canonicalRoot = root.canonicalFile.toPath()
        require(canonicalRoot.startsWith(canonicalFiles) && canonicalRoot != canonicalFiles)
        require(!Files.isSymbolicLink(root.toPath()))
        require(File(root, "server.js").isFile && File(root, "package-lock.json").isFile)
        return root
    }

    @Synchronized private fun saveEmbeddedGrant(peer: String, uri: Uri, name: String) {
        val previous = grant(peer)
        val record = JSONObject().put("uri", uri.toString()).put("name", name)
            .put("mapping", previous?.mapping ?: UUID.randomUUID().toString())
            .put("root", UUID.randomUUID().toString())
        require(prefs.edit().putString(peer, record.toString()).commit())
        previous?.let { releaseUnused(it.uri) }
    }

    @Synchronized fun allowEmbeddedData(peer: String) {
        embeddedRoot(create = true)
        saveEmbeddedGrant(peer, embeddedUri, "内置酒馆资料")
    }

    @Synchronized fun allowEmbeddedSetup(peer: String) {
        setupSourceRoot()
        embeddedRoot(create = true)
        saveEmbeddedGrant(peer, setupUri, "内置酒馆与资料")
    }

    @Synchronized fun grant(peer: String): Grant? = runCatching { prefs.getString(peer, null)?.let {
        val o = JSONObject(it)
        Grant(Uri.parse(o.getString("uri")), o.getString("mapping"), o.getString("root"), o.getString("name"))
    } }.getOrNull()

    fun displayPath(peer: String): String? = grant(peer)?.let { saved ->
        if (saved.uri == embeddedUri || saved.uri == setupUri) return@let saved.name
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
        require(!Thread.currentThread().isInterrupted) { "共享读取已取消" }
        require(grant(peer) == expected)
        when (expected.uri) {
            embeddedUri -> embeddedRoot()
            setupUri -> { setupSourceRoot(); embeddedRoot() }
            else -> require(context.contentResolver.persistedUriPermissions.any {
                it.uri == expected.uri && it.isReadPermission
            })
        }
    }

    private fun addFile(
        peer: String,
        grant: Grant,
        file: File,
        canonicalRoot: java.nio.file.Path,
        path: String,
        result: MutableList<JSONObject>,
        total: LongArray,
    ) {
        require(StsyncBridge.nativePathAllowed(path))
        require(!Files.isSymbolicLink(file.toPath()) && file.isFile)
        val canonicalFile = file.canonicalFile.toPath()
        require(canonicalFile.startsWith(canonicalRoot) && canonicalFile != canonicalRoot)
        require(result.size < 4096 && file.length() <= NativeInbox.MAX_FILE_BYTES)
        val digest = MessageDigest.getInstance("SHA-256")
        var size = 0L
        file.inputStream().use { input ->
            val buffer = ByteArray(64 * 1024)
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                current(peer, grant)
                size += count
                require(size <= NativeInbox.MAX_FILE_BYTES)
                digest.update(buffer, 0, count)
            }
        }
        total[0] += size
        require(total[0] <= 64L * 1024 * 1024 * 1024)
        result += JSONObject().put("path", path).put("present", true)
            .put("size_bytes", size.toString()).put("mtime_ns", "0")
            .put("digest", "sha256:" + digest.digest().joinToString("") { "%02x".format(it) })
    }

    private fun sourcePathAllowed(path: String): Boolean {
        val normalized = TavernMaterial.normalize(path) ?: return false
        val parts = normalized.split('/')
        val lower = parts.map { it.lowercase(Locale.ROOT) }
        val shippedDefaultConfig = lower == listOf("default", "config.yaml")
        if ((lower.any { it in sourceExcluded } && !shippedDefaultConfig) || lower.any {
                it.endsWith(".pem") || it.endsWith(".key") || it.endsWith(".p12") || it.endsWith(".pfx")
            }) return false
        if (lower.firstOrNull() == "public" && lower.getOrNull(1)?.let { it in publicUserDirectories } == true) return false
        if (lower.take(4) == listOf("public", "scripts", "extensions", "third-party")) return false
        if (lower.take(3) == listOf("public", "css", "user.css") || lower == listOf("public", "settings.json") ||
            lower == listOf("public", "stats.json")) return false
        return parts.none { it.startsWith('.') && !(parts.size == 1 && it.equals(".npmrc", true)) }
    }

    private fun safeNpmConfig(file: File): Boolean = runCatching {
        require(file.length() <= 64 * 1024)
        val safeKeys = setOf("ignore-scripts", "min-release-age", "allow-directory", "allow-file", "allow-git", "allow-remote")
        file.readLines(Charsets.UTF_8).all { raw ->
            val line = raw.substringBefore('#').trim()
            line.isEmpty() || line.substringBefore('=').trim().lowercase(Locale.ROOT) in safeKeys
        }
    }.getOrDefault(false)

    fun manifest(peer: String, g: Grant): List<JSONObject> {
        current(peer, g)
        val result = mutableListOf<JSONObject>()
        val visited = mutableSetOf<String>()
        val total = longArrayOf(0)
        if (g.uri == embeddedUri || g.uri == setupUri) {
            if (g.uri == embeddedUri) {
                val root = embeddedRoot()
                val canonicalRoot = root.canonicalFile.toPath()
                fun walkData(directory: File, prefix: String, depth: Int) {
                    require(depth <= 64)
                    current(peer, g)
                    require(!Files.isSymbolicLink(directory.toPath()))
                    for (file in requireNotNull(directory.listFiles()) { "共享目录无法读取" }.sortedBy { it.name }) {
                        current(peer, g)
                        require(!file.name.contains('/') && !file.name.contains('\\'))
                        val relative = if (prefix.isEmpty()) file.name else "$prefix/${file.name}"
                        if (!TavernMaterial.isShareable(relative) || !StsyncBridge.nativePathAllowed(relative)) continue
                        require(!Files.isSymbolicLink(file.toPath()))
                        if (file.isDirectory) walkData(file, relative, depth + 1)
                        else if (file.isFile) addFile(peer, g, file, canonicalRoot, relative, result, total)
                    }
                }
                walkData(root, "", 0)
                return result.sortedBy { it.getString("path") }
            }

            val sourceRoot = setupSourceRoot()
            val canonicalSource = sourceRoot.canonicalFile.toPath()
            fun walkSource(directory: File, prefix: String, depth: Int) {
                require(depth <= 64)
                current(peer, g)
                require(!Files.isSymbolicLink(directory.toPath()))
                for (file in directory.listFiles().orEmpty().sortedBy { it.name }) {
                    current(peer, g)
                    require(!file.name.contains('/') && !file.name.contains('\\'))
                    val relative = if (prefix.isEmpty()) file.name else "$prefix/${file.name}"
                    if (!sourcePathAllowed(relative) || !StsyncBridge.nativePathAllowed(relative)) continue
                    if (relative == ".npmrc" && !safeNpmConfig(file)) continue
                    require(!Files.isSymbolicLink(file.toPath()))
                    if (file.isDirectory) walkSource(file, relative, depth + 1)
                    else if (file.isFile) addFile(peer, g, file, canonicalSource, relative, result, total)
                }
            }
            walkSource(sourceRoot, "", 0)

            val dataRoot = embeddedRoot()
            val canonicalData = dataRoot.canonicalFile.toPath()
            fun walkSetupData(directory: File, prefix: String, depth: Int) {
                require(depth <= 64)
                current(peer, g)
                require(!Files.isSymbolicLink(directory.toPath()))
                for (file in directory.listFiles().orEmpty().sortedBy { it.name }) {
                    current(peer, g)
                    require(!file.name.contains('/') && !file.name.contains('\\'))
                    val relative = if (prefix.isEmpty()) file.name else "$prefix/${file.name}"
                    if (!TavernMaterial.isShareable(relative)) continue
                    require(!Files.isSymbolicLink(file.toPath()))
                    if (file.isDirectory) walkSetupData(file, relative, depth + 1)
                    else if (file.isFile) addFile(peer, g, file, canonicalData,
                        "data/default-user/$relative", result, total)
                }
            }
            walkSetupData(dataRoot, "", 0)
            return result.sortedBy { it.getString("path") }
        }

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
                        current(peer, g); size += count; require(size <= NativeInbox.MAX_FILE_BYTES)
                        digest.update(buffer, 0, count)
                    }
                }
                total[0] += size; require(total[0] <= 64L * 1024 * 1024 * 1024)
                result += JSONObject().put("path", path).put("present", true).put("size_bytes", size.toString())
                    .put("mtime_ns", "0").put("digest", "sha256:" + digest.digest().joinToString("") { "%02x".format(it) })
            }
        }
        walk(Documents.getTreeDocumentId(g.uri), "", 0)
        return result.sortedBy { it.getString("path") }
    }

    private fun safeFile(root: File, relative: String): File {
        val normalized = requireNotNull(TavernMaterial.normalize(relative))
        require(normalized == relative)
        val file = File(root, normalized)
        val canonicalRoot = root.canonicalFile.toPath()
        val canonicalFile = file.canonicalFile.toPath()
        require(canonicalFile.startsWith(canonicalRoot) && canonicalFile != canonicalRoot)
        var part: File? = file
        while (part != null && part != root) {
            require(!Files.isSymbolicLink(part.toPath()))
            part = part.parentFile
        }
        require(file.isFile)
        return file
    }

    fun open(peer: String, g: Grant, path: String): InputStream {
        current(peer, g)
        require(StsyncBridge.nativePathAllowed(path))
        if (g.uri == embeddedUri) {
            val relative = requireNotNull(TavernMaterial.normalize(path))
            require(TavernMaterial.isShareable(relative))
            current(peer, g)
            return safeFile(embeddedRoot(), relative).inputStream()
        }
        if (g.uri == setupUri) {
            val dataPrefix = "data/default-user/"
            if (path.startsWith(dataPrefix)) {
                val relative = path.removePrefix(dataPrefix)
                require(TavernMaterial.isShareable(relative))
                current(peer, g)
                return safeFile(embeddedRoot(), relative).inputStream()
            }
            require(sourcePathAllowed(path))
            current(peer, g)
            val sourceFile = safeFile(setupSourceRoot(), path)
            if (path == ".npmrc") require(safeNpmConfig(sourceFile))
            return sourceFile.inputStream()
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
