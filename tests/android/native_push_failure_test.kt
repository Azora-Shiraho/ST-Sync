package stsync.android

// Standalone JVM regression entry point; no Android/JUnit dependency required.
fun main() {
    val quota = nativeRemoteFailureMessage("quota_exceeded", true, "条目数量超过上限")
    check("电脑共享范围超过限制" in quota)
    check(listOf("4096", "64 层", "8 GiB", "64 GiB").all { it in quota })
    check(quota.endsWith("电脑详情：条目数量超过上限"))
    check("清理" !in quota && "空间不足" !in quota)

    val transferQuota = nativeRemoteFailureMessage("quota_exceeded", false, "")
    check("电脑端报告配额超限" in transferQuota)
    check("共享范围" !in transferQuota && "4096" !in transferQuota)
    check("电脑详情" !in transferQuota)

    val manifestStorage = nativeRemoteFailureMessage("storage_unavailable", true, "无法读取目录: data")
    check("电脑共享目录暂时不可读" in manifestStorage)
    check(manifestStorage.endsWith("电脑详情：无法读取目录: data"))
    val transferStorage = nativeRemoteFailureMessage("storage_unavailable", false, "")
    check("电脑端存储暂时不可用" in transferStorage && "暂存" !in transferStorage)

    val sanitized = nativeRemoteFailureMessage("quota_exceeded", true, "\n坏\u0000路径\u202e\u2066\t")
    check(sanitized.none { it.isISOControl() || it in '\u202a'..'\u202e' || it in '\u2066'..'\u2069' })
    val longDetail = nativeRemoteFailureMessage("quota_exceeded", true, "x".repeat(5000))
    check(longDetail.substringAfter("电脑详情：").length == 240)
    check("电脑详情" !in nativeRemoteFailureMessage("quota_exceeded", true, " \n\t\u0000 "))

    check(nativeRemoteFailureMessage("service_busy", true, "remote") == "电脑端正忙，请稍后重试")
    check(nativeRemoteFailureMessage("content_mismatch", false, "remote") == "校验失败：接收内容与摘要不一致，可重试")
    check(nativeRemoteFailureMessage("unsupported_capability", false, "") ==
        nativeRemoteFailureMessage("not_implemented", false, ""))
    check("已校验的内容和原有暂存仍保留" in nativeRemoteFailureMessage("unknown", false, "remote"))
    check(!nativeResumeCandidate("none", false))
    check(nativeResumeCandidate("none", true))
    for (state in listOf("failed", "interrupted", "pending")) {
        check(nativeResumeCandidate(state, false))
    }
    check(!nativeResumeCandidate("verified", false))
    check(!nativeResumeCandidate("verified", true))
    check(!nativeResumeCandidate("unknown", true))
    println("NativePush remote failure message and selection regressions passed")
}
