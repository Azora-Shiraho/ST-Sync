package stsync.android.ui

fun main() {
    var checks = 0
    fun checkThat(ok: Boolean, label: String) { check(ok) { label }; checks++ }
    val cases = mapOf(
        "completion_pending" to "完成候选等待核验",
        "completion_unknown" to "完成结果尚不确定",
        "permission_unknown" to "导入许可尚不确定",
        "persistence_failed" to "作业状态保存异常",
        "interrupted" to "等待恢复核对",
        "cancelled" to "接收已取消",
        "failed" to "初始化未完成",
    )
    for ((state, title) in cases) {
        val persisted = bootstrapJobPresentation(state, null)
        checkThat(persisted.title == title, "persisted $state")
        checkThat(persisted.needsAttention, "attention $state")
        val live = bootstrapJobPresentation(state, state)
        checkThat(live.title == title, "live uncertain/failure is shown: $state")
        checkThat(live.nextStep.isNotBlank(), "next step $state")
    }
    for (unknown in listOf("completion_unknown", "permission_unknown", "completion_pending", "persistence_failed")) {
        checkThat(bootstrapJobPresentation("ready_for_import", unknown).title == "导入许可已核验", "fresh independent permit check resolves $unknown")
        checkThat(bootstrapJobPresentation(null, unknown).title != "导入许可已核验", "stale summary cannot resolve $unknown")
    }
    for (late in listOf("cancelled", "failed", "interrupted", "preparing", "indexing", "receiving", "verifying")) {
        checkThat(bootstrapJobPresentation("ready_for_import", late).title == "导入许可已核验", "late $late cannot downgrade T2")
        checkThat(bootstrapJobPresentation("completion_pending", late).title == "完成候选等待核验", "late $late cannot downgrade T1")
    }
    val ready = bootstrapJobPresentation("ready_for_import", "ready_for_import")
    checkThat(ready.title == "导入许可已核验", "Store-confirmed permit is shown")
    checkThat(ready.detail.contains("尚未安装或启用"), "permit does not claim activation")
    checkThat(ready.nextStep.contains("尚未开放"), "permit cannot enable UI import")
    checkThat(ready.nextStep.contains("Store 重新验证"), "import must recheck Store")
    for (record in listOf(null, "completion_pending", "failed", "unexpected")) {
        val result = bootstrapJobPresentation(record, "ready_for_import")
        checkThat(result.title == "等待独立核验导入许可", "live alone cannot grant authority: $record")
    }
    for (phase in listOf("preparing", "indexing", "receiving", "verifying")) {
        checkThat(bootstrapJobPresentation(phase, null).title == "等待恢复核对", "persisted $phase is not live work")
        checkThat(bootstrapJobPresentation(phase, "idle").title == "等待恢复核对", "idle cannot claim work: $phase")
        val current = bootstrapJobPresentation(phase, phase)
        checkThat(!current.needsAttention, "live progress $phase")
        checkThat(current.detail.contains("独立确认导入许可"), "progress not import permission $phase")
    }
    for (state in listOf(null, "ready_for_import", "completion_pending", "cancelled", "failed")) {
        val result = bootstrapJobPresentation(state, state, readFailed = true)
        checkThat(result.title == "作业记录暂不可读取", "read failure overrides stale state $state")
        checkThat(result.nextStep.contains("不导入、不重新接收"), "read failure remains closed $state")
    }
    for (unknown in listOf(null, "idle", "future_phase", "", "READY_FOR_IMPORT")) {
        checkThat(bootstrapJobPresentation(unknown, null).title == "作业状态需要核对", "unknown state is closed: $unknown")
    }
    checkThat(bootstrapCategoriesText(emptySet()) == "范围尚未确认", "empty categories stay unknown")
    for ((category, title) in mapOf("source" to "酒馆程序", "user_data" to "用户资料", "plugins" to "插件与扩展", "other" to "其他已确认内容")) {
        checkThat(bootstrapCategoriesText(setOf(category)) == title, "category $category")
    }
    checkThat(bootstrapCategoriesText(setOf("future")) == "未识别类别（需核对）", "unknown category cannot disappear")
    // Execute the same read-state and presentation helpers used by Compose.
    // No LaunchedEffect scheduling is assumed: invalidation must be immediate.
    for (committed in listOf("completion_pending", "ready_for_import")) {
        for (latePhase in listOf("cancelled", "failed", "interrupted", "ready_for_import")) {
            val first = BootstrapReadKey("job", "verifying", "request-1")
            var read = BootstrapReadObservation().complete(first, first, failed = false)
            checkThat(read.status(first) == BootstrapReadStatus.READY, "initial observed state $committed")
            val changed = BootstrapReadKey("job", latePhase, "request-2")
            checkThat(read.status(changed) == BootstrapReadStatus.CHECKING, "phase invalidates before effect $latePhase")
            checkThat(bootstrapObservedJobPresentation(committed, latePhase, read.status(changed)).title == "正在核对作业", "no transient downgrade while loading $committed/$latePhase")
            val refreshed = BootstrapReadKey("job", latePhase, "request-3")
            read = read.complete(changed, refreshed, failed = false)
            checkThat(read.status(refreshed) == BootstrapReadStatus.CHECKING, "old successful callback ignored")
            read = read.complete(changed, refreshed, failed = true)
            checkThat(read.status(refreshed) == BootstrapReadStatus.CHECKING, "old failed callback ignored")
            read = read.complete(refreshed, refreshed, failed = false)
            val finalTitle = bootstrapObservedJobPresentation(committed, latePhase, read.status(refreshed)).title
            checkThat(finalTitle == if (committed == "completion_pending" && latePhase == "ready_for_import") "等待独立核验导入许可" else if (committed == "completion_pending") "完成候选等待核验" else "导入许可已核验", "trusted read restores protected state")
            val retry = BootstrapReadKey("job", latePhase, "request-4")
            read = read.complete(retry, retry, failed = true)
            checkThat(bootstrapObservedJobPresentation(committed, latePhase, read.status(retry)).title == "作业记录暂不可读取", "failed read cannot restore old authority")
            val next = BootstrapReadKey("job", latePhase, "request-5")
            checkThat(bootstrapObservedJobPresentation(committed, latePhase, read.status(next)).title == "正在核对作业", "refresh after failure waits again")
        }
    }
    val phaseA = BootstrapReadKey("job", "receiving", "A1")
    val phaseB = BootstrapReadKey("job", "verifying", "B")
    val phaseA2 = BootstrapReadKey("job", "receiving", "A2")
    var aba = BootstrapReadObservation().complete(phaseB, phaseB, false)
    aba = aba.complete(phaseA, phaseA2, false)
    checkThat(aba.status(phaseA2) == BootstrapReadStatus.CHECKING, "phase ABA cannot accept old generation")
    val otherJob = BootstrapReadKey("different-job", "receiving", "A2")
    checkThat(aba.complete(phaseA2, otherJob, false).status(otherJob) == BootstrapReadStatus.CHECKING, "another job cannot accept callback")
    for (phase in listOf("cancelled", "failed", "ready_for_import", "permission_unknown")) {
        checkThat(bootstrapObservedJobPresentation(null, phase, BootstrapReadStatus.CHECKING).title == "正在核对作业", "initial read does not trust terminal $phase")
    }
    for ((issue, title) in mapOf(BootstrapReadIssue.MISSING to "尚无可读取的作业数据库", BootstrapReadIssue.LEGACY to "旧版作业记录需要单独核对", BootstrapReadIssue.UNREADABLE to "作业记录无法安全核对")) {
        val key = BootstrapReadKey("job", "cancelled", issue.name)
        val failure = BootstrapReadObservation().complete(key, key, failed = true, issue = issue)
        checkThat(failure.status(key) == BootstrapReadStatus.FAILED, "typed database issue fails closed $issue")
        checkThat(bootstrapObservedJobPresentation("ready_for_import", "cancelled", failure.status(key), failure.issue).title == title, "typed failure overrides stale T2 $issue")
        val refreshed = key.copy(requestId = "retry-${issue.name}")
        checkThat(bootstrapObservedJobPresentation("completion_pending", "failed", failure.status(refreshed), failure.issue).title == "正在核对作业", "retry does not assert terminal $issue")
        val success = failure.complete(refreshed, refreshed, failed = false)
        checkThat(success.issue == null && success.status(refreshed) == BootstrapReadStatus.READY, "successful current read clears old issue $issue")
    }
    println("PASS: $checks bootstrap presentation checks; no Android or transfer mutations")
}
