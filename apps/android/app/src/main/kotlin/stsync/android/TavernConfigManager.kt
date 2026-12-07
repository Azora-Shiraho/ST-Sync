package stsync.android

import android.content.Context
import android.util.AtomicFile
import java.io.File
import java.io.FileOutputStream

data class TavernConfigValues(
    // 插件与扩展
    val enableExtensions: Boolean = true,
    val enableServerPlugins: Boolean = false,
    val enableServerPluginsAutoUpdate: Boolean = true,
    // 访问与安全（本机运行项）
    val port: Int = 18884,
    val listen: Boolean = false,
    val whitelistMode: Boolean = true,
    val basicAuthMode: Boolean = false,
    val enableUserAccounts: Boolean = false,
    // 性能与备份
    val lazyLoadCharacters: Boolean = false,
    val thumbnailsEnabled: Boolean = true,
    val numberOfBackups: Int = 50,
)

data class TavernConfigSnapshot(
    val configFile: File,
    val values: TavernConfigValues,
    val rawYaml: String,
    val fileExists: Boolean,
)

/**
 * Lossless line-preserving reader/writer for SillyTavern's `config.yaml`.
 * Preserves all existing comments, blank lines, inline comments, and unknown keys,
 * and always writes `config.yaml.bak` before atomically saving changes.
 */
object TavernConfigManager {
    private val keyLineRegex = Regex("""^(\s*)([A-Za-z0-9_.-]+)\s*:(.*)$""")

    fun resolveConfigFile(context: Context): File {
        val root = File(context.filesDir, "embedded")
        return File(root, "config.yaml")
    }

    private fun seedRawYamlIfMissing(context: Context, configFile: File): String {
        if (configFile.isFile) {
            return configFile.readText(Charsets.UTF_8)
        }
        val instance = RuntimeStore(context, "embedded").instance()
        val tavernDir = instance.installPath.takeIf { it.isNotBlank() }?.let(::File)
            ?: File(context.filesDir, "embedded/tavern")
        val template = listOf(
            File(tavernDir, "default/config.yaml"),
            File(tavernDir, "config.yaml"),
        ).firstOrNull { it.isFile }
        if (template != null) {
            return template.readText(Charsets.UTF_8)
        }
        val port = instance.port.takeIf { it in 1..65535 } ?: 18884
        return """
            |# SillyTavern configuration managed by ST-Sync
            |port: $port
            |listen: false
            |whitelistMode: true
            |basicAuthMode: false
            |enableUserAccounts: false
            |enableExtensions: true
            |enableServerPlugins: false
            |enableServerPluginsAutoUpdate: true
            |performance:
            |  lazyLoadCharacters: false
            |thumbnails:
            |  enabled: true
            |backups:
            |  common:
            |    numberOfBackups: 50
            |
        """.trimMargin()
    }

    fun load(context: Context): TavernConfigSnapshot {
        val configFile = resolveConfigFile(context)
        val instancePort = RuntimeStore(context, "embedded").instance().port.takeIf { it in 1..65535 } ?: 18884
        val raw = seedRawYamlIfMissing(context, configFile)
        val parsed = parseValues(raw, defaultPort = instancePort)
        return TavernConfigSnapshot(
            configFile = configFile,
            values = parsed,
            rawYaml = raw,
            fileExists = configFile.isFile,
        )
    }

    fun loadRaw(context: Context): String = load(context).rawYaml

    fun save(context: Context, updated: TavernConfigValues): Result<TavernConfigSnapshot> = runCatching {
        require(updated.port in 1..65535) { "端口必须在 1 到 65535 之间" }
        require(updated.numberOfBackups in 0..9999) { "备份保留份数必须在 0 到 9999 之间" }

        val configFile = resolveConfigFile(context)
        val currentRaw = seedRawYamlIfMissing(context, configFile)
        val currentValues = parseValues(currentRaw, defaultPort = updated.port)

        val changes = linkedMapOf<String, String>()
        if (updated.enableExtensions != currentValues.enableExtensions || !hasKey(currentRaw, "enableExtensions")) {
            changes["enableExtensions"] = updated.enableExtensions.toString()
        }
        if (updated.enableServerPlugins != currentValues.enableServerPlugins || !hasKey(currentRaw, "enableServerPlugins")) {
            changes["enableServerPlugins"] = updated.enableServerPlugins.toString()
        }
        if (updated.enableServerPluginsAutoUpdate != currentValues.enableServerPluginsAutoUpdate || !hasKey(currentRaw, "enableServerPluginsAutoUpdate")) {
            changes["enableServerPluginsAutoUpdate"] = updated.enableServerPluginsAutoUpdate.toString()
        }
        if (updated.port != currentValues.port || !hasKey(currentRaw, "port")) {
            changes["port"] = updated.port.toString()
        }
        if (updated.listen != currentValues.listen || !hasKey(currentRaw, "listen")) {
            changes["listen"] = updated.listen.toString()
        }
        if (updated.whitelistMode != currentValues.whitelistMode || !hasKey(currentRaw, "whitelistMode")) {
            changes["whitelistMode"] = updated.whitelistMode.toString()
        }
        if (updated.basicAuthMode != currentValues.basicAuthMode || !hasKey(currentRaw, "basicAuthMode")) {
            changes["basicAuthMode"] = updated.basicAuthMode.toString()
        }
        if (updated.enableUserAccounts != currentValues.enableUserAccounts || !hasKey(currentRaw, "enableUserAccounts")) {
            changes["enableUserAccounts"] = updated.enableUserAccounts.toString()
        }
        if (updated.lazyLoadCharacters != currentValues.lazyLoadCharacters || !hasKey(currentRaw, "performance.lazyLoadCharacters")) {
            changes["performance.lazyLoadCharacters"] = updated.lazyLoadCharacters.toString()
        }
        if (updated.thumbnailsEnabled != currentValues.thumbnailsEnabled || !hasKey(currentRaw, "thumbnails.enabled")) {
            changes["thumbnails.enabled"] = updated.thumbnailsEnabled.toString()
        }
        if (updated.numberOfBackups != currentValues.numberOfBackups || !hasKey(currentRaw, "backups.common.numberOfBackups")) {
            changes["backups.common.numberOfBackups"] = updated.numberOfBackups.toString()
        }

        val patched = patchYamlLossless(currentRaw, changes)
        writeAtomicWithBackup(configFile, patched)
        syncRuntimePortIfChanged(context, updated.port)

        TavernConfigSnapshot(
            configFile = configFile,
            values = parseValues(patched, defaultPort = updated.port),
            rawYaml = patched,
            fileExists = true,
        )
    }

    fun saveRaw(context: Context, rawYaml: String): Result<TavernConfigSnapshot> = runCatching {
        validateBasicYaml(rawYaml)
        val configFile = resolveConfigFile(context)
        writeAtomicWithBackup(configFile, rawYaml)
        val instancePort = RuntimeStore(context, "embedded").instance().port.takeIf { it in 1..65535 } ?: 18884
        val parsed = parseValues(rawYaml, defaultPort = instancePort)
        syncRuntimePortIfChanged(context, parsed.port)
        TavernConfigSnapshot(
            configFile = configFile,
            values = parsed,
            rawYaml = rawYaml,
            fileExists = true,
        )
    }

    private fun syncRuntimePortIfChanged(context: Context, newPort: Int) {
        if (newPort !in 1..65535) return
        val store = RuntimeStore(context, "embedded")
        val current = store.instance()
        if (current.managed && current.port != newPort) {
            store.update { it.copy(port = newPort) }
            runCatching { EmbeddedHost.configure(context) }
        }
    }

    private fun writeAtomicWithBackup(configFile: File, content: String) {
        configFile.parentFile?.mkdirs()
        if (configFile.isFile) {
            val backupFile = File(configFile.parentFile, "${configFile.name}.bak")
            configFile.copyTo(backupFile, overwrite = true)
        }
        val atomic = AtomicFile(configFile)
        var out: FileOutputStream? = null
        try {
            out = atomic.startWrite()
            out.write(content.toByteArray(Charsets.UTF_8))
            atomic.finishWrite(out)
        } catch (error: Exception) {
            if (out != null) atomic.failWrite(out)
            throw error
        }
    }

    private fun validateBasicYaml(rawYaml: String) {
        require(rawYaml.isNotBlank()) { "配置内容不能为空" }
        rawYaml.lines().forEachIndexed { idx, line ->
            val trimmed = line.trim()
            if (trimmed.isEmpty() || trimmed.startsWith("#")) return@forEachIndexed
            require(!line.startsWith("\t")) { "第 ${idx + 1} 行包含制表符缩进，YAML 仅支持空格缩进" }
        }
    }

    private fun splitValueAndComment(rest: String): Pair<String, String> {
        var inSingle = false
        var inDouble = false
        for (i in rest.indices) {
            val ch = rest[i]
            when {
                ch == '\'' && !inDouble -> inSingle = !inSingle
                ch == '"' && !inSingle && (i == 0 || rest[i - 1] != '\\') -> inDouble = !inDouble
                ch == '#' && !inSingle && !inDouble && (i == 0 || rest[i - 1].isWhitespace()) -> {
                    val valuePart = rest.substring(0, i)
                    val commentPart = rest.substring(i)
                    return valuePart to commentPart
                }
            }
        }
        return rest to ""
    }

    private fun parseKeyMap(rawYaml: String): Map<String, String> {
        val result = linkedMapOf<String, String>()
        val stack = mutableListOf<Pair<Int, String>>()
        for (line in rawYaml.lines()) {
            val trimmed = line.trim()
            if (trimmed.isEmpty() || trimmed.startsWith("#")) continue
            val match = keyLineRegex.matchEntire(line) ?: continue
            val indent = match.groupValues[1].length
            val key = match.groupValues[2]
            val rest = match.groupValues[3]
            while (stack.isNotEmpty() && stack.last().first >= indent) {
                stack.removeAt(stack.lastIndex)
            }
            val (rawVal, _) = splitValueAndComment(rest)
            val cleaned = rawVal.trim().removeSurrounding("\"").removeSurrounding("'")
            val fullPath = if (stack.isEmpty()) key else "${stack.joinToString(".") { it.second }}.$key"
            if (cleaned.isEmpty()) {
                stack.add(indent to key)
            } else {
                result[fullPath] = cleaned
            }
        }
        return result
    }

    private fun hasKey(rawYaml: String, path: String): Boolean = path in parseKeyMap(rawYaml)

    private fun parseValues(rawYaml: String, defaultPort: Int): TavernConfigValues {
        val map = parseKeyMap(rawYaml)
        fun boolOf(key: String, default: Boolean): Boolean =
            when (map[key]?.lowercase()) {
                "true", "yes", "on", "1" -> true
                "false", "no", "off", "0" -> false
                else -> default
            }
        fun intOf(key: String, default: Int): Int =
            map[key]?.toIntOrNull() ?: default

        return TavernConfigValues(
            enableExtensions = boolOf("enableExtensions", true),
            enableServerPlugins = boolOf("enableServerPlugins", false),
            enableServerPluginsAutoUpdate = boolOf("enableServerPluginsAutoUpdate", true),
            port = intOf("port", defaultPort).coerceIn(1, 65535),
            listen = boolOf("listen", false),
            whitelistMode = boolOf("whitelistMode", true),
            basicAuthMode = boolOf("basicAuthMode", false),
            enableUserAccounts = boolOf("enableUserAccounts", false),
            lazyLoadCharacters = boolOf("performance.lazyLoadCharacters", false),
            thumbnailsEnabled = boolOf("thumbnails.enabled", true),
            numberOfBackups = intOf("backups.common.numberOfBackups", 50).coerceAtLeast(0),
        )
    }

    internal fun patchYamlLossless(rawYaml: String, updates: Map<String, String>): String {
        if (updates.isEmpty()) return rawYaml
        val lineSep = if (rawYaml.contains("\r\n")) "\r\n" else "\n"
        val trailingNewline = rawYaml.endsWith("\n")
        val lines = rawYaml.replace("\r\n", "\n").split("\n").toMutableList()
        if (trailingNewline && lines.isNotEmpty() && lines.last().isEmpty()) {
            lines.removeAt(lines.lastIndex)
        }

        val remaining = updates.toMutableMap()
        val stack = mutableListOf<Pair<Int, String>>()

        for (i in lines.indices) {
            val line = lines[i]
            val trimmed = line.trim()
            if (trimmed.isEmpty() || trimmed.startsWith("#")) continue
            val match = keyLineRegex.matchEntire(line) ?: continue
            val indentStr = match.groupValues[1]
            val indent = indentStr.length
            val key = match.groupValues[2]
            val rest = match.groupValues[3]

            while (stack.isNotEmpty() && stack.last().first >= indent) {
                stack.removeAt(stack.lastIndex)
            }
            val (rawVal, inlineComment) = splitValueAndComment(rest)
            val fullPath = if (stack.isEmpty()) key else "${stack.joinToString(".") { it.second }}.$key"
            if (rawVal.trim().isEmpty()) {
                stack.add(indent to key)
            } else {
                val newValue = remaining.remove(fullPath)
                if (newValue != null) {
                    val commentSuffix = if (inlineComment.isNotEmpty()) " $inlineComment" else ""
                    lines[i] = "$indentStr$key: $newValue$commentSuffix"
                }
            }
        }

        // Insert any remaining missing keys into existing parent blocks or append cleanly.
        for ((path, value) in remaining) {
            insertMissingKey(lines, path.split("."), value)
        }

        return lines.joinToString(lineSep) + if (trailingNewline || lines.isNotEmpty()) lineSep else ""
    }

    private fun insertMissingKey(lines: MutableList<String>, segments: List<String>, value: String) {
        if (segments.size == 1) {
            lines.add("${segments[0]}: $value")
            return
        }
        // Try to find the deepest existing ancestor section.
        var matchedDepth = 0
        var anchorLine = -1
        var anchorIndent = -2
        val stack = mutableListOf<Pair<Int, String>>()
        for (i in lines.indices) {
            val line = lines[i]
            val trimmed = line.trim()
            if (trimmed.isEmpty() || trimmed.startsWith("#")) continue
            val match = keyLineRegex.matchEntire(line) ?: continue
            val indent = match.groupValues[1].length
            val key = match.groupValues[2]
            val (rawVal, _) = splitValueAndComment(match.groupValues[3])
            while (stack.isNotEmpty() && stack.last().first >= indent) {
                stack.removeAt(stack.lastIndex)
            }
            if (rawVal.trim().isEmpty()) {
                stack.add(indent to key)
                val stackKeys = stack.map { it.second }
                if (stackKeys.size < segments.size && stackKeys == segments.subList(0, stackKeys.size)) {
                    if (stackKeys.size >= matchedDepth) {
                        matchedDepth = stackKeys.size
                        anchorLine = i
                        anchorIndent = indent
                    }
                }
            }
        }

        val toInsert = mutableListOf<String>()
        val baseIndent = if (matchedDepth == 0) 0 else anchorIndent + 2
        for (depth in matchedDepth until segments.lastIndex) {
            val pad = " ".repeat(baseIndent + (depth - matchedDepth) * 2)
            toInsert.add("$pad${segments[depth]}:")
        }
        val leafPad = " ".repeat(baseIndent + (segments.lastIndex - matchedDepth) * 2)
        toInsert.add("$leafPad${segments.last()}: $value")

        if (anchorLine >= 0) {
            lines.addAll(anchorLine + 1, toInsert)
        } else {
            lines.addAll(toInsert)
        }
    }
}
