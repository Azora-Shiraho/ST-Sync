package stsync.android.ui

import android.net.Uri
import stsync.android.SafTavernCandidate
import stsync.android.SetupSafSelection
import org.junit.Assert.*
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class FirstSetupSelectionTest {
    @Test fun cancelledAndOlderScanResultsCannotReopenConfirmation() {
        val tree = Uri.parse("content://test/tree/source")
        val candidate = SafTavernCandidate("", tree)
        val scan = SetupSafSelection().begin(tree)
        val cleared = scan.clear()
        val late = cleared.complete(scan.generation, listOf(candidate))
        assertEquals(cleared, late)
        assertNull(late.confirmedTree(scan.generation, candidate))
        assertFalse(FirstSetupState().choose(FirstSetupSource.Folder)
            .copy(candidatePath = "", candidateGeneration = scan.generation)
            .canStart(false, false, late.generation, late.candidates.map { it.relativePath }, true))
    }

    @Test fun reselectingSameUriStillRequiresNewGenerationAndExplicitSelection() {
        val tree = Uri.parse("content://test/tree/source")
        val candidate = SafTavernCandidate("酒馆", tree)
        val first = SetupSafSelection().begin(tree).let { it.complete(it.generation, listOf(candidate)) }
        val choice = FirstSetupState().choose(FirstSetupSource.Folder)
            .copy(candidatePath = "酒馆", candidateGeneration = first.generation)
        val second = first.begin(tree).let { it.complete(it.generation, listOf(candidate)) }
        assertFalse(choice.canStart(false, false, second.generation, second.candidates.map { it.relativePath }, true))
        assertNull(second.confirmedTree(first.generation, candidate))
        assertEquals(tree, second.confirmedTree(second.generation, candidate))
    }

}
