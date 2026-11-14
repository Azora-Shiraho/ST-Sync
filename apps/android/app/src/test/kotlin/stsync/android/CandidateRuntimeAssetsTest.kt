package stsync.android

import android.content.Context
import android.content.ContextWrapper
import java.io.File
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.nio.file.Files
import java.security.MessageDigest
import java.util.zip.ZipEntry
import java.util.zip.ZipInputStream
import java.util.zip.ZipOutputStream
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34], manifest = Config.NONE)
class CandidateRuntimeAssetsTest {
    private lateinit var directory: File
    private lateinit var context: Context
    private lateinit var assets: MutableMap<String, ByteArray>
    private lateinit var source: File

    @Before fun setUp() {
        directory = Files.createTempDirectory("stsync-candidate-").toFile()
        context = object : ContextWrapper(RuntimeEnvironment.getApplication()) {
            override fun getFilesDir() = File(directory, "files").apply { mkdirs() }
            override fun getApplicationContext(): Context = this
        }
        assets = listOf("embedded-components.json", "candidate-baseline.json", "candidate-overlay.zip", "candidate-sources.zip")
            .associateWith { context.assets.open(it).use { input -> input.readBytes() } }.toMutableMap()
        source = File(directory, "staging").apply { mkdirs() }
        // Exact original inputs shipped beside the patches, not synthetic stand-ins.
        ZipInputStream(ByteArrayInputStream(assets.getValue("candidate-sources.zip"))).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                if (entry.name.startsWith("upstream/")) {
                    val file = File(source, entry.name.removePrefix("upstream/"))
                    file.parentFile!!.mkdirs()
                    file.writeBytes(zip.readBytes())
                }
            }
        }
    }
    @After fun tearDown() { directory.deleteRecursively() }
    private fun load() = CandidateRuntimeAssets.load { assets.getValue(it) }
    private fun rejected(block: () -> Unit) {
        assertTrue("Must fail closed", runCatching(block).isFailure)
    }
    private fun mutateMetadata(change: (JSONObject) -> Unit) {
        val json = JSONObject(assets.getValue("embedded-components.json").toString(Charsets.UTF_8))
        change(json.getJSONObject("candidate"))
        assets["embedded-components.json"] = json.toString().toByteArray()
    }
    private fun install() { load().applyToStaging(source) }

    @Test fun prior27MetadataIsRejected() {
        mutateMetadata { it.put("patchCount", 27) }
        rejected { install() }
    }

    @Test fun exactCandidateAppliesAll79OutputsAndReloadVerifiesThem() {
        install()
        CandidateRuntimeAssets.load(context).verifyInstalled(source)
        val baseline = JSONObject(assets.getValue("candidate-baseline.json").toString(Charsets.UTF_8))
        val files = baseline.getJSONArray("files")
        assertEquals(79, files.length())
        for (i in 0 until files.length()) assertTrue(File(source, files.getJSONObject(i).getString("path")).isFile)
        assertFalse(JSONObject(File(source, CandidateRuntimeAssets.MARKER_NAME).readText()).getBoolean("production_enabled"))
        assertTrue(JSONObject(File(source, CandidateRuntimeAssets.MARKER_NAME).readText()).getBoolean("partial_tree"))
        assertFalse(BootstrapProtocol.RELEASE_ENABLED)
    }
    @Test fun twentyFirstPatchPreservesQualificationAndInstallsPrivateParent() {
        install()
        val baseline = JSONObject(assets.getValue("candidate-baseline.json").toString(Charsets.UTF_8))
        assertEquals(44, baseline.getJSONArray("patches").length())
        val main = File(source, "src/server-main.js").readText()
        assertTrue(main.contains("await stsyncScopedServerDrain.stopAndDrain();"))
        assertTrue(main.contains("process.exit(failedExit ? 1 : 0);"))
        assertTrue(main.contains("createPinnedPrivateCommandHost"))
        val script = File(source, "public/script.js").readText()
        assertTrue(script.contains("try { return await generateNormalForSync(); }"))
        val marker = JSONObject(File(source, CandidateRuntimeAssets.MARKER_NAME).readText())
        assertFalse(marker.getBoolean("full_application_consistency"))
        assertFalse(marker.getBoolean("production_enabled"))
        assertTrue(marker.getBoolean("partial_tree"))
    }
    @Test fun priorTwentyPatchMetadataCannotPassNewIdentity() {
        mutateMetadata { it.put("patchCount", 20) }
        rejected { load() }
    }
    @Test fun stockCannotBeMistakenForInstalledCandidate() { rejected { load().verifyInstalled(source) } }
    @Test fun modifiedStockInputIsRejectedBeforeAnyOverlayWrite() {
        File(source, "public/script.js").appendText("\nchanged")
        rejected { install() }
        assertFalse(File(source, CandidateRuntimeAssets.MARKER_NAME).exists())
        assertFalse(File(source, "public/lib/st-sync-event-ownership.js").exists())
    }
    @Test fun unexpectedNewCandidatePathIsRejectedBeforeAnyWrite() {
        val file = File(source, "public/lib/st-sync-event-ownership.js")
        file.parentFile!!.mkdirs(); file.writeText("user content")
        rejected { install() }
        assertEquals("user content", file.readText())
        assertFalse(File(source, CandidateRuntimeAssets.MARKER_NAME).exists())
    }
    @Test fun reapplyingDoesNotOverwriteAnExistingCandidate() { install(); rejected { install() } }
    @Test fun missingOutputRefusesReuseOrStartup() { install(); File(source, "public/script.js").delete(); rejected { load().verifyInstalled(source) } }
    @Test fun tamperedOutputRefusesReuseOrStartup() { install(); File(source, "public/script.js").appendText("changed"); rejected { load().verifyInstalled(source) } }
    @Test fun upgradedMarkerCannotGrantQualification() {
        install(); val marker = File(source, CandidateRuntimeAssets.MARKER_NAME)
        marker.writeText(marker.readText().replace("\"partial_tree\": true", "\"partial_tree\": false"))
        rejected { load().verifyInstalled(source) }
    }
    @Test fun missingMarkerRefusesCandidateVerification() { install(); File(source, CandidateRuntimeAssets.MARKER_NAME).delete(); rejected { load().verifyInstalled(source) } }
    @Test fun outputSymlinkIsRejectedEvenWhenTargetBytesMatch() {
        install(); val file = File(source, "public/script.js"); val outside = File(directory, "outside")
        outside.writeBytes(file.readBytes()); file.delete(); Files.createSymbolicLink(file.toPath(), outside.toPath())
        rejected { load().verifyInstalled(source) }
    }
    @Test fun assetTamperingFailsBeforeSourceChanges() {
        assets["candidate-overlay.zip"] = assets.getValue("candidate-overlay.zip") + byteArrayOf(1)
        rejected { load() }; assertFalse(File(source, CandidateRuntimeAssets.MARKER_NAME).exists())
    }
    @Test fun missingSourcesOrLicenseAssetFailsClosed() { assets.remove("candidate-sources.zip"); rejected { load() } }
    @Test fun changedBaselineCannotBeAcceptedByUpdatingManifestDigest() {
        assets["candidate-baseline.json"] = assets.getValue("candidate-baseline.json") + byteArrayOf(32)
        rejected { load() }
    }
    @Test fun metadataCannotEnableProductionOrRemovePartialQualification() {
        mutateMetadata { it.put("productionEnabled", true) }; rejected { load() }
        mutateMetadata { it.put("productionEnabled", false).put("partialTree", false) }; rejected { load() }
    }
    @Test fun extraOverlayEntryFailsEvenWithUpdatedArchiveDigest() {
        val out = ByteArrayOutputStream()
        ZipOutputStream(out).use { zip -> zip.putNextEntry(ZipEntry("../outside")); zip.write(byteArrayOf(1)); zip.closeEntry() }
        assets["candidate-overlay.zip"] = out.toByteArray()
        mutateMetadata { it.put("overlayDigest", MessageDigest.getInstance("SHA-256").digest(out.toByteArray()).joinToString("") { b -> "%02x".format(b) }) }
        rejected { load() }
    }
    @Test fun baselineNamesSeparateStockFromSameUpstreamCandidate() {
        val stock = CandidateRuntimeAssets.baselineName(source, CandidateRuntimeAssets.UPSTREAM)
        install()
        assertNotEquals(stock, CandidateRuntimeAssets.baselineName(source, CandidateRuntimeAssets.UPSTREAM))
    }
    @Test fun runtimePreflightRejectsOldManagedStockWithoutChangingItsData() {
        val data = File(directory, "data").apply { mkdirs() }; val keep = File(data, "settings.json").apply { writeText("keep") }
        RuntimeStore(context, "embedded").update { it.copy(source = "github", installPath = source.path, dataRoot = data.path) }
        rejected { CandidateRuntimeAssets.verifyRuntime(context) }
        assertEquals("keep", keep.readText()); assertFalse(File(source, CandidateRuntimeAssets.MARKER_NAME).exists())
        install(); CandidateRuntimeAssets.verifyRuntime(context)
    }
    @Test fun unrelatedImportedStockGetsNoCandidateQualification() {
        RuntimeStore(context, "embedded").update { it.copy(source = "folder", installPath = source.path) }
        CandidateRuntimeAssets.verifyRuntime(context)
        assertFalse(File(source, CandidateRuntimeAssets.MARKER_NAME).exists())
        assertFalse(BootstrapProtocol.RELEASE_ENABLED)
    }
    @Test fun realSetupReuseRejectsStockAndTamperedCandidateEvenWithMatchingUpstreamReceipt() {
        val manager = AndroidSetupManager(context)
        val manifest = JSONObject(assets.getValue("embedded-components.json").toString(Charsets.UTF_8))
        val task = SetupTask("reuse", "github", "install", "failed", "dependencies", "fixture",
            commit = CandidateRuntimeAssets.UPSTREAM, stagingPath = source.path,
            verifiedSourceDigest = manifest.getString("sourceDigest"))
        val method = AndroidSetupManager::class.java.getDeclaredMethod("canReuseVerifiedSource", SetupTask::class.java)
        method.isAccessible = true
        assertEquals(false, method.invoke(manager, task))
        install()
        assertEquals(true, method.invoke(manager, task))
        File(source, "public/script.js").appendText("changed")
        assertEquals(false, method.invoke(manager, task))
    }
    @Test fun actualStartRejectsLegacyStockEvenWhenOldRuntimeReportsReady() {
        RuntimeStore(context, "embedded").update { it.copy(source = "github", installPath = source.path, httpReady = true) }
        rejected { EmbeddedHost.start(context) }
        assertFalse(File(context.filesDir, "embedded/desired-state").exists())
        assertFalse(File(source, CandidateRuntimeAssets.MARKER_NAME).exists())
    }

    @Test fun partialStagingNeverMutatesActiveInstallationOrData() {
        val active = File(directory, "active").apply { mkdirs() }; File(active, "server.js").writeText("old")
        install(); File(source, "public/script.js").delete(); rejected { load().verifyInstalled(source) }
        assertEquals("old", File(active, "server.js").readText())
    }
}
