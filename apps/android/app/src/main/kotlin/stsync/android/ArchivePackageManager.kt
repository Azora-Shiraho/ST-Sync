package stsync.android

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.provider.OpenableColumns
import androidx.core.content.FileProvider
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.OutputStream
import java.text.SimpleDateFormat
import java.time.Instant
import java.util.Date
import java.util.Locale
import java.util.zip.CRC32
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream

data class ArchiveManifest(
    val format: String,
    val version: Int,
    val kind: String,
    val layout: String,
    val createdAt: String,
    val sourceDevice: String,
    val platform: String,
    val tavernVersion: String,
    val tavernSubpath: String = "",
    val extra: JSONObject = JSONObject(),
) {
    fun kindDisplayName(): String = when (kind) {
        ArchivePackageManager.KIND_INIT -> "设备初始化包"
        ArchivePackageManager.KIND_BACKUP -> "手动备份包"
        ArchivePackageManager.KIND_RECOVERY -> "还原点备份包"
        else -> kind
    }

    fun layoutDisplayName(): String = when (layout) {
        ArchivePackageManager.LAYOUT_FULL -> "完整备份（程序与用户资料）"
        ArchivePackageManager.LAYOUT_DATA_ONLY -> "仅用户资料（角色卡、聊天记录与配置）"
        else -> layout
    }

    fun toJson(): JSONObject = JSONObject().apply {
        put("format", format)
        put("version", version)
        put("kind", kind)
        put("layout", layout)
        put("createdAt", createdAt)
        if (sourceDevice.isNotBlank()) put("sourceDevice", sourceDevice)
        if (platform.isNotBlank()) put("platform", platform)
        if (tavernVersion.isNotBlank()) put("tavernVersion", tavernVersion)
        if (tavernSubpath.isNotBlank()) put("tavernSubpath", tavernSubpath)
        if (extra.length() > 0) put("extra", extra)
    }

    companion object {
        fun parse(raw: String): ArchiveManifest {
            val json = JSONObject(raw.removePrefix("\uFEFF"))
            val format = json.optString("format")
            require(format == ArchivePackageManager.FORMAT_MAGIC) {
                "不是有效的 ST-Sync 备份包（缺少 stsync-package 标识）"
            }
            val version = json.optInt("version", -1)
            require(version == ArchivePackageManager.PROTOCOL_VERSION) {
                "不支持的备份包协议版本（version=$version），请更新 ST-Sync 后重试"
            }
            val kind = json.optString("kind")
            require(kind in setOf(
                ArchivePackageManager.KIND_INIT,
                ArchivePackageManager.KIND_BACKUP,
                ArchivePackageManager.KIND_RECOVERY,
            )) { "不支持的备份包用途类型（kind=$kind）" }
            val layout = json.optString("layout")
            require(layout in setOf(
                ArchivePackageManager.LAYOUT_FULL,
                ArchivePackageManager.LAYOUT_DATA_ONLY,
            )) { "不支持的备份包内容形态（layout=$layout）" }
            return ArchiveManifest(
                format = format,
                version = version,
                kind = kind,
                layout = layout,
                createdAt = json.optString("createdAt"),
                sourceDevice = json.optString("sourceDevice"),
                platform = json.optString("platform"),
                tavernVersion = json.optString("tavernVersion"),
                tavernSubpath = json.optString("tavernSubpath").trim().trim('/'),
                extra = json.optJSONObject("extra") ?: JSONObject(),
            )
        }
    }
}

data class ArchiveInspection(
    val manifest: ArchiveManifest,
    val displayName: String,
    val fileSizeBytes: Long,
)

data class ArchiveProgress(
    val processedFiles: Int,
    val totalFiles: Int,
    val label: String,
)

object ArchivePackageManager {
    const val FORMAT_MAGIC = "stsync-package"
    const val PROTOCOL_VERSION = 1
    const val MANIFEST_NAME = "stsync.json"
    const val CONTENT_PREFIX = "content/"

    const val KIND_INIT = "init"
    const val KIND_BACKUP = "backup"
    const val KIND_RECOVERY = "recovery"

    const val LAYOUT_FULL = "full"
    const val LAYOUT_DATA_ONLY = "data-only"

    private val STORE_EXTENSIONS = setOf(
        "png", "jpg", "jpeg", "webp", "gif", "bmp", "ico",
        "mp3", "mp4", "ogg", "m4a", "webm", "wav", "flac",
        "zip", "gz", "tgz", "7z", "rar", "woff2",
    )

    private val SKIP_FILE_NAMES = setOf(
        ".stsync-import-complete",
        ".nomedia",
        ".stsync-tavern-subpath",
        ".DS_Store",
    )

    private val SCAN_SKIP_DIRS = setOf(
        ".git", "node_modules", ".stsync", "_sync-report",
        "data", "backups", "logs", ".cache", "npm-cache", ".github", ".vscode",
    )

    fun findTavernRoot(stagingDir: File, preferredSubpath: String = ""): File? {
        val cleanPref = preferredSubpath.replace('\\', '/').trim().trim('/')
        if (cleanPref.isNotEmpty()) {
            val preferred = File(stagingDir, cleanPref)
            if (preferred.isDirectory && File(preferred, "server.js").isFile) {
                val baseCanonical = stagingDir.canonicalPath
                val prefCanonical = preferred.canonicalPath
                if (prefCanonical == baseCanonical || prefCanonical.startsWith(baseCanonical + File.separator)) {
                    return preferred
                }
            }
        }
        if (File(stagingDir, "server.js").isFile) return stagingDir

        val queue = ArrayDeque<Pair<File, Int>>()
        queue.add(stagingDir to 0)
        while (queue.isNotEmpty()) {
            val (dir, depth) = queue.removeFirst()
            if (depth >= 4) continue
            val children = dir.listFiles()?.filter { it.isDirectory }?.sortedBy { it.name } ?: continue
            for (child in children) {
                if (child.name in SCAN_SKIP_DIRS) continue
                if (File(child, "server.js").isFile && File(child, "package.json").isFile) {
                    return child
                }
                queue.add(child to (depth + 1))
            }
        }
        return null
    }

    fun collectLauncherShellFiles(stagingDir: File, tavernRoot: File): Pair<String, List<File>>? {
        val parent = tavernRoot.parentFile ?: return null
        val baseCanonical = stagingDir.canonicalPath
        val parentCanonical = parent.canonicalPath
        if (parentCanonical == baseCanonical || !parentCanonical.startsWith(baseCanonical + File.separator)) {
            return null
        }
        val hasLauncherScript = File(parent, "Launcher.bat").isFile ||
            File(parent, "launcher.sh").isFile ||
            File(parent, "installer.bat").isFile ||
            File(parent, "install.sh").isFile
        if (!hasLauncherScript) return null
        val parentRel = parentCanonical
            .removePrefix(baseCanonical + File.separator)
            .replace(File.separatorChar, '/')
        val tavernCanonical = tavernRoot.canonicalPath
        val shellFiles = parent.listFiles()
            ?.filter { child ->
                child.canonicalPath != tavernCanonical &&
                    child.name !in SCAN_SKIP_DIRS &&
                    child.name !in SKIP_FILE_NAMES &&
                    !java.nio.file.Files.isSymbolicLink(child.toPath())
            }
            ?.sortedBy { it.name }
            .orEmpty()
        return parentRel to shellFiles
    }

    fun collectSiblingExtras(stagingDir: File, tavernRoot: File): List<File> {
        val baseCanonical = stagingDir.canonicalPath
        val tavernCanonical = tavernRoot.canonicalPath
        if (baseCanonical == tavernCanonical) return emptyList()
        val rel = tavernCanonical.removePrefix(baseCanonical + File.separator).replace(File.separatorChar, '/')
        val topAncestor = rel.substringBefore('/')
        return stagingDir.listFiles()
            ?.filter { child ->
                child.name != topAncestor &&
                    child.name !in SCAN_SKIP_DIRS &&
                    child.name !in SKIP_FILE_NAMES &&
                    !java.nio.file.Files.isSymbolicLink(child.toPath())
            }
            ?.sortedBy { it.name }
            .orEmpty()
    }

    fun deviceDisplayName(): String {
        val manufacturer = Build.MANUFACTURER.orEmpty().trim()
        val model = Build.MODEL.orEmpty().trim()
        return when {
            model.isBlank() -> "Android 设备"
            manufacturer.isBlank() || model.startsWith(manufacturer, ignoreCase = true) -> model
            else -> "$manufacturer $model"
        }
    }

    fun suggestedFileName(kind: String, layout: String, tavernVersion: String): String {
        val stamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
        val suffix = java.util.UUID.randomUUID().toString().replace("-", "").take(4)
        val layoutTag = if (layout == LAYOUT_FULL) "full" else "data"
        val verTag = tavernVersion.trim().replace(Regex("[^A-Za-z0-9._-]"), "")
            .takeIf { it.isNotEmpty() }?.let { "-$it" }.orEmpty()
        return "stsync-$kind-$layoutTag$verTag-$stamp-$suffix.stsync.zip"
    }

    fun currentTavernDirs(context: Context): Triple<File, File, RuntimeInstance> {
        val runtime = RuntimeStore(context, "embedded").instance()
        val embeddedRoot = File(context.filesDir, "embedded")
        val tavernDir = File(embeddedRoot, "tavern")
        val dataDir = runtime.dataRoot.takeIf { it.isNotBlank() }?.let(::File)
            ?: File(embeddedRoot, "data")
        return Triple(tavernDir, dataDir, runtime)
    }

    fun localBackupsDir(context: Context): File = File(context.filesDir, "backups")

    fun listLocalBackups(context: Context): List<File> {
        val dir = localBackupsDir(context)
        if (!dir.isDirectory) return emptyList()
        return dir.listFiles()
            ?.filter { it.isFile && (it.name.endsWith(".stsync.zip") || it.name.endsWith(".zip")) }
            ?.sortedByDescending { it.lastModified() }
            .orEmpty()
    }

    fun createLocalBackup(
        context: Context,
        layout: String,
        onProgress: (ArchiveProgress) -> Unit = {},
    ): Pair<File, ArchiveManifest> {
        val dir = localBackupsDir(context)
        dir.mkdirs()
        val (_, _, runtime) = currentTavernDirs(context)
        var fileName = suggestedFileName(KIND_BACKUP, layout, runtime.version)
        var target = File(dir, fileName)
        var attempts = 0
        while (target.exists() && attempts < 32) {
            fileName = suggestedFileName(KIND_BACKUP, layout, runtime.version)
            target = File(dir, fileName)
            attempts++
        }
        require(!target.exists()) { "无法为新备份分配唯一文件名，请稍后重试" }
        val tmp = File(dir, "$fileName.${java.util.UUID.randomUUID()}.tmp")
        try {
            val manifest = tmp.outputStream().buffered().use { out ->
                exportCurrentTavern(context, layout, out, onProgress)
            }
            require(!target.exists()) { "目标备份文件已存在，已拒绝覆盖：${target.name}" }
            try {
                java.nio.file.Files.move(
                    tmp.toPath(),
                    target.toPath(),
                    java.nio.file.StandardCopyOption.ATOMIC_MOVE,
                )
            } catch (_: java.nio.file.AtomicMoveNotSupportedException) {
                java.nio.file.Files.move(tmp.toPath(), target.toPath())
            }
            return target to manifest
        } catch (err: Throwable) {
            runCatching { tmp.delete() }
            throw err
        }
    }

    fun exportCurrentTavern(
        context: Context,
        layout: String,
        output: OutputStream,
        onProgress: (ArchiveProgress) -> Unit = {},
    ): ArchiveManifest {
        val (tavernDir, dataDir, runtime) = currentTavernDirs(context)
        if (layout == LAYOUT_FULL) {
            require(tavernDir.isDirectory && File(tavernDir, "server.js").isFile) {
                "当前尚未安装手机酒馆，无法导出完整备份"
            }
        } else {
            require(dataDir.isDirectory) { "当前没有可导出的用户资料目录" }
        }
        val attachedExtras = if (layout == LAYOUT_FULL) AttachedExtrasStore.listEntries(context) else emptyList()
        val hasLauncherShell = layout == LAYOUT_FULL && AttachedExtrasStore.hasLauncherShell(context)
        val savedSubpath = if (attachedExtras.isNotEmpty() || hasLauncherShell) {
            AttachedExtrasStore.savedTavernSubpath(context).ifBlank {
                if (hasLauncherShell) "SillyTavern-Launcher/SillyTavern" else "SillyTavern"
            }
        } else {
            ""
        }
        val launcherParentSubpath = if (hasLauncherShell && savedSubpath.contains('/')) {
            savedSubpath.substringBeforeLast('/')
        } else {
            ""
        }
        val manifest = ArchiveManifest(
            format = FORMAT_MAGIC,
            version = PROTOCOL_VERSION,
            kind = KIND_BACKUP,
            layout = layout,
            createdAt = Instant.now().toString(),
            sourceDevice = deviceDisplayName(),
            platform = "android",
            tavernVersion = runtime.version,
            tavernSubpath = savedSubpath,
            extra = JSONObject().apply {
                if (runtime.source.isNotBlank()) put("sourceType", runtime.source)
                if (hasLauncherShell || savedSubpath.contains("Launcher", ignoreCase = true)) {
                    put("managedBy", "launcher")
                }
            },
        )
        writePackage(
            manifest = manifest,
            tavernDir = if (layout == LAYOUT_FULL) tavernDir else null,
            dataDir = dataDir.takeIf { it.isDirectory },
            attachedExtras = attachedExtras.map { it.file },
            launcherShellDir = if (hasLauncherShell) AttachedExtrasStore.launcherShellDir(context) else null,
            launcherParentSubpath = launcherParentSubpath,
            output = output,
            onProgress = onProgress,
        )
        return manifest
    }

    fun exportRecoveryPoint(
        recoveryDir: File,
        layout: String,
        output: OutputStream,
        onProgress: (ArchiveProgress) -> Unit = {},
    ): ArchiveManifest {
        val tavernDir = File(recoveryDir, "tavern")
        val dataDir = File(recoveryDir, "data")
        val meta = runCatching {
            val file = File(recoveryDir, "runtime.json")
            if (file.isFile) JSONObject(file.readText()) else JSONObject()
        }.getOrDefault(JSONObject())

        if (layout == LAYOUT_FULL) {
            require(tavernDir.isDirectory && File(tavernDir, "server.js").isFile) {
                "还原点缺少酒馆程序目录，无法导出完整备份"
            }
        } else {
            require(dataDir.isDirectory) { "还原点缺少用户资料目录，无法导出资料备份" }
        }
        val manifest = ArchiveManifest(
            format = FORMAT_MAGIC,
            version = PROTOCOL_VERSION,
            kind = KIND_RECOVERY,
            layout = layout,
            createdAt = Instant.ofEpochMilli(recoveryDir.lastModified().takeIf { it > 0L } ?: System.currentTimeMillis()).toString(),
            sourceDevice = deviceDisplayName(),
            platform = "android",
            tavernVersion = meta.optString("version"),
            extra = JSONObject().apply {
                val src = meta.optString("source")
                if (src.isNotBlank()) put("sourceType", src)
                put("recoveryId", recoveryDir.name)
            },
        )
        writePackage(
            manifest = manifest,
            tavernDir = if (layout == LAYOUT_FULL) tavernDir else null,
            dataDir = dataDir.takeIf { it.isDirectory },
            output = output,
            onProgress = onProgress,
        )
        return manifest
    }

    fun exportToShareCache(
        context: Context,
        fileName: String,
        writer: (OutputStream) -> ArchiveManifest,
    ): File {
        val shareDir = File(context.cacheDir, "shared-backups").apply { mkdirs() }
        shareDir.listFiles()?.forEach { runCatching { it.delete() } }
        val target = File(shareDir, fileName)
        FileOutputStream(target).use { fos ->
            BufferedOutputStream(fos, 64 * 1024).use { bos ->
                writer(bos)
            }
        }
        return target
    }

    fun buildShareIntent(context: Context, archiveFile: File): Intent {
        val uri = FileProvider.getUriForFile(
            context,
            "${context.packageName}.fileprovider",
            archiveFile,
        )
        val sendIntent = Intent(Intent.ACTION_SEND).apply {
            type = "application/zip"
            putExtra(Intent.EXTRA_STREAM, uri)
            putExtra(Intent.EXTRA_TITLE, archiveFile.name)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        return Intent.createChooser(sendIntent, "分享备份文件").apply {
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
    }

    fun inspectUri(context: Context, uri: Uri): ArchiveInspection {
        var displayName = "备份包.stsync.zip"
        var fileSize = -1L
        runCatching {
            context.contentResolver.query(
                uri,
                arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE),
                null,
                null,
                null,
            )?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val nameIdx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    val sizeIdx = cursor.getColumnIndex(OpenableColumns.SIZE)
                    if (nameIdx >= 0) displayName = cursor.getString(nameIdx).orEmpty().ifBlank { displayName }
                    if (sizeIdx >= 0 && !cursor.isNull(sizeIdx)) fileSize = cursor.getLong(sizeIdx)
                }
            }
        }

        val manifestRaw = context.contentResolver.openInputStream(uri)?.use { stream ->
            ZipInputStream(BufferedInputStream(stream, 64 * 1024)).use { zis ->
                var found: String? = null
                while (true) {
                    val entry = zis.nextEntry ?: break
                    val normalized = entry.name.replace('\\', '/').trimStart('/')
                    if (!entry.isDirectory && normalized == MANIFEST_NAME) {
                        found = zis.readBytes().toString(Charsets.UTF_8)
                        break
                    }
                    zis.closeEntry()
                }
                found
            }
        } ?: error("无法读取所选文件")

        require(manifestRaw.isNotBlank()) { "所选压缩包缺少 stsync.json，不是标准的 ST-Sync 备份包" }
        val manifest = ArchiveManifest.parse(manifestRaw)
        return ArchiveInspection(
            manifest = manifest,
            displayName = displayName,
            fileSizeBytes = fileSize,
        )
    }

    fun unpackContentToDirectory(
        context: Context,
        uri: Uri,
        destination: File,
        onProgress: (ArchiveProgress) -> Unit = {},
    ): ArchiveManifest {
        if (destination.exists()) destination.deleteRecursively()
        require(destination.mkdirs()) { "无法创建解压临时目录" }
        val canonicalRoot = destination.canonicalPath + File.separator

        var manifest: ArchiveManifest? = null
        var extracted = 0
        val buffer = ByteArray(64 * 1024)

        context.contentResolver.openInputStream(uri)?.use { raw ->
            ZipInputStream(BufferedInputStream(raw, 64 * 1024)).use { zis ->
                while (true) {
                    val entry = zis.nextEntry ?: break
                    val normalized = entry.name.replace('\\', '/')
                    require(!normalized.startsWith("/") && !normalized.startsWith("../") && !normalized.contains("/../") && normalized != "..") {
                        "备份包包含不安全的路径：${entry.name}"
                    }
                    if (!entry.isDirectory && normalized == MANIFEST_NAME) {
                        manifest = ArchiveManifest.parse(zis.readBytes().toString(Charsets.UTF_8))
                    } else if (normalized.startsWith(CONTENT_PREFIX)) {
                        val rel = normalized.removePrefix(CONTENT_PREFIX).trimStart('/')
                        if (rel.isNotEmpty()) {
                            val outFile = File(destination, rel)
                            require(outFile.canonicalPath.startsWith(canonicalRoot)) {
                                "备份包路径越界：${entry.name}"
                            }
                            if (entry.isDirectory) {
                                outFile.mkdirs()
                            } else {
                                outFile.parentFile?.mkdirs()
                                FileOutputStream(outFile).use { fos ->
                                    while (true) {
                                        val read = zis.read(buffer)
                                        if (read <= 0) break
                                        fos.write(buffer, 0, read)
                                    }
                                }
                                extracted++
                                if (extracted % 40 == 0) {
                                    onProgress(ArchiveProgress(extracted, 0, "已解压 $extracted 个文件…"))
                                }
                            }
                        }
                    }
                    zis.closeEntry()
                }
            }
        } ?: error("无法读取备份包文件")

        return requireNotNull(manifest) { "备份包缺少 stsync.json 清单文件" }
    }

    private fun writePackage(
        manifest: ArchiveManifest,
        tavernDir: File?,
        dataDir: File?,
        attachedExtras: List<File> = emptyList(),
        launcherShellDir: File? = null,
        launcherParentSubpath: String = "",
        output: OutputStream,
        onProgress: (ArchiveProgress) -> Unit,
    ) {
        val items = mutableListOf<Pair<String, File>>()
        if (manifest.layout == LAYOUT_FULL && tavernDir != null) {
            val tavernPrefix = if (manifest.tavernSubpath.isNotBlank()) {
                "$CONTENT_PREFIX${manifest.tavernSubpath.trim('/')}/"
            } else {
                CONTENT_PREFIX
            }
            val hasExternalData = dataDir != null && dataDir.isDirectory &&
                runCatching { dataDir.canonicalPath != File(tavernDir, "data").canonicalPath }.getOrDefault(true)
            collectFiles(
                rootDir = tavernDir,
                zipPrefix = tavernPrefix,
                skipTopLevelDir = if (hasExternalData) "data" else null,
                out = items,
            )
            if (hasExternalData && dataDir != null) {
                collectFiles(
                    rootDir = dataDir,
                    zipPrefix = "${tavernPrefix}data/",
                    skipTopLevelDir = null,
                    out = items,
                )
            }
            if (launcherShellDir != null && launcherShellDir.isDirectory && launcherParentSubpath.isNotBlank()) {
                collectFiles(
                    rootDir = launcherShellDir,
                    zipPrefix = "$CONTENT_PREFIX${launcherParentSubpath.trim('/')}/",
                    skipTopLevelDir = null,
                    out = items,
                )
            }
            for (extra in attachedExtras) {
                if (extra.isDirectory) {
                    collectFiles(
                        rootDir = extra,
                        zipPrefix = "$CONTENT_PREFIX${extra.name}/",
                        skipTopLevelDir = null,
                        out = items,
                    )
                } else if (extra.isFile && extra.name !in SKIP_FILE_NAMES) {
                    items += ("$CONTENT_PREFIX${extra.name}" to extra)
                }
            }
        } else if (manifest.layout == LAYOUT_DATA_ONLY && dataDir != null) {
            collectFiles(
                rootDir = dataDir,
                zipPrefix = CONTENT_PREFIX,
                skipTopLevelDir = null,
                out = items,
            )
        }

        val total = items.size
        ZipOutputStream(output).use { zos ->
            val manifestBytes = manifest.toJson().toString(2).toByteArray(Charsets.UTF_8)
            val manifestEntry = ZipEntry(MANIFEST_NAME).apply {
                time = System.currentTimeMillis()
            }
            zos.putNextEntry(manifestEntry)
            zos.write(manifestBytes)
            zos.closeEntry()

            val buffer = ByteArray(64 * 1024)
            items.forEachIndexed { index, (zipPath, file) ->
                val ext = file.extension.lowercase(Locale.US)
                val entry = ZipEntry(zipPath).apply {
                    time = file.lastModified().takeIf { it > 0L } ?: System.currentTimeMillis()
                }
                if (ext in STORE_EXTENSIONS) {
                    val crc = computeCrc32(file, buffer)
                    entry.method = ZipEntry.STORED
                    entry.size = file.length()
                    entry.compressedSize = file.length()
                    entry.crc = crc
                } else {
                    entry.method = ZipEntry.DEFLATED
                }
                zos.putNextEntry(entry)
                FileInputStream(file).use { fis ->
                    while (true) {
                        val read = fis.read(buffer)
                        if (read <= 0) break
                        zos.write(buffer, 0, read)
                    }
                }
                zos.closeEntry()
                if ((index + 1) % 30 == 0 || index + 1 == total) {
                    onProgress(ArchiveProgress(index + 1, total, "正在打包 ${index + 1}/$total…"))
                }
            }
        }
    }

    private fun collectFiles(
        rootDir: File,
        zipPrefix: String,
        skipTopLevelDir: String?,
        out: MutableList<Pair<String, File>>,
    ) {
        if (!rootDir.isDirectory) return
        val stack = ArrayDeque<Pair<File, String>>()
        stack.add(rootDir to "")
        while (stack.isNotEmpty()) {
            val (dir, relBase) = stack.removeLast()
            val children = dir.listFiles()?.sortedBy { it.name } ?: continue
            for (child in children) {
                if (java.nio.file.Files.isSymbolicLink(child.toPath())) continue
                if (child.name in SKIP_FILE_NAMES) continue
                if (relBase.isEmpty() && skipTopLevelDir != null && child.isDirectory && child.name == skipTopLevelDir) {
                    continue
                }
                val rel = if (relBase.isEmpty()) child.name else "$relBase/${child.name}"
                if (child.isDirectory) {
                    stack.add(child to rel)
                } else if (child.isFile) {
                    out += ("$zipPrefix$rel" to child)
                }
            }
        }
    }

    private fun computeCrc32(file: File, buffer: ByteArray): Long {
        val crc = CRC32()
        FileInputStream(file).use { fis ->
            while (true) {
                val read = fis.read(buffer)
                if (read <= 0) break
                crc.update(buffer, 0, read)
            }
        }
        return crc.value
    }
}
