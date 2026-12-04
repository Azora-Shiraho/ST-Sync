package stsync.android.ui

// User-facing labels for protocol task states. English protocol state names stay
// available in the development diagnostics screen.
fun taskStateLabel(state: String): String = when (state) {
    "verified" -> "已校验暂存"
    "complete" -> "已完成"
    "succeeded" -> "已完成"
    "pending", "queued" -> "等待中"
    "receiving" -> "正在接收"
    "running" -> "进行中"
    "downloading" -> "下载中"
    "importing" -> "导入中"
    "dependencies" -> "安装依赖"
    "switching" -> "切换中"
    "needs_confirmation" -> "需要确认"
    "cancelled" -> "已取消"
    "failed" -> "失败"
    "interrupted" -> "已中断"
    "none" -> "未开始"
    "" -> "未知"
    else -> state
}

fun taskStateTone(state: String): StatusTone = when (state) {
    "verified", "complete", "succeeded" -> StatusTone.Connected
    "receiving", "pending", "queued", "running", "downloading", "importing",
    "dependencies", "switching", "needs_confirmation", "interrupted" -> StatusTone.Waiting
    "failed" -> StatusTone.Error
    else -> StatusTone.Idle
}
