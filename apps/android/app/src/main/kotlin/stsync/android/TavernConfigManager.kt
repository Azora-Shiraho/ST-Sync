package stsync.android

import android.content.Context
import android.util.AtomicFile
import java.io.File
import java.io.FileOutputStream

data class TavernConfigValues(
    // 1. 扩展与插件
    val extensionsEnabled: Boolean = true,
    val extensionsAutoUpdate: Boolean = true,
    val extensionsModelsAutoDownload: Boolean = true,
    val enableServerPlugins: Boolean = false,
    val enableServerPluginsAutoUpdate: Boolean = true,
    val gitBackend: String = "auto",
    // 2. 访问与网络（本机运行项）
    val port: Int = 18884,
    val listen: Boolean = false,
    val enableKeepAlive: Boolean = false,
    val enableCorsProxy: Boolean = false,
    val requestProxyEnabled: Boolean = false,
    val requestProxyUrl: String = "",
    val sslEnabled: Boolean = false,
    val sslCertPath: String = "./certs/cert.pem",
    val sslKeyPath: String = "./certs/privkey.pem",
    // 3. 安全与账号
    val whitelistMode: Boolean = true,
    val enableForwardedWhitelist: Boolean = true,
    val basicAuthMode: Boolean = false,
    val basicAuthUsername: String = "user",
    val basicAuthPassword: String = "password",
    val enableUserAccounts: Boolean = false,
    val enableDiscreetLogin: Boolean = false,
    val sessionTimeout: Int = -1,
    val allowKeysExposure: Boolean = false,
    // 4. 性能与缩略图
    val lazyLoadCharacters: Boolean = false,
    val useDiskCache: Boolean = true,
    val memoryCacheCapacity: String = "100mb",
    val requestCompressionEnabled: Boolean = false,
    val thumbnailsEnabled: Boolean = true,
    val thumbnailsQuality: Int = 95,
    val thumbnailsFormat: String = "jpg",
    // 5. 自动备份
    val allowFullDataBackup: Boolean = true,
    val numberOfBackups: Int = 50,
    val chatBackupEnabled: Boolean = true,
    val chatBackupCheckIntegrity: Boolean = true,
    val chatBackupMaxTotal: Int = -1,
    // 6. AI 接口专项
    val claudeSystemPromptCache: Boolean = false,
    val claudeCachingAtDepth: Int = -1,
    val claudeExtendedTtl: Boolean = false,
    val claudeAdaptiveThinking: Boolean = false,
    val geminiApiVersion: String = "v1beta",
    val geminiThoughtSignatures: Boolean = true,
    val geminiSystemPromptCache: Boolean = false,
    val openaiRandomizeUserId: Boolean = false,
    val mistralEnablePrefix: Boolean = false,
    val ollamaKeepAlive: Int = -1,
    // 7. 日志与系统
    val loggingAccessLog: Boolean = true,
    val loggingMinLevel: Int = 0,
    val skipContentCheck: Boolean = false,
    val enableDownloadableTokenizers: Boolean = true,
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
            |enableForwardedWhitelist: true
            |basicAuthMode: false
            |enableCorsProxy: false
            |enableUserAccounts: false
            |enableDiscreetLogin: false
            |sessionTimeout: -1
            |allowKeysExposure: false
            |extensions:
            |  enabled: true
            |  autoUpdate: true
            |enableServerPlugins: false
            |enableServerPluginsAutoUpdate: true
            |performance:
            |  lazyLoadCharacters: false
            |  useDiskCache: true
            |  memoryCacheCapacity: "100mb"
            |thumbnails:
            |  enabled: true
            |  quality: 95
            |  format: "jpg"
            |backups:
            |  allowFullDataBackup: true
            |  common:
            |    numberOfBackups: 50
            |  chat:
            |    enabled: true
            |    checkIntegrity: true
            |    maxTotalBackups: -1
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

    private fun quoteYamlString(value: String): String {
        val escaped = value.replace("\\", "\\\\").replace("\"", "\\\"")
        return "\"$escaped\""
    }

    fun save(context: Context, updated: TavernConfigValues): Result<TavernConfigSnapshot> = runCatching {
        require(updated.port in 1..65535) { "端口必须在 1 到 65535 之间" }
        require(updated.thumbnailsQuality in 1..100) { "缩略图质量必须在 1 到 100 之间" }
        require(updated.numberOfBackups in 0..9999) { "备份保留份数必须在 0 到 9999 之间" }
        require(updated.chatBackupMaxTotal in -1..10000) { "聊天备份上限必须在 -1 到 10000 之间" }

        val configFile = resolveConfigFile(context)
        val currentRaw = seedRawYamlIfMissing(context, configFile)
        val keyMap = parseKeyMap(currentRaw)
        val currentValues = parseValues(currentRaw, defaultPort = updated.port)

        val changes = linkedMapOf<String, String>()
        // 1. 扩展与插件
        if (updated.extensionsEnabled != currentValues.extensionsEnabled) {
            val extKey = when {
                "extensions.enabled" in keyMap -> "extensions.enabled"
                "enableExtensions" in keyMap -> "enableExtensions"
                else -> "extensions.enabled"
            }
            changes[extKey] = updated.extensionsEnabled.toString()
        }
        if (updated.extensionsAutoUpdate != currentValues.extensionsAutoUpdate) {
            changes["extensions.autoUpdate"] = updated.extensionsAutoUpdate.toString()
        }
        if (updated.extensionsModelsAutoDownload != currentValues.extensionsModelsAutoDownload) {
            changes["extensions.models.autoDownload"] = updated.extensionsModelsAutoDownload.toString()
        }
        if (updated.enableServerPlugins != currentValues.enableServerPlugins) {
            changes["enableServerPlugins"] = updated.enableServerPlugins.toString()
        }
        if (updated.enableServerPluginsAutoUpdate != currentValues.enableServerPluginsAutoUpdate) {
            changes["enableServerPluginsAutoUpdate"] = updated.enableServerPluginsAutoUpdate.toString()
        }
        if (updated.gitBackend != currentValues.gitBackend) {
            changes["git.backend"] = if (updated.gitBackend in setOf("system", "builtin")) updated.gitBackend else "auto"
        }

        // 2. 访问与网络
        if (updated.port != currentValues.port || "port" !in keyMap) {
            changes["port"] = updated.port.toString()
        }
        if (updated.listen != currentValues.listen) {
            changes["listen"] = updated.listen.toString()
        }
        if (updated.enableKeepAlive != currentValues.enableKeepAlive) {
            changes["enableKeepAlive"] = updated.enableKeepAlive.toString()
        }
        if (updated.enableCorsProxy != currentValues.enableCorsProxy) {
            changes["enableCorsProxy"] = updated.enableCorsProxy.toString()
        }
        if (updated.requestProxyEnabled != currentValues.requestProxyEnabled) {
            changes["requestProxy.enabled"] = updated.requestProxyEnabled.toString()
        }
        if (updated.requestProxyUrl != currentValues.requestProxyUrl) {
            changes["requestProxy.url"] = quoteYamlString(updated.requestProxyUrl.trim())
        }
        if (updated.sslEnabled != currentValues.sslEnabled) {
            changes["ssl.enabled"] = updated.sslEnabled.toString()
        }
        if (updated.sslCertPath != currentValues.sslCertPath) {
            changes["ssl.certPath"] = quoteYamlString(updated.sslCertPath.trim())
        }
        if (updated.sslKeyPath != currentValues.sslKeyPath) {
            changes["ssl.keyPath"] = quoteYamlString(updated.sslKeyPath.trim())
        }

        // 3. 安全与账号
        if (updated.whitelistMode != currentValues.whitelistMode) {
            changes["whitelistMode"] = updated.whitelistMode.toString()
        }
        if (updated.enableForwardedWhitelist != currentValues.enableForwardedWhitelist) {
            changes["enableForwardedWhitelist"] = updated.enableForwardedWhitelist.toString()
        }
        if (updated.basicAuthMode != currentValues.basicAuthMode) {
            changes["basicAuthMode"] = updated.basicAuthMode.toString()
        }
        if (updated.basicAuthUsername != currentValues.basicAuthUsername) {
            changes["basicAuthUser.username"] = quoteYamlString(updated.basicAuthUsername.trim())
        }
        if (updated.basicAuthPassword != currentValues.basicAuthPassword) {
            changes["basicAuthUser.password"] = quoteYamlString(updated.basicAuthPassword)
        }
        if (updated.enableUserAccounts != currentValues.enableUserAccounts) {
            changes["enableUserAccounts"] = updated.enableUserAccounts.toString()
        }
        if (updated.enableDiscreetLogin != currentValues.enableDiscreetLogin) {
            changes["enableDiscreetLogin"] = updated.enableDiscreetLogin.toString()
        }
        if (updated.sessionTimeout != currentValues.sessionTimeout) {
            changes["sessionTimeout"] = updated.sessionTimeout.coerceIn(-1, 31536000).toString()
        }
        if (updated.allowKeysExposure != currentValues.allowKeysExposure) {
            changes["allowKeysExposure"] = updated.allowKeysExposure.toString()
        }

        // 4. 性能与缩略图
        if (updated.lazyLoadCharacters != currentValues.lazyLoadCharacters) {
            changes["performance.lazyLoadCharacters"] = updated.lazyLoadCharacters.toString()
        }
        if (updated.useDiskCache != currentValues.useDiskCache) {
            changes["performance.useDiskCache"] = updated.useDiskCache.toString()
        }
        val cleanCap = updated.memoryCacheCapacity.trim().ifEmpty { "100mb" }
        if (cleanCap != currentValues.memoryCacheCapacity) {
            changes["performance.memoryCacheCapacity"] = quoteYamlString(cleanCap)
        }
        if (updated.requestCompressionEnabled != currentValues.requestCompressionEnabled) {
            changes["performance.requestCompression.enabled"] = updated.requestCompressionEnabled.toString()
        }
        if (updated.thumbnailsEnabled != currentValues.thumbnailsEnabled) {
            changes["thumbnails.enabled"] = updated.thumbnailsEnabled.toString()
        }
        if (updated.thumbnailsQuality != currentValues.thumbnailsQuality) {
            changes["thumbnails.quality"] = updated.thumbnailsQuality.coerceIn(1, 100).toString()
        }
        val cleanFormat = if (updated.thumbnailsFormat == "png") "png" else "jpg"
        if (cleanFormat != currentValues.thumbnailsFormat) {
            changes["thumbnails.format"] = quoteYamlString(cleanFormat)
        }

        // 5. 自动备份
        if (updated.allowFullDataBackup != currentValues.allowFullDataBackup) {
            changes["backups.allowFullDataBackup"] = updated.allowFullDataBackup.toString()
        }
        if (updated.numberOfBackups != currentValues.numberOfBackups) {
            changes["backups.common.numberOfBackups"] = updated.numberOfBackups.toString()
        }
        if (updated.chatBackupEnabled != currentValues.chatBackupEnabled) {
            changes["backups.chat.enabled"] = updated.chatBackupEnabled.toString()
        }
        if (updated.chatBackupCheckIntegrity != currentValues.chatBackupCheckIntegrity) {
            changes["backups.chat.checkIntegrity"] = updated.chatBackupCheckIntegrity.toString()
        }
        if (updated.chatBackupMaxTotal != currentValues.chatBackupMaxTotal) {
            changes["backups.chat.maxTotalBackups"] = updated.chatBackupMaxTotal.toString()
        }

        // 6. AI 接口专项
        if (updated.claudeSystemPromptCache != currentValues.claudeSystemPromptCache) {
            changes["claude.enableSystemPromptCache"] = updated.claudeSystemPromptCache.toString()
        }
        if (updated.claudeCachingAtDepth != currentValues.claudeCachingAtDepth) {
            changes["claude.cachingAtDepth"] = updated.claudeCachingAtDepth.coerceIn(-1, 100).toString()
        }
        if (updated.claudeExtendedTtl != currentValues.claudeExtendedTtl) {
            changes["claude.extendedTTL"] = updated.claudeExtendedTtl.toString()
        }
        if (updated.claudeAdaptiveThinking != currentValues.claudeAdaptiveThinking) {
            changes["claude.enableAdaptiveThinking"] = updated.claudeAdaptiveThinking.toString()
        }
        if (updated.geminiApiVersion != currentValues.geminiApiVersion) {
            val v = if (updated.geminiApiVersion == "v1alpha") "v1alpha" else "v1beta"
            changes["gemini.apiVersion"] = quoteYamlString(v)
        }
        if (updated.geminiThoughtSignatures != currentValues.geminiThoughtSignatures) {
            changes["gemini.thoughtSignatures"] = updated.geminiThoughtSignatures.toString()
        }
        if (updated.geminiSystemPromptCache != currentValues.geminiSystemPromptCache) {
            changes["gemini.enableSystemPromptCache"] = updated.geminiSystemPromptCache.toString()
        }
        if (updated.openaiRandomizeUserId != currentValues.openaiRandomizeUserId) {
            changes["openai.randomizeUserId"] = updated.openaiRandomizeUserId.toString()
        }
        if (updated.mistralEnablePrefix != currentValues.mistralEnablePrefix) {
            changes["mistral.enablePrefix"] = updated.mistralEnablePrefix.toString()
        }
        if (updated.ollamaKeepAlive != currentValues.ollamaKeepAlive) {
            changes["ollama.keepAlive"] = updated.ollamaKeepAlive.coerceIn(-1, 86400).toString()
        }

        // 7. 日志与系统
        if (updated.loggingAccessLog != currentValues.loggingAccessLog) {
            changes["logging.enableAccessLog"] = updated.loggingAccessLog.toString()
        }
        if (updated.loggingMinLevel != currentValues.loggingMinLevel) {
            changes["logging.minLogLevel"] = updated.loggingMinLevel.coerceIn(0, 3).toString()
        }
        if (updated.skipContentCheck != currentValues.skipContentCheck) {
            changes["skipContentCheck"] = updated.skipContentCheck.toString()
        }
        if (updated.enableDownloadableTokenizers != currentValues.enableDownloadableTokenizers) {
            changes["enableDownloadableTokenizers"] = updated.enableDownloadableTokenizers.toString()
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
        validateYamlSyntax(rawYaml)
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

    internal fun validateYamlSyntax(rawYaml: String) {
        require(!rawYaml.contains('\u0000')) { "原始 YAML 包含非法空字符，未保存。" }
        require(rawYaml.isNotBlank()) { "YAML 内容不能为空。" }

        val lines = rawYaml.replace("\r\n", "\n").split("\n")
        var inBlockScalar = false
        var blockScalarIndent = 0
        val flowStack = ArrayDeque<Char>()
        val indentStack = ArrayDeque<Int>()
        var hasAnyEntry = false

        for (i in lines.indices) {
            val lineNo = i + 1
            val raw = lines[i]
            val trimmed = raw.trim()
            if (trimmed.isEmpty() || trimmed.startsWith("#")) continue

            var indent = 0
            for (ch in raw) {
                when (ch) {
                    ' ' -> indent++
                    '\t' -> throw IllegalArgumentException("第 $lineNo 行使用了 Tab 缩进，YAML 仅支持空格缩进。")
                    else -> break
                }
            }

            if (inBlockScalar) {
                if (indent > blockScalarIndent) continue
                inBlockScalar = false
            }
            if (trimmed == "---" || trimmed == "...") continue

            var inSingle = false
            var inDouble = false
            var c = indent
            while (c < raw.length) {
                val ch = raw[c]
                if (inSingle) {
                    if (ch == '\'') {
                        if (c + 1 < raw.length && raw[c + 1] == '\'') {
                            c += 2
                            continue
                        }
                        inSingle = false
                    }
                    c++
                    continue
                }
                if (inDouble) {
                    if (ch == '\\' && c + 1 < raw.length) {
                        c += 2
                        continue
                    } else if (ch == '"') {
                        inDouble = false
                    }
                    c++
                    continue
                }
                if (ch == '#' && (c == indent || raw[c - 1].isWhitespace())) break
                when (ch) {
                    '\'' -> inSingle = true
                    '"' -> inDouble = true
                    '[', '{' -> flowStack.addLast(ch)
                    ']', '}' -> {
                        val expected = if (ch == ']') '[' else '{'
                        if (flowStack.isEmpty() || flowStack.last() != expected) {
                            throw IllegalArgumentException("第 $lineNo 行存在多余或不匹配的闭合括号 '$ch'。")
                        }
                        flowStack.removeLast()
                    }
                }
                c++
            }
            if (inSingle) throw IllegalArgumentException("第 $lineNo 行存在未闭合的单引号。")
            if (inDouble) throw IllegalArgumentException("第 $lineNo 行存在未闭合的双引号。")

            if (flowStack.isNotEmpty()) {
                hasAnyEntry = true
                continue
            }

            if (trimmed.startsWith("-")) {
                if (trimmed.length > 1 && !trimmed[1].isWhitespace()) {
                    throw IllegalArgumentException("第 $lineNo 行列表项 '-' 后必须有空格。")
                }
                hasAnyEntry = true
                continue
            }

            // Must be a valid key: value line
            var colonIdx = -1
            inSingle = false
            inDouble = false
            for (k in indent until raw.length) {
                val ch = raw[k]
                if (ch == '\'' && !inDouble) inSingle = !inSingle
                else if (ch == '"' && !inSingle && (k == indent || raw[k - 1] != '\\')) inDouble = !inDouble
                else if (ch == ':' && !inSingle && !inDouble) {
                    if (k + 1 == raw.length || raw[k + 1].isWhitespace()) {
                        colonIdx = k
                        break
                    }
                }
            }
            if (colonIdx <= indent) {
                throw IllegalArgumentException("第 $lineNo 行语法无效：缺少冒号分隔符或键名为空。")
            }
            val keyPart = raw.substring(indent, colonIdx).trim()
            if (keyPart.isEmpty()) {
                throw IllegalArgumentException("第 $lineNo 行键名不能为空。")
            }

            while (indentStack.isNotEmpty() && indent < indentStack.last()) {
                indentStack.removeLast()
            }
            if (indentStack.isEmpty() || indent > indentStack.last()) {
                indentStack.addLast(indent)
            }

            val valuePart = splitValueAndComment(raw.substring(colonIdx + 1)).first.trim()
            if (valuePart.startsWith("|") || valuePart.startsWith(">")) {
                inBlockScalar = true
                blockScalarIndent = indent
            }
            hasAnyEntry = true
        }

        if (flowStack.isNotEmpty()) {
            throw IllegalArgumentException("存在未闭合的括号 '${flowStack.last()}'。")
        }
        require(hasAnyEntry) { "YAML 中未检测到有效的配置项。" }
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
        fun strOf(key: String, default: String): String =
            map[key] ?: default

        val extEnabled = if ("extensions.enabled" in map) {
            boolOf("extensions.enabled", true)
        } else {
            boolOf("enableExtensions", true)
        }
        val gitBackendRaw = strOf("git.backend", "auto")

        return TavernConfigValues(
            extensionsEnabled = extEnabled,
            extensionsAutoUpdate = boolOf("extensions.autoUpdate", true),
            extensionsModelsAutoDownload = boolOf("extensions.models.autoDownload", true),
            enableServerPlugins = boolOf("enableServerPlugins", false),
            enableServerPluginsAutoUpdate = boolOf("enableServerPluginsAutoUpdate", true),
            gitBackend = if (gitBackendRaw in setOf("system", "builtin")) gitBackendRaw else "auto",
            port = intOf("port", defaultPort).coerceIn(1, 65535),
            listen = boolOf("listen", false),
            enableKeepAlive = boolOf("enableKeepAlive", false),
            enableCorsProxy = boolOf("enableCorsProxy", false),
            requestProxyEnabled = boolOf("requestProxy.enabled", false),
            requestProxyUrl = strOf("requestProxy.url", ""),
            sslEnabled = boolOf("ssl.enabled", false),
            sslCertPath = strOf("ssl.certPath", "./certs/cert.pem"),
            sslKeyPath = strOf("ssl.keyPath", "./certs/privkey.pem"),
            whitelistMode = boolOf("whitelistMode", true),
            enableForwardedWhitelist = boolOf("enableForwardedWhitelist", true),
            basicAuthMode = boolOf("basicAuthMode", false),
            basicAuthUsername = strOf("basicAuthUser.username", "user"),
            basicAuthPassword = strOf("basicAuthUser.password", "password"),
            enableUserAccounts = boolOf("enableUserAccounts", false),
            enableDiscreetLogin = boolOf("enableDiscreetLogin", false),
            sessionTimeout = intOf("sessionTimeout", -1).coerceIn(-1, 31536000),
            allowKeysExposure = boolOf("allowKeysExposure", false),
            lazyLoadCharacters = boolOf("performance.lazyLoadCharacters", false),
            useDiskCache = boolOf("performance.useDiskCache", true),
            memoryCacheCapacity = strOf("performance.memoryCacheCapacity", "100mb"),
            requestCompressionEnabled = boolOf("performance.requestCompression.enabled", false),
            thumbnailsEnabled = boolOf("thumbnails.enabled", true),
            thumbnailsQuality = intOf("thumbnails.quality", 95).coerceIn(1, 100),
            thumbnailsFormat = if (strOf("thumbnails.format", "jpg") == "png") "png" else "jpg",
            allowFullDataBackup = boolOf("backups.allowFullDataBackup", true),
            numberOfBackups = intOf("backups.common.numberOfBackups", 50).coerceAtLeast(0),
            chatBackupEnabled = boolOf("backups.chat.enabled", true),
            chatBackupCheckIntegrity = boolOf("backups.chat.checkIntegrity", true),
            chatBackupMaxTotal = intOf("backups.chat.maxTotalBackups", -1).coerceIn(-1, 10000),
            claudeSystemPromptCache = boolOf("claude.enableSystemPromptCache", false),
            claudeCachingAtDepth = intOf("claude.cachingAtDepth", -1).coerceIn(-1, 100),
            claudeExtendedTtl = boolOf("claude.extendedTTL", false),
            claudeAdaptiveThinking = boolOf("claude.enableAdaptiveThinking", false),
            geminiApiVersion = if (strOf("gemini.apiVersion", "v1beta") == "v1alpha") "v1alpha" else "v1beta",
            geminiThoughtSignatures = boolOf("gemini.thoughtSignatures", true),
            geminiSystemPromptCache = boolOf("gemini.enableSystemPromptCache", false),
            openaiRandomizeUserId = boolOf("openai.randomizeUserId", false),
            mistralEnablePrefix = boolOf("mistral.enablePrefix", false),
            ollamaKeepAlive = intOf("ollama.keepAlive", -1).coerceIn(-1, 86400),
            loggingAccessLog = boolOf("logging.enableAccessLog", true),
            loggingMinLevel = intOf("logging.minLogLevel", 0).coerceIn(0, 3),
            skipContentCheck = boolOf("skipContentCheck", false),
            enableDownloadableTokenizers = boolOf("enableDownloadableTokenizers", true),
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
