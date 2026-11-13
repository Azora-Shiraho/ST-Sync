package stsync.android

/** A displayable scope from the current authenticated connection, not capture authority. */
data class BootstrapSourceSelection(
    val peerId: String,
    val mappingId: String,
    val rootId: String,
    val label: String,
    val epoch: String,
)
