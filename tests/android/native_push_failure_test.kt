package stsync.android

// Standalone JVM regression entry point; no Android/JUnit dependency required.
fun main() {
    val quota = nativeRemoteFailureMessage("quota_exceeded", true, "条目数量超过上限")
    check(quota == "ST-E4006 同步范围超出限制")
    check("清理" !in quota && "空间不足" !in quota)

    val transferQuota = nativeRemoteFailureMessage("quota_exceeded", false, "")
    check(transferQuota == quota)

    val manifestStorage = nativeRemoteFailureMessage("storage_unavailable", true, "无法读取目录: data")
    check(manifestStorage == "ST-E4007 存储暂不可用")
    val transferStorage = nativeRemoteFailureMessage("storage_unavailable", false, "")
    check(transferStorage == manifestStorage)

    val sanitized = nativeRemoteFailureMessage("quota_exceeded", true, "\n坏\u0000路径\u202e\u2066\t")
    check(sanitized.none { it.isISOControl() || it in '\u202a'..'\u202e' || it in '\u2066'..'\u2069' })
    val longDetail = nativeRemoteFailureMessage("quota_exceeded", true, "x".repeat(5000))
    check(longDetail == quota)
    check("电脑详情" !in nativeRemoteFailureMessage("quota_exceeded", true, " \n\t\u0000 "))

    check(nativeRemoteFailureMessage("service_busy", true, "remote") == "ST-E2005 当前任务尚未结束")
    check(nativeRemoteFailureMessage("content_mismatch", false, "remote") == "ST-E4002 文件校验失败")
    check(nativeRemoteFailureMessage("transfer_interrupted", false, "remote") == "ST-E1001 连接已断开")
    check(nativeRemoteFailureMessage("unsupported_capability", false, "") ==
        nativeRemoteFailureMessage("not_implemented", false, ""))
    check(nativeRemoteFailureMessage("unknown", false, "remote") == "ST-E9000 操作未完成")

    // A public peer code survives local phase/category prefixes. Broad
    // authorization categories must not hide the precise capture failure.
    val publicCode = "failed: authorization_denied: ST-E3004 快照捕获失败"
    check(UserErrors.message(publicCode) == "ST-E3004 快照捕获失败")
    check(nativeRemoteFailureMessage("authorization_denied", false, publicCode) == "ST-E3004 快照捕获失败")
    check(UserErrors.diagnostic(publicCode) == "ST-E3004; rule=capture")
    check(UserErrors.message("failed: ST-E3999 fabricated") == "ST-E9000 操作未完成")

    val secret = "secret-SYNTHETIC-credential-value"
    val hostile = "$publicCode; token=$secret; path=C:/private/example; " +
        "helper-exit=0xC0000042; hresult=0x80004005; native=0x00000005; native=0xDEADBEEF"
    val diagnostic = UserErrors.diagnostic(hostile)
    check(diagnostic.startsWith("ST-E3004; rule=capture"))
    check("helper-exit=0xC0000042" in diagnostic && "hresult=0x80004005" in diagnostic)
    check("native=0x00000005" in diagnostic && "0xDEADBEEF" !in diagnostic)
    for (visible in listOf(UserErrors.message(hostile), diagnostic,
        nativeRemoteFailureMessage("authorization_denied", false, hostile))) {
        check(secret !in visible && "token=" !in visible && "C:/private" !in visible)
    }
    check(UserErrors.diagnostic("unknown: token=$secret; native=$secret") == "ST-E9000; rule=unknown")
    for (visible in listOf(quota, manifestStorage, sanitized, longDetail, UserErrors.message(hostile))) {
        check(Regex("ST-E[0-9]{4} [^\\r\\n]+").matches(visible))
        check(visible.substringAfter(' ').length <= 15)
    }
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
