package stsync.android

import java.io.File

/** Idempotent filesystem rollback; never remove a source or user data directory. */
internal fun rollbackSourceSwitch(root: File, staged: File, old: File, hadOld: Boolean) {
    val active = File(root, "tavern")
    require(staged.canonicalPath.startsWith(root.canonicalPath + File.separator)) { "恢复暂存位置无效" }
    require(staged.canonicalFile != active.canonicalFile) { "恢复暂存位置与运行位置冲突" }
    if (!staged.exists() && active.exists()) {
        require(active.renameTo(staged)) { "无法保留未完成的新版本，请勿删除恢复点" }
    }
    if (old.exists()) {
        require(!active.exists() && old.renameTo(active)) { "无法恢复原版本，请勿删除恢复点" }
    }
    require(!hadOld || active.isDirectory) { "原版本恢复点缺失" }
}

/** A commit-shaped URL alone is not an authenticity check, including mirrors. */
internal fun requireVerifiedSourceCommit(commit: String, pinnedCommit: String) {
    require(commit.matches(Regex("[0-9a-fA-F]{40}"))) { "源码版本标识无效" }
    require(commit.equals(pinnedCommit, true)) {
        "此 APK 尚未内置目标版本的可信摘要，已阻止下载。请使用已核验该版本的新 APK，或导入您信任的本地源码。"
    }
}

internal fun hasPendingSourceSwitch(root: File): Boolean =
    File(root, "recovery").listFiles()?.any { File(it, "pending.json").isFile || File(it, "pending.json.bak").isFile } == true

internal fun requireNoPendingSourceSwitch(root: File) {
    require(!hasPendingSourceSwitch(root)) { "上次版本切换尚未完成，请先在安装任务中继续或恢复，再启动酒馆" }
}
