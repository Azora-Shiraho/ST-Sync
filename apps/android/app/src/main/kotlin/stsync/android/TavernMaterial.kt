package stsync.android

import java.util.Locale

enum class TavernMaterialKind(val label: String) {
    CHARACTER("角色资料"),
    CHAT("聊天"),
    GROUP("群组资料"),
    WORLDBOOK("世界书"),
    PRESET("预设与脚本"),
    SETTINGS("设置文件"),
    USER_FILE("用户文件"),
    EXTENSION("扩展资料"),
    MEDIA("外观资料"),
    OTHER("其他资料"),
}

object TavernMaterial {
    private val excludedNames = setOf(
        ".git", ".stsync", "backups", "thumbnails", "vectors", "_storage",
        "secrets", "credentials", "accounts", "tokens",
    )
    private val presets = setOf(
        "context", "instruct", "sysprompt", "reasoning", "quickreplies", "presets",
        "koboldai settings", "novelai settings", "openai settings", "textgen settings",
    )
    private val media = setOf("backgrounds", "assets", "user avatars", "themes")

    fun normalize(relativePath: String): String? {
        if (relativePath.isBlank() || relativePath.length > 4096 || relativePath.startsWith('/') ||
            relativePath.contains('\\') || relativePath.any { it.code < 32 }) return null
        val parts = relativePath.split('/')
        if (parts.any { it.isEmpty() || it == "." || it == ".." || it.length > 255 }) return null
        if (parts.first().equals("default-user", ignoreCase = true)) {
            if (parts.size == 1) return null
            return parts.drop(1).joinToString("/")
        }
        return relativePath
    }

    fun kind(relativePath: String): TavernMaterialKind {
        val path = normalize(relativePath) ?: return TavernMaterialKind.OTHER
        val parts = path.split('/')
        val first = parts.first().lowercase(Locale.ROOT)
        return when {
            parts.size == 1 && first.endsWith(".png") -> TavernMaterialKind.CHARACTER
            first == "characters" -> TavernMaterialKind.CHARACTER
            first == "chats" -> TavernMaterialKind.CHAT
            first == "groups" || first == "group chats" -> TavernMaterialKind.GROUP
            first == "worlds" -> TavernMaterialKind.WORLDBOOK
            first in presets -> TavernMaterialKind.PRESET
            first == "settings.json" -> TavernMaterialKind.SETTINGS
            first == "user" && parts.getOrNull(1)?.equals("files", ignoreCase = true) == true -> TavernMaterialKind.USER_FILE
            first == "extensions" -> TavernMaterialKind.EXTENSION
            first in media -> TavernMaterialKind.MEDIA
            else -> TavernMaterialKind.OTHER
        }
    }

    fun isShareable(relativePath: String): Boolean {
        val path = normalize(relativePath) ?: return false
        val parts = path.split('/')
        if (parts.any { it.startsWith('.') || it.lowercase(Locale.ROOT) in excludedNames }) return false
        val first = parts.first().lowercase(Locale.ROOT)
        if (first == "user" && (parts.size == 1 || parts.getOrNull(1)?.equals("files", true) == true)) return true
        return when (kind(path)) {
            TavernMaterialKind.CHARACTER,
            TavernMaterialKind.CHAT,
            TavernMaterialKind.WORLDBOOK,
            TavernMaterialKind.PRESET,
            TavernMaterialKind.USER_FILE,
            TavernMaterialKind.MEDIA -> true
            TavernMaterialKind.GROUP,
            TavernMaterialKind.SETTINGS,
            TavernMaterialKind.EXTENSION,
            TavernMaterialKind.OTHER -> false
        }
    }

    fun deploymentBlockReason(relativePath: String): String? = when (kind(relativePath)) {
        TavernMaterialKind.SETTINGS -> "设置需要字段级合并，暂存已保留。"
        TavernMaterialKind.GROUP -> "群组与群聊需要联合校验，暂存已保留。"
        TavernMaterialKind.EXTENSION -> "扩展资料需要核对版本与引用，暂存已保留。"
        TavernMaterialKind.OTHER -> "此资料类型尚未适配，暂存已保留。"
        else -> null
    }

    fun canFork(relativePath: String): Boolean = when (kind(relativePath)) {
        TavernMaterialKind.CHARACTER, TavernMaterialKind.CHAT, TavernMaterialKind.MEDIA,
        TavernMaterialKind.USER_FILE -> true
        else -> false
    }

    fun forkPath(relativePath: String, index: Int = 2): String {
        require(index >= 2)
        val normalized = requireNotNull(normalize(relativePath))
        val slash = normalized.lastIndexOf('/')
        val directory = if (slash < 0) "" else normalized.substring(0, slash + 1)
        val filename = normalized.substring(slash + 1)
        val dot = filename.lastIndexOf('.').takeIf { it > 0 } ?: filename.length
        val base = filename.substring(0, dot)
        val extension = filename.substring(dot)
        return "$directory$base ($index)$extension"
    }
}
