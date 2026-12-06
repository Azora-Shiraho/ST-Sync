package stsync.android.ui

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
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import stsync.android.AppPreferences

data class MirrorOption(
    val label: String,
    val subtitle: String,
    val url: String,
)

object MirrorPresets {
    val GITHUB_OPTIONS = listOf(
        MirrorOption("GitHub 官方源", "直接从 github.com 获取已验证版本", ""),
        MirrorOption("Gitee 镜像", "gitee.com/mirrors/sillytavern", "https://gitee.com/mirrors/sillytavern"),
        MirrorOption("GHFast 镜像加速", "ghfast.top 加速节点", "https://ghfast.top/https://github.com"),
        MirrorOption("GH-Proxy 镜像加速", "gh-proxy.com 加速节点", "https://gh-proxy.com/https://github.com"),
    )

    val NPM_OPTIONS = listOf(
        MirrorOption("npm 官方源", "registry.npmjs.org", ""),
        MirrorOption("阿里云 npmmirror（推荐）", "registry.npmmirror.com", "https://registry.npmmirror.com"),
        MirrorOption("腾讯云镜像", "mirrors.cloud.tencent.com/npm/", "https://mirrors.cloud.tencent.com/npm/"),
        MirrorOption("华为云镜像", "repo.huaweicloud.com/repository/npm/", "https://repo.huaweicloud.com/repository/npm/"),
    )

    fun githubLabel(url: String): String {
        val clean = url.trim().trimEnd('/')
        val match = GITHUB_OPTIONS.firstOrNull { it.url.trimEnd('/').equals(clean, ignoreCase = true) }
        return match?.label ?: if (clean.isEmpty()) "GitHub 官方源" else clean
    }

    fun npmLabel(url: String): String {
        val clean = url.trim().trimEnd('/')
        val match = NPM_OPTIONS.firstOrNull { it.url.trimEnd('/').equals(clean, ignoreCase = true) }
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
    val preferences = remember(context) { AppPreferences(context.applicationContext) }

    val initialGithub = remember { preferences.githubMirror.trim() }
    val initialNpm = remember { preferences.npmRegistry.trim() }

    val initialGithubIsCustom = remember(initialGithub) {
        initialGithub.isNotEmpty() && MirrorPresets.GITHUB_OPTIONS.none {
            it.url.trimEnd('/').equals(initialGithub.trimEnd('/'), ignoreCase = true)
        }
    }
    val initialNpmIsCustom = remember(initialNpm) {
        initialNpm.isNotEmpty() && MirrorPresets.NPM_OPTIONS.none {
            it.url.trimEnd('/').equals(initialNpm.trimEnd('/'), ignoreCase = true)
        }
    }

    var selectedGithub by remember { mutableStateOf(initialGithub) }
    var githubCustomMode by remember { mutableStateOf(initialGithubIsCustom) }
    var githubCustomInput by remember { mutableStateOf(if (initialGithubIsCustom) initialGithub else "") }

    var selectedNpm by remember { mutableStateOf(initialNpm) }
    var npmCustomMode by remember { mutableStateOf(initialNpmIsCustom) }
    var npmCustomInput by remember { mutableStateOf(if (initialNpmIsCustom) initialNpm else "") }

    var savedNotice by remember { mutableStateOf("") }

    GlassScaffold(title = "网络与镜像设置", onBack = onBack) {
        SectionHeader("酒馆源码源")
        ListGroup {
            MirrorPresets.GITHUB_OPTIONS.forEachIndexed { index, option ->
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
                        savedNotice = ""
                    },
                    trailing = {
                        RadioButton(
                            selected = isSelected,
                            onClick = {
                                githubCustomMode = false
                                selectedGithub = option.url
                                preferences.githubMirror = option.url
                                savedNotice = ""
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
            MirrorPresets.NPM_OPTIONS.forEachIndexed { index, option ->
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
                        savedNotice = ""
                    },
                    trailing = {
                        RadioButton(
                            selected = isSelected,
                            onClick = {
                                npmCustomMode = false
                                selectedNpm = option.url
                                preferences.npmRegistry = option.url
                                savedNotice = ""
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

        if (savedNotice.isNotBlank()) {
            SetupNotice("提示", savedNotice, onDismiss = { savedNotice = "" })
        }
        Spacer(Modifier.height(12.dp))
    }
}
