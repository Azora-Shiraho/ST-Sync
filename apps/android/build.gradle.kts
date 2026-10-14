// Root build script of the ST-Sync Android application.
//
// Plugin versions live in gradle/libs.versions.toml so the module scripts and
// this file cannot disagree.

plugins {
    alias(libs.plugins.android.application) apply false
    alias(libs.plugins.kotlin.android) apply false
    alias(libs.plugins.kotlin.compose) apply false
}