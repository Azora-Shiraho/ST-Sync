package stsync.android

import android.content.Context

// Durable user preferences kept apart from pairing and task records.
class AppPreferences(context: Context) {
    private val prefs = context.getSharedPreferences("stsync-preferences", Context.MODE_PRIVATE)

    // Liquid glass is the shipped default; users can switch back to classic
    // solid anytime. An explicit user choice always wins.
    var material: String
        get() = prefs.getString(KEY_MATERIAL, MATERIAL_GLASS) ?: MATERIAL_GLASS
        set(value) {
            prefs.edit().putString(KEY_MATERIAL, value).apply()
        }

    var colorPreset: String
        get() = prefs.getString(KEY_COLOR_PRESET, PRESET_DEFAULT) ?: PRESET_DEFAULT
        set(value) {
            prefs.edit().putString(KEY_COLOR_PRESET, value).apply()
        }

    var themeMode: String
        get() = prefs.getString(KEY_THEME_MODE, THEME_SYSTEM) ?: THEME_SYSTEM
        set(value) {
            prefs.edit().putString(KEY_THEME_MODE, value).apply()
        }

    var developerModeEnabled: Boolean
        get() = prefs.getBoolean(KEY_DEVELOPER_MODE, false)
        set(value) {
            prefs.edit().putBoolean(KEY_DEVELOPER_MODE, value).apply()
        }

    var strictLanOnly: Boolean
        get() = prefs.getBoolean(KEY_STRICT_LAN_ONLY, true)
        set(value) {
            prefs.edit().putBoolean(KEY_STRICT_LAN_ONLY, value).apply()
        }

    // Host-only setting: when this device acts as sync host, include caches & hidden files.
    var fullUnfilteredSync: Boolean
        get() = prefs.getBoolean(KEY_FULL_UNFILTERED_SYNC, false)
        set(value) {
            prefs.edit().putBoolean(KEY_FULL_UNFILTERED_SYNC, value).apply()
        }

    var githubMirror: String
        get() = prefs.getString(KEY_GITHUB_MIRROR, "").orEmpty()
        set(value) { prefs.edit().putString(KEY_GITHUB_MIRROR, value.trim()).apply() }

    var npmRegistry: String
        get() = prefs.getString(KEY_NPM_REGISTRY, "https://registry.npmjs.org").orEmpty()
        set(value) { prefs.edit().putString(KEY_NPM_REGISTRY, value.trim()).apply() }

    var runtimeMode: String
        get() = prefs.getString(KEY_RUNTIME_MODE, RUNTIME_EMBEDDED) ?: RUNTIME_EMBEDDED
        set(value) {
            prefs.edit().putString(KEY_RUNTIME_MODE, value).apply()
        }

    // 0 means automatic (based on device available storage); positive value is cap in GiB.
    var bootstrapMaxGb: Int
        get() = prefs.getInt(KEY_BOOTSTRAP_MAX_GB, 0).coerceIn(0, 64)
        set(value) {
            prefs.edit().putInt(KEY_BOOTSTRAP_MAX_GB, value.coerceIn(0, 64)).apply()
        }

    var loggingEnabled: Boolean
        get() = prefs.getBoolean(KEY_LOGGING_ENABLED, true)
        set(value) {
            prefs.edit().putBoolean(KEY_LOGGING_ENABLED, value).apply()
        }

    var logLevel: String
        get() = prefs.getString(KEY_LOG_LEVEL, LOG_LEVEL_ERROR) ?: LOG_LEVEL_ERROR
        set(value) {
            val normalized = when (value.uppercase()) {
                LOG_LEVEL_INFO, LOG_LEVEL_WARNING, LOG_LEVEL_ERROR -> value.uppercase()
                else -> LOG_LEVEL_ERROR
            }
            prefs.edit().putString(KEY_LOG_LEVEL, normalized).apply()
        }

    var onboardingCompleted: Boolean
        get() = prefs.getBoolean(KEY_ONBOARDING_COMPLETED, false)
        set(value) {
            prefs.edit().putBoolean(KEY_ONBOARDING_COMPLETED, value).apply()
        }

    companion object {
        const val KEY_MATERIAL = "ui.material"
        const val MATERIAL_GLASS = "glass"
        const val MATERIAL_CLASSIC = "classic"
        const val KEY_COLOR_PRESET = "ui.colorPreset"
        const val PRESET_DEFAULT = "default"
        const val PRESET_INDIGO = "indigo"
        const val PRESET_SAGE = "sage"
        const val PRESET_CLAUDE_CODE = "claude-code"
        const val PRESET_GRAPHITE = "graphite"
        const val KEY_THEME_MODE = "ui.themeMode"
        const val THEME_SYSTEM = "system"
        const val THEME_LIGHT = "light"
        const val THEME_DARK = "dark"
        const val KEY_DEVELOPER_MODE = "dev.enabled"
        const val KEY_STRICT_LAN_ONLY = "dev.strictLanOnly"
        const val KEY_FULL_UNFILTERED_SYNC = "sync.fullUnfilteredSync"
        const val KEY_GITHUB_MIRROR = "install.githubMirror"
        const val KEY_NPM_REGISTRY = "install.npmRegistry"
        const val KEY_RUNTIME_MODE = "runtime.mode"
        const val RUNTIME_EMBEDDED = "embedded"
        const val RUNTIME_TERMUX = "termux"
        const val RUNTIME_SHIZUKU = "shizuku"
        const val RUNTIME_ROOT = "root"
        const val KEY_BOOTSTRAP_MAX_GB = "transfer.bootstrapMaxGb"
        const val KEY_LOGGING_ENABLED = "logging.enabled"
        const val KEY_LOG_LEVEL = "logging.level"
        const val LOG_LEVEL_INFO = "INFO"
        const val LOG_LEVEL_WARNING = "WARNING"
        const val LOG_LEVEL_ERROR = "ERROR"
        const val KEY_ONBOARDING_COMPLETED = "onboarding.completed"
    }
}
