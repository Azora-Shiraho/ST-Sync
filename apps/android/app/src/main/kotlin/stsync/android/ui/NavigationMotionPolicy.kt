package stsync.android.ui

/** A route identity excludes status/progress so background updates never navigate. */
data class NavigationLocation(val section: String, val route: String, val depth: Int)

data class NavigationMotionSpec(val direction: Int, val durationMillis: Int)

fun navigationMotion(from: NavigationLocation, to: NavigationLocation, reducedMotion: Boolean): NavigationMotionSpec {
    if (from == to || reducedMotion) return NavigationMotionSpec(0, 0)
    val order = listOf("tavern", "devices", "activity", "settings")
    val direction = if (from.section != to.section) {
        order.indexOf(to.section).compareTo(order.indexOf(from.section))
    } else {
        to.depth.compareTo(from.depth)
    }
    // Sibling destinations fade; pushing/popping and tabs have a consistent direction.
    return NavigationMotionSpec(direction, if (direction == 0) 120 else 180)
}
