package stsync.android
import android.content.ContextWrapper
import java.io.File
import java.nio.file.Files
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk=[34], manifest=Config.NONE)
class PrivateDiagnosticSourceTest {
    private fun context(dir:File)=object:ContextWrapper(RuntimeEnvironment.getApplication()) { override fun getFilesDir()=dir }
    @Test fun fixedAssetsIdentityAndBudget() {
        val app=RuntimeEnvironment.getApplication()
        val identities=listOf("diagnostic-runtime-manifest.bin" to PrivateDiagnosticSource.FIXED.manifestSha256,"diagnostic-index.html" to PrivateDiagnosticSource.FIXED.htmlSha256,"diagnostic-control.js" to PrivateDiagnosticSource.FIXED.controlSha256,"diagnostic-host.cjs" to PrivateDiagnosticSource.FIXED.hostSha256)
        for((name,digest) in identities){val bytes=app.assets.open(name).use{it.readBytes()};assertEquals(digest,java.security.MessageDigest.getInstance("SHA-256").digest(bytes).joinToString(""){"%02x".format(it)})}
    }
    @Test fun missingInstallationCannotCreateRuntime(){val dir=Files.createTempDirectory("diag-no-source").toFile();try {assertThrows(Exception::class.java){PrivateDiagnosticSource(context(dir)).prepare{}};assertFalse(File(dir,"diagnostics").exists())}finally{dir.deleteRecursively()}}
    @Test fun cancellationBeforeCopyCreatesNothing(){val dir=Files.createTempDirectory("diag-cancel").toFile();try {assertThrows(IllegalStateException::class.java){PrivateDiagnosticSource(context(dir)).prepare{error("cancelled")}};assertTrue(dir.listFiles()!!.isEmpty())}finally{dir.deleteRecursively()}}
    @Test fun invalidManifestHashRejected(){val dir=Files.createTempDirectory("diag-hash").toFile();try {assertThrows(Exception::class.java){PrivateDiagnosticSource(context(dir),PrivateDiagnosticSource.FIXED.copy(manifestSha256="0".repeat(64))).prepare{}};assertTrue(dir.listFiles()!!.isEmpty())}finally{dir.deleteRecursively()}}
    @Test fun linkedInstallationIsRejectedWithoutTouchingTarget(){
        val dir=Files.createTempDirectory("diag-link").toFile();val target=Files.createTempDirectory("diag-existing").toFile()
        try { File(target,"data").mkdir();File(target,"data/keep").writeText("untouched")
            File(dir,"embedded").mkdir();Files.createSymbolicLink(File(dir,"embedded/tavern").toPath(),target.toPath())
            assertThrows(IllegalArgumentException::class.java){PrivateDiagnosticSource(context(dir)).prepare{}}
            assertFalse(File(dir,"diagnostics").exists());assertEquals("untouched",File(target,"data/keep").readText())
        } finally { dir.deleteRecursively();target.deleteRecursively() }
    }
    @Test fun trustedContextRootAliasIsResolvedButMissingSourceStillFails(){
        val parent=Files.createTempDirectory("diag-platform-alias").toFile();val root=File(parent,"actual").apply{mkdir()}
        val alias=File(parent,"platform-alias");Files.createSymbolicLink(alias.toPath(),root.toPath())
        try { File(root,"embedded/tavern").mkdirs()
            assertThrows(Exception::class.java){PrivateDiagnosticSource(context(alias)).prepare{}}
            // Passed the trusted-root alias check and reached fixed source copying;
            // absent allowlisted bytes still prevent launch.
            assertTrue(File(root,"diagnostics/private-command").isDirectory)
            assertFalse(File(root,"data").exists())
        } finally { Files.deleteIfExists(alias.toPath());parent.deleteRecursively() }
    }
}
