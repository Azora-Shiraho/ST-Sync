package stsync.android

import java.io.File

// Conservative same-process ownership for one application's private blob root.
// A failed close deliberately retains the lease until process termination.
internal object BootstrapJobOwnership {
    class Lease internal constructor(internal val key: Pair<String, String>, internal val owner: Any)
    private val leases = mutableMapOf<Pair<String, String>, Lease>()
    @Synchronized fun acquire(root: File, id: String, owner: Any): Lease {
        val key = root.canonicalPath to id
        val previous = leases[key]
        check(previous == null || previous.owner === owner) { "原作业仍由其他接收器持有，不能并行恢复" }
        return previous ?: Lease(key, owner).also { leases[key] = it }
    }
    @Synchronized fun release(lease: Lease) {
        check(leases[lease.key] === lease) { "初始化作业所有权不一致" }
        leases.remove(lease.key)
    }
}
