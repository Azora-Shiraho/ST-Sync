package stsync.android

import android.content.Context
import java.io.File

// Compile-only host boundary for SetupTask codec/adapter host tests. No host
// operation is exercised; APK/service integration requires separate validation.
object EmbeddedHost {
    fun reserveFreshPort(context: Context, port: Int): Int = port
    fun configure(context: Context) {}
    suspend fun runTool(context: Context, id: String, source: File, wrapper: File): Int = error("host is not available in a JVM test")
    fun snapshot(context: Context): RuntimeInstance = error("host is not available in a JVM test")
    fun stop(context: Context): Unit = error("host is not available in a JVM test")
}
