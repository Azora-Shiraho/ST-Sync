package stsync.android.ui

import android.content.Context
import androidx.activity.compose.BackHandler
import androidx.compose.animation.AnimatedContent
import androidx.compose.animation.core.tween
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.animation.scaleIn
import androidx.compose.animation.scaleOut
import androidx.compose.animation.togetherWith
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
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
        "https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/develop/config/mirrors.json",
        "https://cdn.jsdelivr.net/gh/Azora-Shiraho/ST-Sync@main/config/mirrors.json",
        "https://cdn.jsdelivr.net/gh/Azora-Shiraho/ST-Sync@develop/config/mirrors.json",
        "https://ghfast.top/https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/main/config/mirrors.json",
        "https://ghfast.top/https://raw.githubusercontent.com/Azora-Shiraho/ST-Sync/develop/config/mirrors.json",
    )

    val DEFAULT_GITHUB_OPTIONS = listOf(
        MirrorOption("GitHub 官方源", "github.com", ""),
        MirrorOption("Gitee 镜像", "gitee.com/mirrors/sillytavern", "https://gitee.com/mirrors/sillytavern"),
        MirrorOption("GHFast 镜像加速", "ghfast.top", "https://ghfast.top/https://github.com"),
        MirrorOption("GH-Proxy 镜像加速", "gh-proxy.com", "https://gh-proxy.com/https://github.com"),
    )

    val DEFAULT_NPM_OPTIONS = listOf(
        MirrorOption("npm 官方源", "registry.npmjs.org", ""),
        MirrorOption("阿里云 npmmirror", "registry.npmmirror.com", "https://registry.npmmirror.com"),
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
        return match?.label ?: if (clean.isEmpty()) "GitHub 官方源" else "自定义"
    }

    fun npmLabel(url: String): String {
        val clean = url.trim().trimEnd('/')
        val match = cachedCatalog.npmOptions.firstOrNull { it.url.trimEnd('/').equals(clean, ignoreCase = true) }
        return match?.label ?: if (clean.isEmpty()) "npm 官方源" else "自定义"
    }

    fun summary(githubUrl: String, npmUrl: String): String =
        "${githubLabel(githubUrl)}  ${npmLabel(npmUrl)}"
}

private enum class MirrorRefreshState { Idle, Loading, Success, Error }

private enum class NetworkSubPage { Overview, GithubPicker, NpmPicker }

@Composable
fun NetworkSettingsPage(
    onBack: () -> Unit,
) {
    val context = LocalContext.current
    val palette = LocalGlassPalette.current
    val scope = rememberCoroutineScope()
    val preferences = remember(context) { AppPreferences(context.applicationContext) }

    var subPage by remember { mutableStateOf(NetworkSubPage.Overview) }
    var catalog by remember { mutableStateOf(MirrorPresets.loadCatalog(context)) }
    var refreshState by remember { mutableStateOf(MirrorRefreshState.Idle) }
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

    BackHandler(enabled = subPage != NetworkSubPage.Overview) {
        subPage = NetworkSubPage.Overview
    }

    fun triggerRefresh() {
        if (refreshState == MirrorRefreshState.Loading) return
        refreshState = MirrorRefreshState.Loading
        notice = ""
        scope.launch {
            val result = runCatching {
                withContext(Dispatchers.IO) {
                    MirrorPresets.fetchAndCacheRemote(context.applicationContext)
                }
            }
            result.onSuccess { updated ->
                catalog = updated
                refreshState = MirrorRefreshState.Success
                delay(1800)
                if (refreshState == MirrorRefreshState.Success) {
                    refreshState = MirrorRefreshState.Idle
                }
            }.onFailure { err ->
                refreshState = MirrorRefreshState.Error
                notice = err.message ?: "更新镜像列表失败，请稍后重试。"
                delay(2000)
                if (refreshState == MirrorRefreshState.Error) {
                    refreshState = MirrorRefreshState.Idle
                }
            }
        }
    }

    when (subPage) {
        NetworkSubPage.Overview -> {
            GlassScaffold(
                title = "网络与镜像设置",
                onBack = onBack,
                actions = {
                    MirrorRefreshActionButton(
                        state = refreshState,
                        onClick = ::triggerRefresh,
                    )
                },
            ) {
                if (notice.isNotBlank()) {
                    SetupNotice("提示", notice, onDismiss = { notice = "" })
                }

                SectionHeader("镜像源")
                ListGroup {
                    ListRow(
                        title = "酒馆源码源",
                        onClick = { subPage = NetworkSubPage.GithubPicker },
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                Text(
                                    text = MirrorPresets.githubLabel(selectedGithub),
                                    style = MaterialTheme.typography.bodyMedium,
                                    color = palette.textSecondary,
                                )
                                TrailingChevron()
                            }
                        },
                    )
                    RowDivider()
                    ListRow(
                        title = "依赖镜像源",
                        onClick = { subPage = NetworkSubPage.NpmPicker },
                        trailing = {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                Text(
                                    text = MirrorPresets.npmLabel(selectedNpm),
                                    style = MaterialTheme.typography.bodyMedium,
                                    color = palette.textSecondary,
                                )
                                TrailingChevron()
                            }
                        },
                    )
                }

                SectionHeader("镜像清单")
                ListGroup {
                    ListRow(
                        title = "清单版本",
                        trailing = {
                            Text(
                                text = catalog.updatedAt,
                                style = MaterialTheme.typography.bodyMedium,
                                color = palette.textSecondary,
                            )
                        },
                    )
                }
                Spacer(Modifier.height(12.dp))
            }
        }

        NetworkSubPage.GithubPicker -> {
            GlassScaffold(
                title = "酒馆源码源",
                onBack = { subPage = NetworkSubPage.Overview },
            ) {
                ListGroup {
                    catalog.githubOptions.forEachIndexed { index, option ->
                        if (index > 0) RowDivider()
                        val isSelected = !githubCustomMode &&
                            selectedGithub.trimEnd('/').equals(option.url.trimEnd('/'), ignoreCase = true)
                        ListRow(
                            title = option.label,
                            subtitle = option.subtitle.ifBlank { null },
                            onClick = {
                                githubCustomMode = false
                                selectedGithub = option.url
                                preferences.githubMirror = option.url
                            },
                            trailing = if (isSelected) ({
                                SharedIcon(SharedIconId.Check, palette.accent, size = 18.dp)
                            }) else null,
                        )
                    }
                    RowDivider()
                    ListRow(
                        title = "自定义地址",
                        subtitle = if (githubCustomMode && githubCustomInput.isNotBlank()) githubCustomInput else null,
                        onClick = { githubCustomMode = true },
                        trailing = if (githubCustomMode) ({
                            SharedIcon(SharedIconId.Check, palette.accent, size = 18.dp)
                        }) else null,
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
                Spacer(Modifier.height(12.dp))
            }
        }

        NetworkSubPage.NpmPicker -> {
            GlassScaffold(
                title = "依赖镜像源",
                onBack = { subPage = NetworkSubPage.Overview },
            ) {
                ListGroup {
                    catalog.npmOptions.forEachIndexed { index, option ->
                        if (index > 0) RowDivider()
                        val isSelected = !npmCustomMode &&
                            selectedNpm.trimEnd('/').equals(option.url.trimEnd('/'), ignoreCase = true)
                        ListRow(
                            title = option.label,
                            subtitle = option.subtitle.ifBlank { null },
                            onClick = {
                                npmCustomMode = false
                                selectedNpm = option.url
                                preferences.npmRegistry = option.url
                            },
                            trailing = if (isSelected) ({
                                SharedIcon(SharedIconId.Check, palette.accent, size = 18.dp)
                            }) else null,
                        )
                    }
                    RowDivider()
                    ListRow(
                        title = "自定义地址",
                        subtitle = if (npmCustomMode && npmCustomInput.isNotBlank()) npmCustomInput else null,
                        onClick = { npmCustomMode = true },
                        trailing = if (npmCustomMode) ({
                            SharedIcon(SharedIconId.Check, palette.accent, size = 18.dp)
                        }) else null,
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
    }
}

@Composable
private fun MirrorRefreshActionButton(
    state: MirrorRefreshState,
    onClick: () -> Unit,
) {
    val palette = LocalGlassPalette.current
    Row(
        modifier = Modifier
            .clip(RoundedCornerShape(10.dp))
            .clickable(enabled = state != MirrorRefreshState.Loading, onClick = onClick)
            .padding(horizontal = 10.dp, vertical = 6.dp),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.spacedBy(6.dp),
    ) {
        AnimatedContent(
            targetState = state,
            transitionSpec = {
                (fadeIn(tween(180)) + scaleIn(tween(180), initialScale = 0.72f)) togetherWith
                    (fadeOut(tween(140)) + scaleOut(tween(140), targetScale = 0.72f))
            },
            label = "mirror-refresh-icon",
        ) { current ->
            when (current) {
                MirrorRefreshState.Idle -> SharedIcon(SharedIconId.Refresh, palette.accent, size = 16.dp)
                MirrorRefreshState.Loading -> CircularProgressIndicator(
                    modifier = Modifier.size(16.dp),
                    strokeWidth = 2.dp,
                    color = palette.accent,
                )
                MirrorRefreshState.Success -> SharedIcon(SharedIconId.Check, palette.success, size = 16.dp)
                MirrorRefreshState.Error -> SharedIcon(SharedIconId.Alert, palette.danger, size = 16.dp)
            }
        }
        val actionColor = when (state) {
            MirrorRefreshState.Success -> palette.success
            MirrorRefreshState.Error -> palette.danger
            else -> palette.accent
        }
        val actionText = when (state) {
            MirrorRefreshState.Idle -> "更新列表"
            MirrorRefreshState.Loading -> "更新中"
            MirrorRefreshState.Success -> "已更新"
            MirrorRefreshState.Error -> "失败"
        }
        Text(
            text = actionText,
            style = MaterialTheme.typography.labelLarge,
            color = actionColor,
        )
    }
}
