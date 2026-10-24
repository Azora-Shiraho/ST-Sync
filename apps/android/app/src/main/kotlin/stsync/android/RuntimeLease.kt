package stsync.android

import android.content.Context
import java.io.File
import java.io.RandomAccessFile

object RuntimeLease {
    fun <T> exclusive(context: Context, operation: () -> T): T {
        val root = File(context.filesDir, "embedded").apply { mkdirs() }
        RandomAccessFile(File(root, "runtime.lock"), "rw").use { file ->
            val lock = requireNotNull(file.channel.tryLock()) { "runtime or deployment is busy" }
            try { return operation() } finally { lock.release() }
        }
    }
}
