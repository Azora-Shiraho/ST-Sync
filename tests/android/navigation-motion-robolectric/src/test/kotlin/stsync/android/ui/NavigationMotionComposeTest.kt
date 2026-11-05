package stsync.android.ui

import android.provider.Settings
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.material3.Text
import androidx.compose.foundation.clickable
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.test.*
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.unit.dp
import org.junit.Assert.*
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.LooperMode

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
@LooperMode(LooperMode.Mode.PAUSED)
class NavigationMotionComposeTest {
 @get:Rule val rule = createAndroidComposeRule<ComponentActivity>()
 private val a = NavigationLocation("tavern", "home", 0)
 private val b = NavigationLocation("devices", "detail", 1)

 @Test fun rapidNavigationHasOnePageAndOnlyCurrentBackHandler() {
  val location = mutableStateOf(a)
  val backs = mutableListOf<String>()
  rule.setContent {
   CompositionLocalProvider(LocalReducedMotion provides false) {
    val current = location.value
    NavigationMotion(current) {
     BackHandler { backs += current.section }
     Box(Modifier.size(100.dp).testTag("page-" + current.section))
    }
   }
  }
  rule.mainClock.autoAdvance = false
  repeat(4) {
   rule.runOnIdle { location.value = b }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
   rule.onAllNodes(hasTestTag("page-devices"), useUnmergedTree = true).assertCountEquals(1)
   rule.onNodeWithTag("page-tavern").assertDoesNotExist()
   rule.runOnIdle { rule.activity.onBackPressedDispatcher.onBackPressed() }
   rule.runOnIdle { location.value = a }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
   rule.onAllNodes(hasTestTag("page-tavern"), useUnmergedTree = true).assertCountEquals(1)
   rule.onNodeWithTag("page-devices").assertDoesNotExist()
   rule.runOnIdle { rule.activity.onBackPressedDispatcher.onBackPressed() }
  }
  assertEquals(List(4) { listOf("devices", "tavern") }.flatten(), backs)
  rule.mainClock.advanceTimeBy(300); rule.waitForIdle()
  rule.onNodeWithTag("page-tavern").assertExists()
 }

 @Test fun animationHasIntermediatePositionAndSettles() {
  val location = mutableStateOf(a)
  rule.setContent { CompositionLocalProvider(LocalReducedMotion provides false) {
   NavigationMotion(location.value) { Box(Modifier.size(100.dp).testTag("page")) }
  } }
  rule.mainClock.autoAdvance = false
  rule.runOnIdle { location.value = b }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
  val initial = rule.onNodeWithTag("page").fetchSemanticsNode().boundsInRoot.left
  rule.mainClock.advanceTimeBy(80); rule.waitForIdle()
  val middle = rule.onNodeWithTag("page").fetchSemanticsNode().boundsInRoot.left
  rule.mainClock.advanceTimeBy(300); rule.waitForIdle()
  val end = rule.onNodeWithTag("page").fetchSemanticsNode().boundsInRoot.left
  assertTrue("initial=$initial middle=$middle", initial > middle)
  assertTrue("middle=$middle end=$end", middle > end)
  assertEquals(0f, end, 0.1f)
 }

 @Test fun saveableStateRemainsIndependentAcrossRapidRoundTrips() {
  val location = mutableStateOf(a)
  rule.setContent {
   val holder = rememberSaveableStateHolder()
   CompositionLocalProvider(LocalReducedMotion provides false) {
    val current = location.value
    NavigationMotion(current) {
     holder.SaveableStateProvider("${current.section}:${current.route}") {
      var count by rememberSaveable { mutableStateOf(0) }
      Text("${current.section}:$count", Modifier.testTag("counter").clickable { count++ })
     }
    }
   }
  }
  rule.onNodeWithTag("counter").performClick()
  rule.onNodeWithTag("counter").assertTextEquals("tavern:1")
  rule.mainClock.autoAdvance = false
  rule.runOnIdle { location.value = b }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
  rule.onNodeWithTag("counter").assertTextEquals("devices:0")
  rule.onNodeWithTag("counter").performClick()
  rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
  rule.onNodeWithTag("counter").assertTextEquals("devices:1")
  rule.runOnIdle { location.value = a }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
  rule.onAllNodesWithTag("counter").assertCountEquals(1)
  rule.onNodeWithTag("counter").assertTextEquals("tavern:1")
  rule.runOnIdle { location.value = b }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
  rule.onNodeWithTag("counter").assertTextEquals("devices:1")
 }

 @Test fun reducedMotionSkipsTranslationAndThemeObservesSettings() {
  val location = mutableStateOf(a)
  rule.runOnUiThread {
   Settings.Global.putFloat(rule.activity.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f)
   Settings.Global.putFloat(rule.activity.contentResolver, Settings.Global.TRANSITION_ANIMATION_SCALE, 1f)
  }
  var observed = true
  rule.setContent { GlassTheme {
   val reduced = LocalReducedMotion.current
   SideEffect { observed = reduced }
   NavigationMotion(location.value) { Box(Modifier.size(100.dp).testTag("page-" + location.value.section)) }
  } }
  rule.runOnIdle { assertFalse(observed) }
  rule.runOnUiThread {
   Settings.Global.putFloat(rule.activity.contentResolver, Settings.Global.TRANSITION_ANIMATION_SCALE, 0f)
   rule.activity.contentResolver.notifyChange(Settings.Global.getUriFor(Settings.Global.TRANSITION_ANIMATION_SCALE), null)
  }
  rule.waitForIdle()
  rule.runOnIdle { assertTrue(observed) }
  rule.mainClock.autoAdvance = false
  rule.runOnIdle { location.value = b }; rule.waitForIdle(); rule.mainClock.advanceTimeBy(32); rule.waitForIdle()
  rule.onNodeWithTag("page-tavern").assertDoesNotExist()
  assertEquals(0f, rule.onNodeWithTag("page-devices").fetchSemanticsNode().boundsInRoot.left, 0.1f)
 }
}
