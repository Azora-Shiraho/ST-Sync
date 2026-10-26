package stsync.android

import android.content.Context

// Durable user preferences kept apart from pairing and task records.
class AppPreferences(context: Context) {
    private val prefs = context.getSharedPreferences("stsync-preferences", Context.MODE_PRIVATE)

    // Classic solid is the shipped default; liquid glass is the optional
    // experimental material. An explicit user choice always wins.
    var material: String
        get() = prefs.getString(KEY_MATERIAL, MATERIAL_CLASSIC) ?: MATERIAL_CLASSIC
        set(value) {
            prefs.edit().putString(KEY_MATERIAL, value).apply()
        }

    var githubMirror: String
        get() = prefs.getString(KEY_GITHUB_MIRROR, "").orEmpty()
        set(value) { prefs.edit().putString(KEY_GITHUB_MIRROR, value.trim()).apply() }

    var npmRegistry: String
        get() = prefs.getString(KEY_NPM_REGISTRY, "https://registry.npmjs.org").orEmpty()
        set(value) { prefs.edit().putString(KEY_NPM_REGISTRY, value.trim()).apply() }

    companion object {
        const val KEY_MATERIAL = "ui.material"
        const val MATERIAL_GLASS = "glass"
        const val MATERIAL_CLASSIC = "classic"
        const val KEY_GITHUB_MIRROR = "install.githubMirror"
        const val KEY_NPM_REGISTRY = "install.npmRegistry"
    }
}
