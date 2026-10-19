package stsync.android.ui

// User-facing labels for protocol task states. English protocol state names stay
// available in the development diagnostics screen.
fun taskStateLabel(state: String): String = when (state) {
    "verified" -> "已校验暂存"
    "complete" -> "接收完成"
    "pending" -> "待接收"
    "receiving" -> "正在接收"
    "failed" -> "校验失败"
    "interrupted" -> "接收中断，可重试"
    "none" -> "未接收"
    "" -> "未知"
    else -> state
}

fun taskStateTone(state: String): StatusTone = when (state) {
    "verified", "complete" -> StatusTone.Connected
    "receiving", "pending" -> StatusTone.Waiting
    "failed" -> StatusTone.Error
    "interrupted" -> StatusTone.Waiting
    else -> StatusTone.Idle
}
