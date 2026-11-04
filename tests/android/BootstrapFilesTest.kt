package stsync.android

import java.io.File
import java.nio.file.Files

fun main() {
    val root = Files.createTempDirectory("stsync-bootstrap-files").toFile()
    try {
        listOf("../outside", "/absolute", "a//b", "a\\b", "a/./b", "a/../b", "C:evil", "a\u0000b", "x. ", "x/")
            .forEach { value -> check(runCatching { BootstrapFiles.path(value) }.isFailure) { value } }
        check(BootstrapFiles.collisionKey("Data/CAFÉ.json") == BootstrapFiles.collisionKey("data/cafe\u0301.json"))
        check(BootstrapFiles.isolatedJobName("ab", "c") != BootstrapFiles.isolatedJobName("a", "bc"))
        check(BootstrapFiles.isolatedJobName("peer", "job1") != BootstrapFiles.isolatedJobName("peer", "job2"))
        val source = File(root, "source").apply { writeText("verified") }
        val out = File(root, "out").apply { mkdir() }
        BootstrapFiles.copyNew(source, out, "data/card.json") {}
        source.writeText("replacement")
        check(runCatching { BootstrapFiles.copyNew(source, out, "data/card.json") {} }.isFailure)
        check(File(out, "data/card.json").readText() == "verified")
        val external = File(root, "external").apply { mkdir() }
        Files.createSymbolicLink(File(out, "link").toPath(), external.toPath())
        check(runCatching { BootstrapFiles.copyNew(source, out, "link/escape") {} }.isFailure)
        check(!File(external, "escape").exists())
        check(bootstrapDataRelative("Data/Profile/Character.PNG") == "Profile/Character.PNG")
        check(bootstrapDataRelative("DATA/profile.json") == "profile.json")
        check(bootstrapDataRelative("data/profile.json") == "profile.json")
        check(bootstrapDataRelative("database/profile.json") == null)
        check(BootstrapFiles.hash(source) == BootstrapFiles.digest("replacement".toByteArray()))
        println("BootstrapFiles path, collision, isolation, no-overwrite, symlink, hash checks passed")
    } finally { root.deleteRecursively() }
}
