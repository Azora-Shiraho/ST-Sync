import java.util.Properties
import java.util.zip.ZipFile
import java.security.MessageDigest
// Application module of the ST-Sync Android app.
//
// The native side is built from the shared jni/, core/ and protocol/ sources
// through src/main/cpp/CMakeLists.txt; the JNI method names in this module match
// the exported symbols of that library.

plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.android)
    alias(libs.plugins.kotlin.compose)
}

val releaseSigning = listOf(
    System.getenv("STSYNC_ANDROID_KEYSTORE_FILE"),
    System.getenv("STSYNC_ANDROID_KEY_ALIAS"),
    System.getenv("STSYNC_ANDROID_KEYSTORE_PASSWORD"),
    System.getenv("STSYNC_ANDROID_KEY_PASSWORD"),
).all { !it.isNullOrBlank() } &&
    System.getenv("STSYNC_ANDROID_KEYSTORE_FILE")?.let { file(it).isFile } == true

val rootVersionProps = Properties().apply {
    val versionFile = rootProject.file("../../version.properties")
    if (versionFile.isFile) {
        versionFile.inputStream().use { load(it) }
    }
}
val stsyncMajor = rootVersionProps.getProperty("major", "0").trim().toInt()
val stsyncMinor = rootVersionProps.getProperty("minor", "2").trim().toInt()
val stsyncPatch = rootVersionProps.getProperty("patch", "0").trim().toInt()
val stsyncChannel = rootVersionProps.getProperty("channel", "dev").trim().lowercase()
val stsyncDate = rootVersionProps.getProperty("date", "").trim()
val stsyncBuild = rootVersionProps.getProperty("build", "1").trim().toInt()

val stsyncChannelCode = when (stsyncChannel) {
    "dev" -> 1
    "alpha" -> 2
    "beta" -> 3
    "rc" -> 4
    "release", "" -> 9
    else -> error("Unsupported version channel in version.properties: '$stsyncChannel'")
}
require(stsyncMajor in 0..20 && stsyncMinor in 0..99 && stsyncPatch in 0..99 && stsyncBuild in 0..999) {
    "Version components out of supported versionCode bounds: $stsyncMajor.$stsyncMinor.$stsyncPatch build=$stsyncBuild"
}

val computedVersionCode =
    stsyncMajor * 100_000_000 +
        stsyncMinor * 1_000_000 +
        stsyncPatch * 10_000 +
        stsyncChannelCode * 1_000 +
        stsyncBuild

val computedVersionName = buildString {
    append("$stsyncMajor.$stsyncMinor.$stsyncPatch")
    if (stsyncChannel.isNotEmpty() && stsyncChannel != "release") {
        append("-$stsyncChannel")
        if (stsyncDate.isNotEmpty()) append(".$stsyncDate")
        if (stsyncBuild > 1) append(".$stsyncBuild")
    }
}

val pairedWholeBeta = providers.gradleProperty("stsyncPairedWholeBeta").map { value ->
    require(value == "true" || value == "false") { "stsyncPairedWholeBeta must be true or false." }
    value.toBoolean()
}.getOrElse(false)
if (pairedWholeBeta) {
    require(providers.gradleProperty("stsyncVersionName").orNull == "0.1.2-beta.2" &&
        providers.gradleProperty("stsyncVersionCode").orNull == "5") {
        "The paired-sync Beta requires version 0.1.2-beta.2 and version code 5."
    }
}

android {
    namespace = "stsync.android"
    compileSdk = 35

    defaultConfig {
        applicationId = "stsync.android"
        buildConfigField("boolean", "ISOLATED_CONTINUITY_CANDIDATE", "false")
        buildConfigField("boolean", "PAIRED_WHOLE_ENABLED", "false")
        buildConfigField("boolean", "BOOTSTRAP_V2_ENABLED", "true")
        minSdk = 26
        targetSdk = 35
        versionCode = providers.gradleProperty("stsyncVersionCode").orNull?.toInt() ?: computedVersionCode
        versionName = providers.gradleProperty("stsyncVersionName").orNull ?: computedVersionName

        ndk {
            // Phones and tablets; add more ABIs only with a matching build check.
            abiFilters += listOf("arm64-v8a", "x86_64")
        }

        externalNativeBuild {
            cmake {
                cppFlags += listOf("-std=c++20")
                arguments += listOf(
                    "-DANDROID_STL=c++_shared",
                    // Android 16 checks every packaged library for 16 KB page
                    // alignment regardless of the device page size; without this
                    // the NDK links LOAD segments at 4 KB and the system shows a
                    // compatibility dialog when the app starts.
                    "-DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON",
                )
            }
        }
    }

    buildTypes {
        debug {
            buildConfigField("boolean", "PAIRED_WHOLE_ENABLED", "true")
        }
        create("betaQa") {
            initWith(getByName("debug"))
            buildConfigField("boolean", "ISOLATED_CONTINUITY_CANDIDATE", "true")
            applicationIdSuffix = ".betaqa20261115"
            versionNameSuffix = "-beta-qa-20261115"
            resValue("string", "app_name", "ST-Sync Beta 验收")
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        create("pairedWholeQa") {
            initWith(getByName("debug"))
            buildConfigField("boolean", "PAIRED_WHOLE_ENABLED", "true")
            applicationIdSuffix = ".pairedwholeqa20261125"
            versionNameSuffix = "-paired-whole-qa"
            resValue("string", "app_name", "ST-Sync 同步验收")
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        release {
            buildConfigField("boolean", "PAIRED_WHOLE_ENABLED", pairedWholeBeta.toString())
            isDebuggable = false
            isMinifyEnabled = false
            signingConfig = if (releaseSigning) signingConfigs.create("candidateRelease") {
                storeFile = file(requireNotNull(System.getenv("STSYNC_ANDROID_KEYSTORE_FILE")))
                storePassword = requireNotNull(System.getenv("STSYNC_ANDROID_KEYSTORE_PASSWORD"))
                keyAlias = requireNotNull(System.getenv("STSYNC_ANDROID_KEY_ALIAS"))
                keyPassword = requireNotNull(System.getenv("STSYNC_ANDROID_KEY_PASSWORD"))
            } else null
        }
        create("privateDiagQa") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".privateqa20261113"
            versionNameSuffix = "-private-diag-qa"
            resValue("string", "app_name", "ST-Sync Private Diagnostic QA")
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        create("layoutQa") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".layoutqa"
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        create("recoveryQa") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".recoveryqa20261102"
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        create("uiVerify") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".uiverify20261102"
            resValue("string", "app_name", "ST-Sync UI Preview")
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        create("receiveUiVerify") {
            initWith(getByName("debug"))
            applicationIdSuffix = ".receiveui20261106"
            resValue("string", "app_name", "ST-Sync Receive UI QA")
            matchingFallbacks += listOf("debug")
            isDebuggable = true
        }
        create("releaseQa") {
            initWith(getByName("release"))
            applicationIdSuffix = ".releaseqa"
            matchingFallbacks += listOf("release")
            isDebuggable = true
        }
        create("releaseBetaAcceptance") {
            initWith(getByName("release"))
            applicationIdSuffix = ".releasebetaacceptance"
            resValue("string", "app_name", "ST-Sync Beta 隔离验收")
            matchingFallbacks += listOf("release")
            isDebuggable = false
        }
        create("releaseQaArm64") {
            initWith(getByName("release"))
            applicationIdSuffix = ".releaseqa.arm64"
            matchingFallbacks += listOf("release")
            isDebuggable = true
        }
    }

    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
        }
    }

    testOptions { unitTests.isIncludeAndroidResources = true }

    buildFeatures {
        compose = true
        buildConfig = true
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    packaging {
        jniLibs {
            useLegacyPackaging = false
        }
    }

    sourceSets {
        getByName("main") {
            // The device-side verification reads the shared fixtures from the
            // APK assets, so the phone checks exactly the same sample files as
            // the JVM verification program. The files stay in tests/fixtures;
            // nothing is copied into this module.
            assets.srcDir("${rootProject.projectDir}/../../tests/fixtures")
        }
    }
}

kotlin {
    compilerOptions {
        jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17)
    }
}

dependencies {
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.robolectric:robolectric:4.14.1")
    testImplementation("androidx.compose.ui:ui-test-junit4")
    debugImplementation("androidx.compose.ui:ui-test-manifest")
    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.lifecycle.runtime.ktx)
    implementation(libs.androidx.activity.compose)
    implementation(platform(libs.androidx.compose.bom))
    implementation(libs.androidx.compose.ui)
    implementation(libs.androidx.compose.ui.graphics)
    implementation(libs.androidx.compose.ui.tooling.preview)
    implementation(libs.androidx.compose.material3)
    debugImplementation(libs.androidx.compose.ui.tooling)
}

// Propagate optional network settings to Robolectric's SDK dependency resolver.
tasks.withType<Test>().configureEach {
    maxHeapSize = "768m"
    listOf("user.home", "http.proxyHost", "http.proxyPort", "https.proxyHost", "https.proxyPort",
        "javax.net.ssl.trustStore").forEach { key -> System.getProperty(key)?.let { systemProperty(key, it) } }
    systemProperty("robolectric.dependency.repo.url", "https://repo.maven.apache.org/maven2")
    testLogging { events("passed", "failed", "skipped"); exceptionFormat = org.gradle.api.tasks.testing.logging.TestExceptionFormat.FULL }
}

// A production APK must never silently fall back to stock when candidate inputs
// were not generated. Qualification remains offline-only inside those assets.
val verifyCandidateAssets by tasks.registering {
    val assets = layout.projectDirectory.dir("src/main/assets")
    val names = listOf("embedded-components.json", "candidate-baseline.json", "candidate-overlay.zip", "candidate-sources.zip")
    val sourceBaseline = rootProject.file("../../integrations/sillytavern/android-1.19.1/baseline.json")
    inputs.files(names.map { assets.file(it) })
    inputs.file(sourceBaseline)
    doLast {
        fun digest(file: java.io.File) = MessageDigest.getInstance("SHA-256")
            .digest(file.readBytes()).joinToString("") { "%02x".format(it) }
        names.forEach { require(assets.file(it).asFile.isFile) { "Missing $it; run prepare-embedded-runtime.ps1" } }
        val manifest = groovy.json.JsonSlurper().parseText(assets.file("embedded-components.json").asFile.readText().removePrefix("\uFEFF")) as Map<*, *>
        val candidate = manifest["candidate"] as? Map<*, *> ?: error("Missing candidate identity")
        // Fixed candidate48 identity, independently shared with the packager and
        // runtime loader. Never learn an approved baseline from asset metadata.
        val baseline = "c627f8783b22c87e77c922b09560b9a28f2401ad0ca8dd852f8e83462508bf3e"
        val marker = "b9fc2007e6cf0b210267e42c9fdc142690b0fbc3397ae3cb936d4731543c0bf6"
        val upstream = "82b64a45c34facbc98ff4b9f33c067d3ccab6a17"
        require(sourceBaseline.isFile && digest(sourceBaseline) == baseline) { "Repository Android baseline differs from fixed candidate48" }
        require(candidate["schema"] == 1 && candidate["markerDigest"] == marker &&
            candidate["upstreamCommit"] == upstream && manifest["sourceCommit"] == upstream &&
            candidate["patchCount"] == 48 && candidate["outputCount"] == 79) { "Candidate48 metadata identity mismatch" }
        require(candidate["baselineDigest"] == baseline && digest(assets.file("candidate-baseline.json").asFile) == baseline)
        require(candidate["productionEnabled"] == false && candidate["partialTree"] == true)
        require(digest(assets.file("candidate-overlay.zip").asFile) == candidate["overlayDigest"])
        require(digest(assets.file("candidate-sources.zip").asFile) == candidate["sourcesDigest"])
        // Archive digests in the manifest only detect accidental mismatch.
        // Authenticate extracted payloads independently against the pinned baseline.
        fun bytesDigest(bytes: ByteArray) = MessageDigest.getInstance("SHA-256")
            .digest(bytes).joinToString("") { "%02x".format(it) }
        fun unpack(name: String): Map<String, ByteArray> {
            val file = assets.file(name).asFile
            require(file.length() <= 16L * 1024 * 1024) { "Candidate archive too large" }
            val result = linkedMapOf<String, ByteArray>()
            var total = 0L
            ZipFile(file).use { zip ->
                val rows = zip.entries()
                while (rows.hasMoreElements()) {
                    val entry = rows.nextElement()
                    require(!entry.isDirectory && result.size < 30000 && !result.containsKey(entry.name)) { "Invalid candidate archive entry" }
                    val bytes = zip.getInputStream(entry).use { it.readNBytes(16 * 1024 * 1024 + 1) }
                    total += bytes.size
                    require(bytes.size <= 16 * 1024 * 1024 && total <= 16L * 1024 * 1024) { "Expanded candidate archive too large" }
                    result[entry.name] = bytes
                }
            }
            return result
        }
        val pinned = groovy.json.JsonSlurper().parse(sourceBaseline) as Map<*, *>
        require(pinned["commit"] == upstream && pinned["status"] == "offline-candidate-only")
        val files = pinned["files"] as List<*>
        val patches = pinned["patches"] as List<*>
        require(files.size == 79 && patches.size == 48)
        val overlay = unpack("candidate-overlay.zip")
        val expectedOverlay = linkedMapOf("OFFLINE_FIXTURE_ONLY.json" to marker)
        files.forEach { row ->
            val item = row as Map<*, *>
            val path = item["path"] as String
            require(expectedOverlay.put(path, item["output_sha256"] as String) == null)
        }
        require(overlay.keys == expectedOverlay.keys) { "Candidate overlay roster mismatch" }
        expectedOverlay.forEach { (path, expected) -> require(bytesDigest(overlay.getValue(path)) == expected) { "Candidate overlay output mismatch: $path" } }
        val sources = unpack("candidate-sources.zip")
        require(sources["baseline.json"]?.contentEquals(sourceBaseline.readBytes()) == true &&
            sources["OFFLINE_FIXTURE_ONLY.json"]?.contentEquals(overlay.getValue("OFFLINE_FIXTURE_ONLY.json")) == true)
        patches.forEach { row ->
            val item = row as Map<*, *>
            require(bytesDigest(sources.getValue(item["path"] as String)) == item["sha256"]) { "Candidate source patch mismatch" }
        }
        files.forEach { row ->
            val item = row as Map<*, *>
            if (item["input_sha256"] != null) require(bytesDigest(sources.getValue("upstream/" + item["path"])) == item["input_sha256"]) { "Candidate upstream input mismatch" }
        }
    }
}
val generateSharedIcons by tasks.registering {
    val iconManifest = rootProject.file("../../design/icons/icons.json")
    val genScript = rootProject.file("../../tools/scripts/gen_icons.py")
    val generatedKt = layout.projectDirectory.file("src/main/kotlin/stsync/android/ui/SharedIcons.kt")
    inputs.files(iconManifest, genScript)
    outputs.file(generatedKt)
    doLast {
        if (!iconManifest.isFile || !genScript.isFile) return@doLast
        val candidates = listOf("python", "python3", "py")
        val cmd = candidates.firstOrNull { bin ->
            try {
                ProcessBuilder(bin, "--version").start().waitFor() == 0
            } catch (_: Exception) {
                false
            }
        }
        if (cmd != null) {
            val proc = ProcessBuilder(cmd, genScript.absolutePath, "--android")
                .directory(rootProject.file("../.."))
                .inheritIO()
                .start()
            val code = proc.waitFor()
            if (code != 0) {
                throw GradleException("gen_icons.py --android failed with exit code $code")
            }
        }
    }
}
val generateSharedThemes by tasks.registering {
    val themeManifest = rootProject.file("../../design/themes/presets.json")
    val genScript = rootProject.file("../../tools/scripts/gen_themes.py")
    val generatedKt = layout.projectDirectory.file("src/main/kotlin/stsync/android/ui/GeneratedColorPresets.kt")
    inputs.files(themeManifest, genScript)
    outputs.file(generatedKt)
    doLast {
        if (!themeManifest.isFile || !genScript.isFile) return@doLast
        val candidates = listOf("python", "python3", "py")
        val cmd = candidates.firstOrNull { bin ->
            try {
                ProcessBuilder(bin, "--version").start().waitFor() == 0
            } catch (_: Exception) {
                false
            }
        }
        if (cmd != null) {
            val proc = ProcessBuilder(cmd, genScript.absolutePath, "--android")
                .directory(rootProject.file("../.."))
                .inheritIO()
                .start()
            val code = proc.waitFor()
            if (code != 0) {
                throw GradleException("gen_themes.py --android failed with exit code $code")
            }
        }
    }
}
tasks.named("preBuild").configure { dependsOn(verifyCandidateAssets, generateSharedIcons, generateSharedThemes) }
