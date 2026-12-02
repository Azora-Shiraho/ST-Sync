package stsync.android.ui

/** Read-only presentation. It never grants import authority or schedules recovery. */
data class BootstrapJobPresentation(val title: String, val detail: String, val nextStep: String, val needsAttention: Boolean)

fun bootstrapJobPresentation(recordedState: String?, livePhase: String?, readFailed: Boolean = false): BootstrapJobPresentation {
    fun show(title: String, detail: String, next: String, attention: Boolean = true) =
        BootstrapJobPresentation(title, detail, next, attention)
    if (readFailed) return show("无法读取记录", "暂时无法读取迁移记录。", "请稍后刷新重试。")
    val live = livePhase?.takeUnless { it == "idle" }
    if (recordedState == "ready_for_import") {
        return show("传输已完成", "文件已校验完成，可以导入到手机酒馆。", "点击「导入到手机酒馆」完成切换。", false)
    }
    val phase = if (recordedState == "completion_pending" && live in setOf("cancelled", "failed", "interrupted", "preparing", "indexing", "receiving", "verifying")) recordedState else live ?: recordedState
    return when (phase) {
        "completion_pending" -> show("等待核验", "文件已接收，正在等待最终校验。", "点击刷新查看最新状态。")
        "completion_unknown" -> show("状态待确认", "上次传输结果未能及时回传。", "请刷新查看记录状态。")
        "permission_unknown" -> show("导入状态待确认", "暂时无法确认导入状态。", "请刷新后重试。")
        "persistence_failed" -> show("记录保存失败", "本次迁移状态未能保存。", "请检查存储空间后重试。")
        "ready_for_import" -> if (recordedState == "ready_for_import")
            show("传输已完成", "文件已校验完成，可以导入到手机酒馆。", "点击「导入到手机酒馆」完成切换。", false)
        else show("正在完成校验", "文件已传输完毕，正在整理记录。", "请稍等片刻或刷新。")
        "interrupted" -> show("传输已中断", "连接断开或任务暂停。", "重新连接电脑后可继续传输。")
        "cancelled" -> show("已取消", "上次传输已取消。", "需要时可重新发起初始化。")
        "failed" -> show("传输失败", "接收或校验文件时出错。", "请检查网络后重试。")
        "preparing", "indexing", "receiving", "verifying" -> if (live == null)
            show("传输未完成", "发现上次未结束的传输记录。", "连接电脑后可继续或重新开始。")
        else show(when (phase) { "preparing" -> "准备中"; "indexing" -> "扫描文件"; "receiving" -> "正在接收"; else -> "正在校验" },
            "正在从电脑同步酒馆文件。",
            "请保持网络畅通。", false)
        else -> show("状态未知", "无法识别这条历史记录的状态。", "请刷新后重试。")
    }
}

fun bootstrapCategoriesText(categories: Set<String>): String = if (categories.isEmpty()) "范围尚未确认" else
    categories.sorted().joinToString("、") {
        when (it) { "source" -> "酒馆程序"; "user_data" -> "用户资料"; "plugins" -> "插件与扩展"; "other" -> "其他已确认内容"; else -> "未识别类别（需核对）" }
    }

// A new request id is required even when a phase changes A -> B -> A.
data class BootstrapReadKey(val jobId: String, val phase: String, val requestId: String)
enum class BootstrapReadStatus { CHECKING, READY, FAILED }
enum class BootstrapReadIssue { MISSING, LEGACY, UNREADABLE }
data class BootstrapReadObservation(val completedKey: BootstrapReadKey? = null, val failed: Boolean = false, val issue: BootstrapReadIssue? = null) {
    fun status(current: BootstrapReadKey): BootstrapReadStatus = when {
        completedKey != current -> BootstrapReadStatus.CHECKING
        failed -> BootstrapReadStatus.FAILED
        else -> BootstrapReadStatus.READY
    }
    fun complete(request: BootstrapReadKey, current: BootstrapReadKey, failed: Boolean, issue: BootstrapReadIssue? = null): BootstrapReadObservation =
        if (request == current) BootstrapReadObservation(request, failed, issue.takeIf { failed }) else this
}

fun bootstrapObservedJobPresentation(recordedState: String?, livePhase: String?, status: BootstrapReadStatus, issue: BootstrapReadIssue? = null): BootstrapJobPresentation =
    when (status) {
        BootstrapReadStatus.CHECKING -> BootstrapJobPresentation("正在读取记录", "正在加载迁移历史…", "", false)
        BootstrapReadStatus.FAILED -> bootstrapReadFailurePresentation(issue)
        BootstrapReadStatus.READY -> bootstrapJobPresentation(recordedState, livePhase)
    }

fun bootstrapReadFailurePresentation(issue: BootstrapReadIssue?): BootstrapJobPresentation = when (issue) {
    BootstrapReadIssue.MISSING -> BootstrapJobPresentation("暂无迁移记录", "还没有从电脑初始化的记录。", "", false)
    BootstrapReadIssue.LEGACY -> BootstrapJobPresentation("旧版记录不兼容", "旧版迁移记录无法直接继续。", "请重新发起初始化。", true)
    BootstrapReadIssue.UNREADABLE -> BootstrapJobPresentation("无法读取记录", "历史记录文件可能已损坏。", "请重新发起初始化。", true)
    null -> bootstrapJobPresentation(null, null, readFailed = true)
}
