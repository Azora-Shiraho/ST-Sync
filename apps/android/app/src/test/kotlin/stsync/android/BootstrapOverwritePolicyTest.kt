package stsync.android

import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class BootstrapOverwritePolicyTest {
    @Test fun unreferencedPrivateDataIsRemovedOnlyWithoutRecovery() = withCleanupFixture { root ->
        val old = java.io.File(root, "data-imports/old").apply { mkdirs() }
        java.io.File(old, "payload").writeText("old data")
        val info = JSONObject().put("managed", true).put("dataRoot", old.absolutePath)
        cleanupCommittedSetupData(root, info, emptyList())
        assertTrue(old.exists())
        info.put("keepRecoveryPoint", false)
        assertTrue(setupDataCleanupEligible(root, old.absolutePath, emptyList()))
        cleanupCommittedSetupData(root, info, emptyList())
        assertFalse(old.exists())
        cleanupCommittedSetupData(root, info, emptyList())
    }

    @Test fun externalActiveAndRecoveryReferencesPreserveData() = withCleanupFixture { root ->
        val old = java.io.File(root, "data-imports/old").apply { mkdirs() }
        val info = JSONObject().put("managed", true).put("dataRoot", old.absolutePath)
            .put("keepRecoveryPoint", false)
        // Active and recovery references use the same overlap policy.
        for (reference in listOf(old.absolutePath, old.parentFile.absolutePath,
            java.io.File(old, "default-user").absolutePath, "content://provider/tree/data")) {
            assertFalse(setupDataCleanupEligible(root, old.absolutePath, listOf(reference)))
            cleanupCommittedSetupData(root, info, listOf(reference))
            assertTrue(old.exists())
        }
        val external = java.io.File(root, "external").apply { mkdirs() }
        info.put("dataRoot", external.absolutePath)
        cleanupCommittedSetupData(root, info, emptyList())
        assertTrue(external.exists())
        info.put("dataRoot", old.absolutePath).put("accessUri", "content://provider/tree/data")
        cleanupCommittedSetupData(root, info, emptyList())
        assertTrue(old.exists())
    }

    private fun withCleanupFixture(test: (java.io.File) -> Unit) {
        val base = java.io.File("../../build/android-overwrite-policy").apply { mkdirs() }
        val root = java.nio.file.Files.createTempDirectory(base.toPath(), "cleanup-").toFile().canonicalFile
        try { test(root) } finally { root.deleteRecursively() }
    }

    @Test fun recoveryPolicyDefaultsToRetained() {
        assertTrue(setupKeepsRecoveryPoint(JSONObject()))
        assertTrue(setupKeepsRecoveryPoint(JSONObject().put("keepRecoveryPoint", true)))
        assertFalse(setupKeepsRecoveryPoint(JSONObject().put("keepRecoveryPoint", false)))
    }

    @Test fun directOverwriteStillRequiresConfirmation() {
        val task = SetupTask("id", "bootstrap", "install", "queued", "queued", "",
            keepRecoveryPoint = false)
        assertFalse(task.keepRecoveryPoint)
        assertThrows(IllegalArgumentException::class.java) {
            requireBootstrapReplacementConfirmed(true, false)
        }
        requireBootstrapReplacementConfirmed(true, true)
        requireBootstrapReplacementConfirmed(false, false)
    }

    @Test fun bootstrapHasIndependentBuildGate() {
        assertTrue(BuildConfig.BOOTSTRAP_V2_ENABLED)
        assertEquals(BuildConfig.BOOTSTRAP_V2_ENABLED || BuildConfig.ISOLATED_CONTINUITY_CANDIDATE,
            BootstrapProtocol.ENABLED)
    }

    @Test fun desktopWaitingStatesExposeReadOnlyFlags() {
        assertTrue(InstanceBootstrapReceiver.State(phase = "waiting_desktop_approval").waitingDesktopApproval)
        assertTrue(InstanceBootstrapReceiver.State(diagnosticError = "desktop_not_stopped").waitingDesktopStop)
        assertFalse(InstanceBootstrapReceiver.State().waitingDesktopStop)
    }
}
