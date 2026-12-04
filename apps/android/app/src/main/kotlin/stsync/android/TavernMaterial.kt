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
        ".git", ".stsync", "backups", "thumbnails", "vectors", "_storage", "node_modules",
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
            first == "chats" || first == "group chats" -> TavernMaterialKind.CHAT
            first == "groups" -> TavernMaterialKind.GROUP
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
        return parts.none { it.startsWith('.') || it.lowercase(Locale.ROOT) in excludedNames }
    }

    fun deploymentBlockReason(relativePath: String): String? = null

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
