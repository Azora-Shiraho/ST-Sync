package stsync.android.ui

fun main() {
    var checks = 0
    fun expect(from: NavigationLocation, to: NavigationLocation, direction: Int, duration: Int, reduced: Boolean = false) {
        check(navigationMotion(from, to, reduced) == NavigationMotionSpec(direction, duration)) { "$from -> $to" }
        checks++
    }
    val home = NavigationLocation("tavern", "tavern", 0)
    val tabs = listOf("tavern", "devices", "activity", "settings").map { NavigationLocation(it, it, 0) }
    for ((i, from) in tabs.withIndex()) for ((j, to) in tabs.withIndex()) {
        expect(from, to, j.compareTo(i), if (i == j) 0 else 180)
        expect(from, to, 0, 0, reduced = true)
    }
    val device = NavigationLocation("devices", "device-detail:one", 1)
    val receive = NavigationLocation("devices", "receive:one", 2)
    val otherDevice = device.copy(route = "device-detail:two")
    expect(tabs[1], device, 1, 180)
    expect(device, receive, 1, 180)
    expect(receive, device, -1, 180)
    expect(device, tabs[1], -1, 180)
    expect(device, otherDevice, 0, 120)
    expect(device, device, 0, 0) // Progress recomposition is not navigation.
    expect(receive, home, -1, 180) // Root back returns home, not a deeper route.
    // Interrupted navigation follows the most recently selected route, not an old animation endpoint.
    val rapid = listOf(home, tabs[1], device, receive, device, tabs[2], tabs[1], home, tabs[1], home)
    for ((from, to) in rapid.zipWithNext()) {
        val reverse = navigationMotion(to, from, false)
        val forward = navigationMotion(from, to, false)
        check(reverse.direction == -forward.direction)
        expect(from, to, 0, 0, reduced = true)
    }
    println("PASS $checks navigation policy checks (not Compose or device acceptance)")
}
