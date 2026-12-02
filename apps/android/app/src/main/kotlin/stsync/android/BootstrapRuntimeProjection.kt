package stsync.android

import android.content.Context
import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardOpenOption
import java.nio.file.attribute.BasicFileAttributes
import java.security.MessageDigest
import java.util.UUID

/** A disposable native-runtime derivation, never an immutable import or source receipt.
 * No persistent marker can recreate Attempt authority; retries create a new copy.
 */
internal class BootstrapRuntimeProjection(context: Context) {
    private val root = File(context.filesDir.canonicalFile, "embedded/bootstrap-runtime")
    private data class Item(val directory: Boolean, val size: Long, val digest: String)
    internal class Attempt private constructor(
        val directory: File, val jobId: String, val importAttemptId: String,
        private val original: BootstrapImportAdapter.Prepared,
        private val roster: Map<String, Item>,
    ) {
        private var ready = false
        fun admit(adapter: BootstrapImportAdapter, dependenciesReady: (File) -> Boolean, check: () -> Unit): BootstrapImportAdapter.Prepared {
            ready = false
            check()
            val verified = adapter.reopen(jobId, importAttemptId, false, check)
            require(verified.job == original.job && verified.sourceDirectory.canonicalFile == original.sourceDirectory.canonicalFile)
            val actual = scan(directory, check)
            val actualFiltered = actual.filterKeys { !adaptable(it) }
            val rosterFiltered = roster.filterKeys { !adaptable(it) }
            if (actualFiltered != rosterFiltered) {
                val added = (actualFiltered.keys - rosterFiltered.keys).take(5)
                val removed = (rosterFiltered.keys - actualFiltered.keys).take(5)
                val changed = actualFiltered.keys.intersect(rosterFiltered.keys)
                    .filter { actualFiltered[it] != rosterFiltered[it] }.take(5)
                val detail = listOfNotNull(
                    added.takeIf { it.isNotEmpty() }?.let { "新增: ${it.joinToString(", ")}" },
                    removed.takeIf { it.isNotEmpty() }?.let { "缺失: ${it.joinToString(", ")}" },
                    changed.takeIf { it.isNotEmpty() }?.let { "变更: ${it.joinToString(", ")}" },
                ).joinToString("；")
                throw IllegalArgumentException("Runtime derivation changed source files outside native dependencies ($detail)")
            }
            require(actual["node_modules"]?.directory == true &&
                actual[".stsync-dependencies-ready"]?.directory == false && dependenciesReady(directory)) {
                "Native runtime dependencies are not prepared"
            }
            check(); ready = true
            return verified
        }
        fun requireReady(job: String, attempt: String, path: File) {
            require(ready && job == jobId && attempt == importAttemptId && path.absoluteFile == directory.absoluteFile) {
                "Runtime derivation is not bound to this import attempt"
            }
        }
        companion object {
            internal fun create(prepared: BootstrapImportAdapter.Prepared, destination: File, check: () -> Unit): Attempt {
                val before = scan(prepared.sourceDirectory, check)
                val reserve = prepared.job.reserveBytes
                require(reserve >= 0)
                val bytes = before.values.fold(0L) { sum, item -> Math.addExact(sum, item.size) }
                require(destination.parentFile.usableSpace - reserve > bytes) { "手机空间不足，无法准备运行副本" }
                Files.createDirectory(destination.toPath())
                fun storage(required: Long) {
                    check()
                    require(required >= 0 && destination.usableSpace - reserve > required) {
                        "手机空间不足，已停止准备，原酒馆未更改"
                    }
                }
                for ((name, item) in before.entries.sortedWith(compareBy({ it.key.count { c -> c == '/' } }, { it.key }))) {
                    storage(item.size)
                    val output = BootstrapFiles.child(destination, name)
                    if (item.directory) Files.createDirectory(output.toPath()) else {
                        val input = BootstrapFiles.child(prepared.sourceDirectory, name)
                        val attrs = Files.readAttributes(input.toPath(), BasicFileAttributes::class.java, NOFOLLOW_LINKS)
                        require(attrs.isRegularFile && attrs.size() == item.size)
                        Files.newInputStream(input.toPath(), NOFOLLOW_LINKS).use { source ->
                            Files.newOutputStream(output.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE).use { target ->
                                val buffer = ByteArray(65536); var count = 0L
                                while (true) {
                                    check(); val n = source.read(buffer); if (n < 0) break
                                    count = Math.addExact(count, n.toLong()); require(count <= item.size)
                                    storage(n.toLong())
                                    target.write(buffer, 0, n)
                                }
                                require(count == item.size)
                            }
                        }
                    }
                }
                storage(0)
                require(scan(prepared.sourceDirectory, check) == before && scan(destination, check) == before) {
                    "Immutable import changed during runtime derivation"
                }
                return Attempt(destination, prepared.job.jobId, prepared.attemptId, prepared, before)
            }
        }
    }
    fun create(adapter: BootstrapImportAdapter, job: String, attempt: String, check: () -> Unit): Attempt {
        val prepared = adapter.reopen(job, attempt, false, check)
        require(prepared.job.version == 2)
        noLinks(root, root.parentFile)
        Files.createDirectories(root.toPath()); noLinks(root, root.parentFile)
        val destination = File(root, UUID.randomUUID().toString())
        val result = Attempt.create(prepared, destination, check)
        val again = adapter.reopen(job, attempt, false, check)
        require(again.job == prepared.job && again.sourceDirectory.canonicalFile == prepared.sourceDirectory.canonicalFile)
        check()
        return result
    }
    companion object {
        private fun adaptable(name: String) = name == "node_modules" || name.startsWith("node_modules/") || name == ".stsync-dependencies-ready"
        private fun noLinks(file: File, boundary: File? = null) {
            val stop = boundary?.canonicalFile
            var next: File? = file.absoluteFile
            while (next != null) {
                if (stop != null && next == stop) break
                require(!Files.isSymbolicLink(next.toPath())) { "运行目录包含不支持的符号链接：${next.name}" }
                next = next.parentFile
            }
        }
        private fun scan(root: File, check: () -> Unit): Map<String, Item> {
            val canonicalRoot = root.canonicalFile
            val rootPath = canonicalRoot.toPath()
            noLinks(canonicalRoot, canonicalRoot.parentFile)
            require(Files.isDirectory(rootPath, NOFOLLOW_LINKS)) { "导入目录不存在或不可读" }
            val entries = linkedMapOf<String, Item>(); val collisions = hashSetOf<String>(); var total = 0L
            Files.walkFileTree(rootPath, object : java.nio.file.SimpleFileVisitor<java.nio.file.Path>() {
                private fun name(path: java.nio.file.Path): String {
                    check(); require(entries.size < 500000) { "酒馆文件数量超出上限" }
                    val name = BootstrapFiles.path(rootPath.relativize(path).toString().replace(File.separatorChar, '/'))
                    require(collisions.add(BootstrapFiles.collisionKey(name))) { "存在大小写冲突的文件路径：$name" }
                    noLinks(path.toFile(), canonicalRoot)
                    require(BootstrapFiles.child(canonicalRoot, name).canonicalFile.toPath() == path.toFile().canonicalFile.toPath()) {
                        "文件路径校验失败：$name"
                    }
                    return name
                }
                override fun preVisitDirectory(path: java.nio.file.Path, attrs: BasicFileAttributes): java.nio.file.FileVisitResult {
                    check(); require(attrs.isDirectory && !attrs.isSymbolicLink) { "目录中包含不支持的符号链接" }
                    if (path != rootPath) entries[name(path)] = Item(true, 0, "")
                    return java.nio.file.FileVisitResult.CONTINUE
                }
                override fun visitFile(path: java.nio.file.Path, attrs: BasicFileAttributes): java.nio.file.FileVisitResult {
                    require(attrs.isRegularFile && !attrs.isSymbolicLink) { "包含不支持的特殊文件或符号链接" }
                    val name = name(path); total = Math.addExact(total, attrs.size())
                    require(total <= 64L * 1024 * 1024 * 1024) { "酒馆总大小超出 64 GB 上限" }
                    val digest = MessageDigest.getInstance("SHA-256"); var count = 0L
                    Files.newInputStream(path, NOFOLLOW_LINKS).use { input ->
                        val buffer = ByteArray(65536)
                        while (true) { check(); val n = input.read(buffer); if (n < 0) break
                            count = Math.addExact(count, n.toLong())
                            require(count <= attrs.size()) { "文件在校验期间发生变化：$name" }
                            digest.update(buffer, 0, n)
                        }
                    }
                    val after = Files.readAttributes(path, BasicFileAttributes::class.java, NOFOLLOW_LINKS)
                    require(count == attrs.size() && after.isRegularFile && attrs.fileKey() == after.fileKey() &&
                        attrs.size() == after.size() && attrs.lastModifiedTime() == after.lastModifiedTime()) {
                        "文件在校验期间被修改：$name"
                    }
                    entries[name] = Item(false, count, digest.digest().joinToString("") { "%02x".format(it) })
                    return java.nio.file.FileVisitResult.CONTINUE
                }
            })
            check(); return entries
        }
    }
}
