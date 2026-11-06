package stsync.android

import android.util.AtomicFile
import java.io.File
import java.io.FileOutputStream
import java.nio.file.Files
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
import java.nio.file.StandardCopyOption.REPLACE_EXISTING
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.annotation.RealObject

/** Preserve Android's atomic replacement on hosts where File.renameTo cannot replace an existing file. */
@Implements(AtomicFile::class)
class HostAtomicFileShadow {
    @RealObject lateinit var actual: AtomicFile

    @Implementation
    fun finishWrite(stream: FileOutputStream?) {
        if (stream == null) return
        stream.fd.sync()
        stream.close()
        val base = actual.baseFile
        val pending = File(base.path + ".new")
        // No copy/delete fallback: inability to atomically replace remains a failing test.
        Files.move(pending.toPath(), base.toPath(), ATOMIC_MOVE, REPLACE_EXISTING)
    }
}
