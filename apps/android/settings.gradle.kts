// Repository and plugin configuration for the ST-Sync Android application.
//
// The Android side consumes the same shared core, protocol library and JNI
// boundary sources as the desktop side (../../jni, ../../core, ../../protocol).
// No protocol constant is redefined here.

pluginManagement {
    repositories {
        google {
            content {
                includeGroupByRegex("com\\.android.*")
                includeGroupByRegex("com\\.google.*")
                includeGroupByRegex("androidx.*")
            }
        }
        mavenCentral()
        gradlePluginPortal()
    }
}

dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}

rootProject.name = "STSyncAndroid"
include(":app")