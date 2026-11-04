package stsync.android.ui

/** Read-only presentation. It never grants import authority or schedules recovery. */
data class BootstrapJobPresentation(val title: String, val detail: String, val nextStep: String, val needsAttention: Boolean)

fun bootstrapJobPresentation(recordedState: String?, livePhase: String?, readFailed: Boolean = false): BootstrapJobPresentation {
    fun show(title: String, detail: String, next: String, attention: Boolean = true) =
        BootstrapJobPresentation(title, detail, next, attention)
    if (readFailed) return show("作业记录暂不可读取", "当前无法核对持久记录与导入许可。不能据此认定成功、失败或已取消。", "重新读取作业；核对前不导入、不重新接收。")
    val live = livePhase?.takeUnless { it == "idle" }
    // A fresh Store summary independently rechecks T2. It can resolve a prior
    // unknown completion/permit report without performing another write.
    if (recordedState == "ready_for_import") {
        return show("导入许可已核验", "持久记录已通过 Store 的独立许可检查；内容尚未安装或启用。", "正式导入编排尚未开放；之后导入仍须由 Store 重新验证许可。", false)
    }
    // T1 is immutable too: a late transient cancellation/failure cannot turn
    // a persisted completion candidate into a safely resumable receive job.
    val phase = if (recordedState == "completion_pending" && live in setOf("cancelled", "failed", "interrupted", "preparing", "indexing", "receiving", "verifying")) recordedState else live ?: recordedState
    return when (phase) {
        "completion_pending" -> show("完成候选等待核验", "已记录完成候选，但尚未取得可独立验证的导入许可；这不等于初始化成功。", "重新读取作业。候选复核流程尚未接入，不能直接恢复接收或导入。")
        "completion_unknown" -> show("完成结果尚不确定", "完成记录可能已经提交，当前不能判定成功、失败或取消。已停止继续接收。", "重新读取作业，不重复创建任务；需要核对原作业的完成结果。")
        "permission_unknown" -> show("导入许可尚不确定", "文件完成记录与导入许可是两步。当前无法确认第二步结果，不能开始导入。", "重新读取作业；许可复核入口尚未接入，不以重试接收代替核验。")
        "persistence_failed" -> show("作业状态保存异常", "状态写入结果未得到可靠确认，不能把页面提示当作最终结果。", "重新读取持久作业记录；核对前保留现有内容，不开始导入。")
        "ready_for_import" -> if (recordedState == "ready_for_import")
            show("导入许可已核验", "持久记录已通过 Store 的独立许可检查；内容尚未安装或启用。", "正式导入编排尚未开放；之后导入仍须由 Store 重新验证许可。", false)
        else show("等待独立核验导入许可", "接收器报告完成，但页面尚未从持久记录确认导入许可。", "重新读取作业；实时完成提示不能授予导入权限。")
        "interrupted" -> show("等待恢复核对", "连接中断或任务暂停。已校验内容保留，不能假设剩余内容已接收。", "重新连接原电脑后核对原作业；正式恢复执行入口尚未开放。")
        "cancelled" -> show("接收已取消", "记录显示接收已取消，已校验内容保留；未因此完成导入。", "如需继续，先核对原作业和来源；当前页面不会自动重试。")
        "failed" -> show("初始化未完成", "接收或校验发生错误。现有酒馆未由此页面替换。", "保留现有作业并重新读取状态；确定原因后再决定恢复。")
        "preparing", "indexing", "receiving", "verifying" -> if (live == null)
            show("等待恢复核对", "发现未结束的持久作业，但没有对应的实时执行状态。", "先核对原作业，不自动恢复、取消或重新创建。")
        else show(when (phase) { "preparing" -> "正在准备来源快照"; "indexing" -> "正在核对初始化范围"; "receiving" -> "正在接收并校验"; else -> "正在核验完整作业" },
            "系统按已确认的实例范围处理文件及关联内容，不需要逐文件选择。完成校验后仍需独立确认导入许可。",
            "可离开此页面查看其他内容；状态显示不会改变接收或授权。", false)
        else -> show("作业状态需要核对", "当前状态未被识别，不能据此授予导入权限或推断任务已结束。", "重新读取作业，并保留现有内容等待核对。")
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
        BootstrapReadStatus.CHECKING -> BootstrapJobPresentation("正在核对作业", "持久记录尚未读回。当前不判断成功、失败、取消或导入许可。", "请等待本次核对；不重新接收、不导入，也不根据迟到状态改变原作业。", false)
        BootstrapReadStatus.FAILED -> bootstrapReadFailurePresentation(issue)
        BootstrapReadStatus.READY -> bootstrapJobPresentation(recordedState, livePhase)
    }

fun bootstrapReadFailurePresentation(issue: BootstrapReadIssue?): BootstrapJobPresentation = when (issue) {
    BootstrapReadIssue.MISSING -> BootstrapJobPresentation("尚无可读取的作业数据库", "未找到数据库；没有新建空库，也不把缺失当作已有作业已经完成或取消。", "若此前有初始化作业，请保留现有文件并先核对数据库位置；当前不能导入。", true)
    BootstrapReadIssue.LEGACY -> BootstrapJobPresentation("旧版作业记录需要单独核对", "当前只读入口不会迁移旧库。旧版本的完成标记不能作为新的导入许可。", "保留原数据库，等待经过验证的迁移与核对流程；当前不恢复接收或导入。", true)
    BootstrapReadIssue.UNREADABLE -> BootstrapJobPresentation("作业记录无法安全核对", "数据库可能损坏、格式不受支持或许可检查未通过。没有删除或重建数据库，也不以空列表代替错误。", "保留原数据库和暂存内容；修复与核对前不导入、不重新接收。", true)
    null -> bootstrapJobPresentation(null, null, readFailed = true)
}
