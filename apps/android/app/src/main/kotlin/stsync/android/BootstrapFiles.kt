package stsync.android

import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.LinkOption
import java.security.MessageDigest
import java.text.Normalizer
import java.util.Locale

// Bootstrap files never share a namespace with daily receives or live instances.
internal object BootstrapFiles {
    fun digest(bytes: ByteArray): String = "sha256:" + MessageDigest.getInstance("SHA-256")
        .digest(bytes).joinToString("") { "%02x".format(it) }

    fun hash(file: File, check: () -> Unit = {}): String {
        require(Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS)) { "暂存内容不是普通文件" }
        val digest = MessageDigest.getInstance("SHA-256")
        file.inputStream().buffered().use { input ->
            val buffer = ByteArray(128 * 1024)
            while (true) {
                check()
                val count = input.read(buffer)
                if (count < 0) break
                digest.update(buffer, 0, count)
            }
        }
        return "sha256:" + digest.digest().joinToString("") { "%02x".format(it) }
    }

    fun path(value: String): String {
        require(Charsets.UTF_8.newEncoder().canEncode(value)) { "初始化路径不是有效 Unicode" }
        require(value.isNotEmpty() && value.toByteArray(Charsets.UTF_8).size <= 4096) { "初始化路径长度无效" }
        require(!value.startsWith('/') && '\\' !in value && ':' !in value && value.none { it.code < 32 || it.code == 127 }) {
            "初始化路径不安全"
        }
        require(value.split('/').all { it.toByteArray(Charsets.UTF_8).size <= 255 && it.isNotEmpty() && it != "." && it != ".." && !it.endsWith('.') && !it.endsWith(' ') }) {
            "初始化路径包含无效分量"
        }
        return value
    }

    fun collisionKey(path: String): String = Normalizer.normalize(path(path), Normalizer.Form.NFC).lowercase(Locale.ROOT)

    fun isolatedJobName(peer: String, job: String): String = digest((peer.length.toString() + ":" + peer + job).toByteArray())
        .removePrefix("sha256:")

    fun child(root: File, relative: String): File {
        path(relative)
        val child = File(root, relative)
        require(child.canonicalPath.startsWith(root.canonicalPath + File.separator)) { "初始化路径越界" }
        var current: File? = child
        while (current != null && current != root) {
            require(!Files.isSymbolicLink(current.toPath())) { "初始化路径含符号链接" }
            current = current.parentFile
        }
        return child
    }

    fun copyNew(source: File, root: File, path: String, check: () -> Unit) {
        val target = child(root, path)
        require(target.parentFile!!.mkdirs() || target.parentFile!!.isDirectory)
        // CREATE_NEW is the final no-overwrite guard, including races.
        Files.newOutputStream(target.toPath(), java.nio.file.StandardOpenOption.CREATE_NEW,
            java.nio.file.StandardOpenOption.WRITE).use { output ->
            source.inputStream().use { input ->
                val buffer = ByteArray(128 * 1024)
                while (true) {
                    check()
                    val count = input.read(buffer)
                    if (count < 0) break
                    output.write(buffer, 0, count)
                }
            }
        }
        FileOutputStream(target, true).use { it.fd.sync() }
    }
}

// The desktop classifies the data root case-insensitively. Preserve every
// descendant's exact filename while projecting that root into private data.
internal fun bootstrapDataRelative(path: String): String? {
    val slash = path.indexOf('/')
    if (slash <= 0 || !path.substring(0, slash).equals("data", ignoreCase = true)) return null
    return path.substring(slash + 1)
}
