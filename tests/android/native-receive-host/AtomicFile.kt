package android.util

import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING

// Host-only adapter for manifest files. NativeInbox task records and content
// use their unmodified production I/O. This is not Android AtomicFile coverage.
class AtomicFile(private val base: File) {
    private val pending = File(base.path + ".new")
    fun startWrite(): FileOutputStream {
        require(base.parentFile.isDirectory || base.parentFile.mkdirs())
        return FileOutputStream(pending)
    }
    fun finishWrite(output: FileOutputStream) {
        output.fd.sync()
        output.close()
        Files.move(pending.toPath(), base.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
    }
    fun failWrite(output: FileOutputStream) {
        output.close()
        pending.delete()
    }
    fun openRead(): FileInputStream = FileInputStream(base)
}
