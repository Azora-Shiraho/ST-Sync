package stsync.android

object EmbeddedNode {
    init { System.loadLibrary("stsync_node_host") }
    external fun run(root: String, script: String): Int
    external fun requestStop()
}
