package stsync.android.ui

import android.content.Context
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import stsync.android.AppPreferences
import java.io.File
import java.net.HttpURLConnection
import java.net.URL

data class MirrorOption(
    val label: String,
    val subtitle: String,
    val url: String,
)

data class MirrorCatalog(
    val updatedAt: String,
    val githubOptions: List<MirrorOption>,
    val npmOptions: List<MirrorOption>,
)

object MirrorPresets {
    private const val CACHE_FILE = "mirrors-cache.json"

    private val REMOTE_URLS = listOf(
        "https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/main/config/mirrors.json",
        "https://cdn.jsdelivr.net/gh/Azora-Shiraho/ST-Sync@main/config/mirrors.json",
        "https://ghfast.top/https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/main/config/mirrors.json",
    )

    val DEFAULT_GITHUB_OPTIONS = listOf(
        MirrorOption("GitHub 官方源", "直接从 github.com 获取已验证版本", ""),
        MirrorOption("Gitee 镜像", "gitee.com/mirrors/sillytavern", "https://gitee.com/mirrors/sillytavern"),
        MirrorOption("GHFast 镜像加速", "ghfast.top 加速节点", "https://ghfast.top/https://github.com"),
        MirrorOption("GH-Proxy 镜像加速", "gh-proxy.com 加速节点", "https://gh-proxy.com/https://github.com"),
    )

    val DEFAULT_NPM_OPTIONS = listOf(
        MirrorOption("npm 官方源", "registry.npmjs.org", ""),
        MirrorOption("阿里云 npmmirror（推荐）", "registry.npmmirror.com", "https://registry.npmmirror.com"),
        MirrorOption("腾讯云镜像", "mirrors.cloud.tencent.com/npm/", "https://mirrors.cloud.tencent.com/npm/"),
        MirrorOption("华为云镜像", "repo.huaweicloud.com/repository/npm/", "https://repo.huaweicloud.com/repository/npm/"),
    )

    @Volatile
    private var cachedCatalog: MirrorCatalog = MirrorCatalog(
        updatedAt = "内置默认",
        githubOptions = DEFAULT_GITHUB_OPTIONS,
        npmOptions = DEFAULT_NPM_OPTIONS,
    )

    fun loadCatalog(context: Context): MirrorCatalog {
        val file = File(context.applicationContext.filesDir, CACHE_FILE)
        if (file.isFile) {
            runCatching { parseCatalog(file.readText(Charsets.UTF_8)) }.getOrNull()?.let { parsed ->
                cachedCatalog = parsed
                return parsed
            }
        }
        return cachedCatalog
    }

    fun fetchAndCacheRemote(context: Context): MirrorCatalog {
        var lastError: Throwable? = null
        for (remoteUrl in REMOTE_URLS) {
            try {
                val conn = (URL(remoteUrl).openConnection() as HttpURLConnection).apply {
                    connectTimeout = 8_000
                    readTimeout = 8_000
                    requestMethod = "GET"
                    setRequestProperty("Accept", "application/json")
                    setRequestProperty("User-Agent", "ST-Sync-Android")
                }
                try {
                    if (conn.responseCode in 200..299) {
                        val body = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                        val parsed = parseCatalog(body)
                        File(context.applicationContext.filesDir, CACHE_FILE).writeText(body, Charsets.UTF_8)
                        cachedCatalog = parsed
                        return parsed
                    }
                } finally {
                    conn.disconnect()
                }
            } catch (e: Throwable) {
                lastError = e
            }
        }
        throw IllegalStateException(
            "无法拉取最新镜像列表，请检查网络连接后重试。（${lastError?.message ?: "所有节点均不可达"}）",
        )
    }

    private fun parseCatalog(raw: String): MirrorCatalog {
        val json = JSONObject(raw.removePrefix("\uFEFF"))
        require(json.optInt("schemaVersion", -1) == 1) { "不支持的镜像清单版本" }
        val updatedAt = json.optString("updatedAt").ifBlank { "已更新" }

        val ghArr = json.optJSONArray("githubMirrors") ?: error("缺少 githubMirrors")
        val ghList = mutableListOf<MirrorOption>()
        for (i in 0 until ghArr.length()) {
            val item = ghArr.optJSONObject(i) ?: continue
            val label = item.optString("label").trim()
            val subtitle = item.optString("subtitle").trim()
            val url = item.optString("url").trim()
            if (label.isEmpty()) continue
            if (url.isNotEmpty() && !url.startsWith("http://") && !url.startsWith("https://")) continue
            ghList += MirrorOption(label = label, subtitle = subtitle, url = url)
        }
        require(ghList.isNotEmpty()) { "githubMirrors 为空" }

        val npmArr = json.optJSONArray("npmRegistries") ?: error("缺少 npmRegistries")
        val npmList = mutableListOf<MirrorOption>()
        for (i in 0 until npmArr.length()) {
            val item = npmArr.optJSONObject(i) ?: continue
            val label = item.optString("label").trim()
            val subtitle = item.optString("subtitle").trim()
            val url = item.optString("url").trim()
            if (label.isEmpty()) continue
            if (url.isNotEmpty() && !url.startsWith("http://") && !url.startsWith("https://")) continue
            npmList += MirrorOption(label = label, subtitle = subtitle, url = url)
        }
        require(npmList.isNotEmpty()) { "npmRegistries 为空" }

        return MirrorCatalog(updatedAt = updatedAt, githubOptions = ghList, npmOptions = npmList)
    }

    fun githubLabel(url: String): String {
        val clean = url.trim().trimEnd('/')
        val match = cachedCatalog.githubOptions.firstOrNull { it.url.trimEnd('/').equals(clean, ignoreCase = true) }
        return match?.label ?: if (clean.isEmpty()) "GitHub 官方源" else clean
    }

    fun npmLabel(url: String): String {
        val clean = url.trim().trimEnd('/')
        val match = cachedCatalog.npmOptions.firstOrNull { it.url.trimEnd('/').equals(clean, ignoreCase = true) }
        return match?.label ?: if (clean.isEmpty()) "npm 官方源" else clean
    }

    fun summary(githubUrl: String, npmUrl: String): String =
        "${githubLabel(githubUrl)}  ${npmLabel(npmUrl)}"
}

@Composable
fun NetworkSettingsPage(
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val preferences = remember(context) { AppPreferences(context.applicationContext) }

    var catalog by remember { mutableStateOf(MirrorPresets.loadCatalog(context)) }
    var refreshing by remember { mutableStateOf(false) }
    var notice by remember { mutableStateOf("") }

    var selectedGithub by remember { mutableStateOf(preferences.githubMirror.trim()) }
    var githubCustomMode by remember(catalog) {
        val cur = preferences.githubMirror.trim()
        mutableStateOf(
            cur.isNotEmpty() && catalog.githubOptions.none {
                it.url.trimEnd('/').equals(cur.trimEnd('/'), ignoreCase = true)
            },
        )
    }
    var githubCustomInput by remember { mutableStateOf(if (githubCustomMode) selectedGithub else "") }

    var selectedNpm by remember { mutableStateOf(preferences.npmRegistry.trim()) }
    var npmCustomMode by remember(catalog) {
        val cur = preferences.npmRegistry.trim()
        mutableStateOf(
            cur.isNotEmpty() && catalog.npmOptions.none {
                it.url.trimEnd('/').equals(cur.trimEnd('/'), ignoreCase = true)
            },
        )
    }
    var npmCustomInput by remember { mutableStateOf(if (npmCustomMode) selectedNpm else "") }

    GlassScaffold(
        title = "网络与镜像设置",
        onBack = onBack,
        actions = {
            GlassTextButton(
                text = if (refreshing) "更新中…" else "更新列表",
                enabled = !refreshing,
                onClick = {
                    refreshing = true
                    notice = ""
                    scope.launch {
                        val result = runCatching {
                            withContext(Dispatchers.IO) {
                                MirrorPresets.fetchAndCacheRemote(context.applicationContext)
                            }
                        }
                        refreshing = false
                        result.onSuccess { updated ->
                            catalog = updated
                            notice = "已从在线清单更新镜像列表（版本 ${updated.updatedAt}）。"
                        }.onFailure { err ->
                            notice = err.message ?: "更新镜像列表失败，请稍后重试。"
                        }
                    }
                },
            )
        },
    ) {
        if (notice.isNotBlank()) {
            SetupNotice("提示", notice, onDismiss = { notice = "" })
        }

        SectionHeader("酒馆源码源（清单：${catalog.updatedAt}）")
        ListGroup {
            catalog.githubOptions.forEachIndexed { index, option ->
                if (index > 0) RowDivider()
                val isSelected = !githubCustomMode &&
                    selectedGithub.trimEnd('/').equals(option.url.trimEnd('/'), ignoreCase = true)
                ListRow(
                    title = option.label,
                    subtitle = option.subtitle,
                    onClick = {
                        githubCustomMode = false
                        selectedGithub = option.url
                        preferences.githubMirror = option.url
                    },
                    trailing = {
                        RadioButton(
                            selected = isSelected,
                            onClick = {
                                githubCustomMode = false
                                selectedGithub = option.url
                                preferences.githubMirror = option.url
                            },
                        )
                    },
                )
            }
            RowDivider()
            ListRow(
                title = "自定义源码镜像",
                subtitle = if (githubCustomMode && githubCustomInput.isNotBlank()) githubCustomInput else "填写自定义 GitHub 镜像或仓库前缀",
                onClick = { githubCustomMode = true },
                trailing = {
                    RadioButton(
                        selected = githubCustomMode,
                        onClick = { githubCustomMode = true },
                    )
                },
            )
            if (githubCustomMode) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 16.dp, vertical = 10.dp),
                ) {
                    OutlinedTextField(
                        value = githubCustomInput,
                        onValueChange = {
                            githubCustomInput = it
                            preferences.githubMirror = it.trim()
                            selectedGithub = it.trim()
                        },
                        label = { Text("自定义源码镜像地址") },
                        placeholder = { Text("https://...") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
        }

        SectionHeader("依赖镜像源（npm）")
        ListGroup {
            catalog.npmOptions.forEachIndexed { index, option ->
                if (index > 0) RowDivider()
                val isSelected = !npmCustomMode &&
                    selectedNpm.trimEnd('/').equals(option.url.trimEnd('/'), ignoreCase = true)
                ListRow(
                    title = option.label,
                    subtitle = option.subtitle,
                    onClick = {
                        npmCustomMode = false
                        selectedNpm = option.url
                        preferences.npmRegistry = option.url
                    },
                    trailing = {
                        RadioButton(
                            selected = isSelected,
                            onClick = {
                                npmCustomMode = false
                                selectedNpm = option.url
                                preferences.npmRegistry = option.url
                            },
                        )
                    },
                )
            }
            RowDivider()
            ListRow(
                title = "自定义 npm 镜像",
                subtitle = if (npmCustomMode && npmCustomInput.isNotBlank()) npmCustomInput else "填写自定义 npm registry 地址",
                onClick = { npmCustomMode = true },
                trailing = {
                    RadioButton(
                        selected = npmCustomMode,
                        onClick = { npmCustomMode = true },
                    )
                },
            )
            if (npmCustomMode) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 16.dp, vertical = 10.dp),
                ) {
                    OutlinedTextField(
                        value = npmCustomInput,
                        onValueChange = {
                            npmCustomInput = it
                            preferences.npmRegistry = it.trim()
                            selectedNpm = it.trim()
                        },
                        label = { Text("自定义 npm 镜像地址") },
                        placeholder = { Text("https://registry.npmmirror.com") },
                        singleLine = true,
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
            }
        }

        Spacer(Modifier.height(12.dp))
    }
}
