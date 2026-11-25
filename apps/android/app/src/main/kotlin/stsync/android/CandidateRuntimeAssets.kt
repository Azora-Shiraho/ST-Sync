package stsync.android

import android.content.Context
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.io.ByteArrayInputStream
import java.io.File
import java.nio.file.Files
import java.security.MessageDigest
import java.util.zip.ZipInputStream

/** Exact candidate bytes, not a production qualification or a continuity permit. */
internal class CandidateRuntimeAssets private constructor(
    private val inputs: Map<String, String?>,
    private val outputs: Map<String, String>,
    private val overlay: Map<String, ByteArray>,
) {
    /** Only call for a new, isolated source staging tree, never an active installation. */
    fun applyToStaging(source: File) {
        require(source.isDirectory && !Files.isSymbolicLink(source.toPath())) { "候选源码暂存目录无效" }
        require(!File(source, MARKER_NAME).exists()) { "候选标记已存在，未覆盖源码" }
        // Validate every input before the first write. Partial failure remains in staging.
        inputs.forEach { (path, expected) ->
            val file = safeFile(source, path)
            require(if (expected == null) !file.exists() else file.isFile && hashFile(file) == expected) {
                "候选补丁输入不匹配，未启用源码: $path"
            }
        }
        overlay.forEach { (path, bytes) ->
            val file = safeFile(source, path)
            require(file.parentFile!!.isDirectory || file.parentFile!!.mkdirs()) { "无法准备候选源码目录" }
            safeFile(source, path).outputStream().use { it.write(bytes) }
        }
        verifyInstalled(source)
    }

    fun verifyInstalled(source: File) {
        require(source.isDirectory && !Files.isSymbolicLink(source.toPath())) { "候选源码目录无效" }
        val marker = safeFile(source, MARKER_NAME)
        require(marker.isFile && hashFile(marker) == MARKER_HASH) {
            "当前酒馆未安装匹配候选源码；请显式更新并保留恢复点，未改动原资料"
        }
        outputs.forEach { (path, expected) ->
            val file = safeFile(source, path)
            require(file.isFile && hashFile(file) == expected) { "候选源码缺失或已变化，未启动: $path" }
        }
    }

    companion object {
        const val PATCH_COUNT = 48
        const val OUTPUT_COUNT = 79
        const val BASELINE_HASH = "c627f8783b22c87e77c922b09560b9a28f2401ad0ca8dd852f8e83462508bf3e"
        const val MARKER_HASH = "b9fc2007e6cf0b210267e42c9fdc142690b0fbc3397ae3cb936d4731543c0bf6"
        const val UPSTREAM = "82b64a45c34facbc98ff4b9f33c067d3ccab6a17"
        const val MARKER_NAME = "OFFLINE_FIXTURE_ONLY.json"
        private const val MAX_BYTES = 16 * 1024 * 1024

        fun load(context: Context): CandidateRuntimeAssets = load { name ->
            context.assets.open(name).use { input ->
                val bytes = readBounded(input, MAX_BYTES)
                require(bytes.size <= MAX_BYTES) { "候选资产超过限制" }
                bytes
            }
        }

        internal fun load(read: (String) -> ByteArray): CandidateRuntimeAssets {
            val manifest = JSONObject(read("embedded-components.json").toString(Charsets.UTF_8).removePrefix("\uFEFF"))
            val metadata = manifest.getJSONObject("candidate")
            require(metadata.getInt("schema") == 1 && metadata.getString("baselineDigest") == BASELINE_HASH &&
                metadata.getString("markerDigest") == MARKER_HASH && metadata.getString("upstreamCommit") == UPSTREAM &&
                manifest.getString("sourceCommit") == UPSTREAM && metadata.getInt("patchCount") == PATCH_COUNT &&
                metadata.getInt("outputCount") == OUTPUT_COUNT && metadata.getBoolean("partialTree") &&
                !metadata.getBoolean("productionEnabled")) { "候选资产资格或来源不匹配" }
            val raw = read("candidate-baseline.json")
            require(hash(raw) == BASELINE_HASH) { "候选清单摘要不匹配" }
            val baseline = JSONObject(raw.toString(Charsets.UTF_8))
            require(baseline.getString("commit") == UPSTREAM && baseline.getString("status") == "offline-candidate-only")
            val files = baseline.getJSONArray("files")
            val inputs = linkedMapOf<String, String?>()
            val outputs = linkedMapOf<String, String>()
            for (index in 0 until files.length()) {
                val item = files.getJSONObject(index)
                val path = item.getString("path")
                require(validPath(path) && path != MARKER_NAME && !outputs.containsKey(path))
                inputs[path] = if (item.isNull("input_sha256")) null else item.getString("input_sha256")
                outputs[path] = item.getString("output_sha256")
            }
            require(outputs.size == OUTPUT_COUNT)
            val archive = read("candidate-overlay.zip")
            require(archive.size <= MAX_BYTES && hash(archive) == metadata.getString("overlayDigest")) { "候选内容包摘要不匹配" }
            val sources = read("candidate-sources.zip")
            require(sources.size <= MAX_BYTES && hash(sources) == metadata.getString("sourcesDigest")) { "候选源码或许可附件缺失" }
            val expected = outputs + (MARKER_NAME to MARKER_HASH)
            val overlay = linkedMapOf<String, ByteArray>()
            var total = 0
            ZipInputStream(ByteArrayInputStream(archive)).use { zip ->
                while (true) {
                    val entry = zip.nextEntry ?: break
                    require(!entry.isDirectory && expected.containsKey(entry.name) && !overlay.containsKey(entry.name)) {
                        "候选内容包包含额外或重复路径"
                    }
                    val bytes = readBounded(zip, MAX_BYTES - total)
                    total += bytes.size
                    require(total <= MAX_BYTES && hash(bytes) == expected[entry.name]) { "候选内容摘要不匹配" }
                    overlay[entry.name] = bytes
                }
            }
            require(overlay.keys == expected.keys) { "候选内容包不完整" }
            return CandidateRuntimeAssets(inputs, outputs, overlay)
        }

        /** Existing stock installs require explicit update, not silent in-place patching. */
        fun verifyRuntime(context: Context) {
            val instance = RuntimeStore(context, "embedded").instance()
            val source = instance.installPath.takeIf { it.isNotBlank() }?.let(::File)
                ?: File(context.filesDir, "embedded/tavern")
            if (instance.source in setOf("github", "bundled") || File(source, MARKER_NAME).exists()) {
                if (instance.source in setOf("github", "bundled")) {
                    require(instance.commit.equals(UPSTREAM, ignoreCase = true)) { "请先更新酒馆" }
                }
                load(context).verifyInstalled(source)
            }
        }

        internal fun baselineName(source: File, commit: String): String =
            if (File(source, MARKER_NAME).exists()) "baseline-$commit-candidate-$BASELINE_HASH.json"
            else "baseline-$commit.json"

        private fun readBounded(input: InputStream, limit: Int): ByteArray {
            val output = ByteArrayOutputStream()
            val buffer = ByteArray(8192)
            var total = 0
            while (true) {
                val count = input.read(buffer)
                if (count < 0) break
                total += count
                require(total <= limit) { "候选资产超过限制" }
                output.write(buffer, 0, count)
            }
            return output.toByteArray()
        }

        private fun validPath(path: String) = path.isNotBlank() && !path.startsWith('/') &&
            '\\' !in path && ':' !in path && path.split('/').none { it.isBlank() || it == "." || it == ".." }

        private fun safeFile(root: File, path: String): File {
            require(validPath(path))
            var next = root.absoluteFile
            require(!Files.isSymbolicLink(next.toPath())) { "候选源码目录不能是链接" }
            for (part in path.split('/')) {
                next = File(next, part)
                require(!Files.isSymbolicLink(next.toPath())) { "候选源码路径不能是链接" }
            }
            require(next.canonicalPath.startsWith(root.canonicalPath + File.separator)) { "候选源码路径越界" }
            return next
        }

        private fun hashFile(file: File): String = file.inputStream().use { hash(readBounded(it, MAX_BYTES)) }

        private fun hash(bytes: ByteArray): String = MessageDigest.getInstance("SHA-256")
            .digest(bytes).joinToString("") { "%02x".format(it) }
    }
}
