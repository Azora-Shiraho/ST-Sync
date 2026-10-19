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

    companion object {
        const val KEY_MATERIAL = "ui.material"
        const val MATERIAL_GLASS = "glass"
        const val MATERIAL_CLASSIC = "classic"
    }
}
