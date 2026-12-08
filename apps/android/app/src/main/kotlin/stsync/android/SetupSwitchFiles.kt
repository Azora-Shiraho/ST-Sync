package stsync.android

import java.io.File
import java.nio.file.Files
import java.time.Instant

internal data class SetupTaskHistoryStamp(val id: String, val updatedAt: String)

/** Read the last committed AtomicFile layout without erasing crash evidence. */
internal fun readCommittedSetupTaskHistory(file: File): ByteArray? {
    val backup = File(file.path + ".bak")
    val pending = File(file.path + ".new")
    val candidates = listOf(file, backup, pending)
    candidates.forEach { require(!Files.isSymbolicLink(it.toPath())) { "安装任务记录身份不明确，原记录已保留" } }
    if (candidates.all { Files.notExists(it.toPath()) }) return null
    candidates.filterNot { Files.notExists(it.toPath()) }.forEach {
        require(it.isFile && !Files.isSymbolicLink(it.toPath())) { "安装任务记录不可读取，原记录已保留" }
    }
    val committed = if (backup.isFile) backup else file
    require(committed.isFile) { "安装任务记录尚未提交，无法确认事务状态；原记录已保留" }
    return committed.readBytes()
}

internal fun setupTaskHistoryTime(value: String): Instant = if (value.isBlank()) Instant.MIN else Instant.parse(value)

/** The history bound is soft: pending and newly changed records cannot be evicted. */
internal fun retainedSetupTaskIds(
    rows: List<SetupTaskHistoryStamp>,
    pendingIds: Set<String>,
    changedIds: Set<String> = emptySet(),
    limit: Int = 128,
): Set<String> {
    require(limit > 0)
    val ids = rows.map { it.id }
    require(ids.all { it.isNotBlank() } && ids.toSet().size == ids.size) { "安装任务标识缺失或重复，原记录已保留" }
    val protected = pendingIds + changedIds
    require(ids.containsAll(protected)) { "未完成切换缺少关联任务，无法确认事务状态；原记录与文件已保留" }
    val recent = rows.map { it to setupTaskHistoryTime(it.updatedAt) }.sortedByDescending { it.second }.map { it.first }
    return protected + recent.asSequence().map { it.id }.filterNot { it in protected }
        .take((limit - protected.size).coerceAtLeast(0)).toSet()
}

internal fun pendingSetupTaskIds(root: File): Set<String> {
    val recovery = File(root, "recovery")
    require(!Files.isSymbolicLink(recovery.toPath())) { "版本恢复目录身份不明确，原记录已保留" }
    if (Files.notExists(recovery.toPath())) return emptySet()
    require(recovery.isDirectory && !Files.isSymbolicLink(recovery.toPath())) { "无法核对版本恢复目录，原记录已保留" }
    val directories = requireNotNull(recovery.listFiles()) { "无法枚举版本恢复目录，原记录已保留" }
    return directories.mapNotNull { directory ->
        require(!Files.isSymbolicLink(directory.toPath())) { "版本恢复目录身份不明确，原记录已保留" }
        if (!directory.isDirectory) return@mapNotNull null
        val pending = listOf("pending.json", "pending.json.bak", "pending.json.new").map { name ->
            val file = File(directory, name)
            require(!Files.isSymbolicLink(file.toPath())) { "切换日志身份不明确，原记录已保留" }
            if (Files.notExists(file.toPath())) false else {
                require(file.isFile && !Files.isSymbolicLink(file.toPath())) { "切换日志不可读取，原记录已保留" }
                true
            }
        }.any { it }
        directory.name.takeIf { pending }
    }.toSet()
}

internal enum class SetupSwitchRecoveryDecision { KEEP_COMPLETED, ROLLBACK }

internal fun setupSwitchRecoveryDecision(state: String?): SetupSwitchRecoveryDecision = when (state) {
    "succeeded" -> SetupSwitchRecoveryDecision.KEEP_COMPLETED
    "queued", "running", "downloading", "importing", "dependencies", "switching", "interrupted",
    "failed", "cancelled", "needs_confirmation" -> SetupSwitchRecoveryDecision.ROLLBACK
    else -> error("切换关联任务缺失或状态不明，不能推断为未完成；原记录与文件已保留")
}

internal fun requireCommittedSetupSwitchJournal(directory: File) {
    require(File(directory, "pending.json").isFile || File(directory, "pending.json.bak").isFile) {
        "切换日志尚未提交，无法确认恢复现场；原记录与文件已保留"
    }
}

internal fun clearSetupSwitchJournal(directory: File, deleteFile: (File) -> Boolean = { it.delete() }) {
    // Preserve a committed journal until all uncommitted/backup remnants are gone.
    for (name in listOf("pending.json.new", "pending.json.bak", "pending.json")) {
        val file = File(directory, name)
        require(Files.notExists(file.toPath()) || deleteFile(file)) { "无法清理已处理的切换日志，原文件已保留" }
    }
}

/** Idempotent filesystem rollback; never remove a source or user data directory. */
internal fun rollbackSourceSwitch(root: File, staged: File, old: File, hadOld: Boolean) {
    val active = File(root, "tavern")
    require(staged.canonicalPath.startsWith(root.canonicalPath + File.separator)) { "恢复暂存位置无效" }
    require(staged.canonicalFile != active.canonicalFile) { "恢复暂存位置与运行位置冲突" }
    // When hadOld is true and old no longer exists while active is already present,
    // the original instance has already been restored (or was never moved); never
    // move the restored original instance into staged on retry.
    if ((!hadOld || old.exists()) && !staged.exists() && active.exists()) {
        staged.parentFile?.mkdirs()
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
    pendingSetupTaskIds(root).isNotEmpty()

internal fun requireNoPendingSourceSwitch(root: File) {
    require(!hasPendingSourceSwitch(root)) { "上次版本切换尚未完成，请先在安装任务中继续或恢复，再启动酒馆" }
}

internal fun setupKeepsRecoveryPoint(value: org.json.JSONObject): Boolean =
    value.optBoolean("keepRecoveryPoint", true)

internal fun cleanupCommittedSetupSwitch(root: File, directory: File) {
    require(directory.canonicalFile.parentFile == File(root, "recovery").canonicalFile)
    val old = File(directory, "tavern")
    require(!Files.isSymbolicLink(old.toPath()))
    require(!old.exists() || old.deleteRecursively()) { "旧版本清理待重试" }
    val metadata = File(directory, "runtime.json")
    require(!metadata.exists() || metadata.delete()) { "旧版本记录清理待重试" }
}

internal fun requireBootstrapReplacementConfirmed(existing: Boolean, confirmed: Boolean) {
    require(!existing || confirmed) { "当前已有实例，请确认后切换" }
}

/** Unknown URI references fail closed; only dedicated private data locations qualify. */
internal fun setupDataCleanupEligible(root: File, dataRoot: String, references: List<String>): Boolean = runCatching {
    if (dataRoot.isBlank()) return@runCatching false
    val base = root.canonicalFile.toPath()
    val candidate = File(dataRoot).absoluteFile.toPath().normalize()
    if (candidate != File(dataRoot).canonicalFile.toPath()) return@runCatching false
    val data = base.resolve("data")
    val imports = base.resolve("data-imports")
    val bootstrap = base.resolve("bootstrap-imports")
    val bootstrapData = candidate.startsWith(bootstrap) &&
        candidate.nameCount == bootstrap.nameCount + 2 && candidate.fileName.toString() == "data"
    if (candidate != data && !(candidate.startsWith(imports) && candidate != imports) && !bootstrapData) return@runCatching false
    var component: java.nio.file.Path? = candidate
    while (component != null) {
        if (Files.isSymbolicLink(component)) return@runCatching false
        component = component.parent
    }
    references.filter { it.isNotBlank() }.none { reference ->
        if (!File(reference).isAbsolute || reference.contains("://")) true
        else File(reference).canonicalFile.toPath().let { candidate.startsWith(it) || it.startsWith(candidate) }
    }
}.getOrDefault(false)

internal fun cleanupCommittedSetupData(root: File, info: org.json.JSONObject, references: List<String>) {
    if (setupKeepsRecoveryPoint(info) || !info.optBoolean("managed") || info.optString("accessUri").isNotBlank()) return
    val path = info.optString("dataRoot")
    if (!setupDataCleanupEligible(root, path, references)) return
    val directory = File(path)
    // walkFileTree does not follow symbolic links, including links inside user data.
    if (Files.notExists(directory.toPath())) return
    Files.walkFileTree(directory.toPath(), object : java.nio.file.SimpleFileVisitor<java.nio.file.Path>() {
        override fun visitFile(file: java.nio.file.Path, attrs: java.nio.file.attribute.BasicFileAttributes): java.nio.file.FileVisitResult {
            Files.delete(file)
            return java.nio.file.FileVisitResult.CONTINUE
        }
        override fun postVisitDirectory(dir: java.nio.file.Path, error: java.io.IOException?): java.nio.file.FileVisitResult {
            if (error != null) throw error
            Files.delete(dir)
            return java.nio.file.FileVisitResult.CONTINUE
        }
    })
}
