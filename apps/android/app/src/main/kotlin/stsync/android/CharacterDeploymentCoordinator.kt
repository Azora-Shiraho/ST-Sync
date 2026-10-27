package stsync.android

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** Routes a verified receive task through the selected isolated Tavern host. */
class CharacterDeploymentCoordinator(context: Context, private val host: String) {
    private val app = context.applicationContext
    private val embedded = CharacterDeployment(app)

    data class DeploymentResult(val attempt: String, val reloaded: Boolean)

    init { require(host == "embedded" || host == "termux") }

    suspend fun preview(
        taskId: String,
        name: String? = null,
        settingsResolutions: Map<String, String> = emptyMap(),
        cancelled: () -> Boolean = { false },
    ): CharacterDeployment.Preview {
        if (host == "embedded") return withContext(Dispatchers.IO) {
            embedded.preview(taskId, name, settingsResolutions)
        }
        val record = NativeInbox(app).verifiedContent(taskId).first
        val recordPath = requireNotNull(TavernMaterial.normalize(record.path))
        val sourceParts = recordPath.split('/')
        require(recordPath.endsWith(".png", true) &&
            (sourceParts.size == 1 || (sourceParts.size == 2 && sourceParts.first().equals("characters", true)))) {
            "Termux 当前仅支持角色卡写入；其他资料保留在暂存区。"
        }
        val requested = name?.let { requireNotNull(TavernMaterial.normalize(it)) } ?: sourceParts.last()
        val targetParts = requested.split('/')
        require(requested.endsWith(".png", true) &&
            (targetParts.size == 1 || (targetParts.size == 2 && targetParts.first().equals("characters", true)))) {
            "Termux 当前仅支持角色卡写入；其他资料保留在暂存区。"
        }
        return TermuxProxyClient.previewCharacter(app, taskId, targetParts.last(), cancelled)
    }

    suspend fun previewFork(taskId: String, relativePath: String): CharacterDeployment.Preview {
        require(TavernMaterial.canFork(relativePath)) { "此资料类型暂不支持保留副本。" }
        if (host == "embedded") return withContext(Dispatchers.IO) { embedded.previewFork(taskId, relativePath) }
        for (index in 2..4097) {
            val candidate = TavernMaterial.forkPath(relativePath, index)
            val candidatePreview = preview(taskId, candidate)
            if (candidatePreview.targetDigest == null) return candidatePreview
        }
        error("资料目录已存在过多副本，请先整理目录后重试。")
    }

    suspend fun deploy(
        preview: CharacterDeployment.Preview,
        savedAndClosed: Boolean,
        overwrite: Boolean,
        openBrowser: Boolean = true,
        cancelled: () -> Boolean,
    ): DeploymentResult {
        require(preview.host == host)
        require(host == "embedded" || preview.kind == TavernMaterialKind.CHARACTER) {
            "Termux 当前仅支持角色卡写入；其他资料保留在暂存区。"
        }
        val store = RuntimeStore(app, host)
        store.operation("tavern.pause", "running", preview.taskId, "等待保存确认后暂停酒馆。")
        try {
            if (host == "embedded") withContext(Dispatchers.IO) { EmbeddedHost.pauseForDeployment(app) }
            else TermuxProxyClient.pauseForDeployment(app)
            store.operation("tavern.pause", "succeeded", preview.taskId, "酒馆已暂停，正在写入资料。")
        } catch (error: Exception) {
            store.operation("tavern.pause", "failed", preview.taskId, error.message.orEmpty().take(600))
            throw error
        }
        store.operation("material.write", "running", preview.taskId, "正在核对目标并准备资料写入。")
        val attempt = try {
            val result = if (host == "embedded") withContext(Dispatchers.IO) {
                embedded.deploy(preview, savedAndClosed, overwrite, cancelled)
            } else TermuxProxyClient.deployCharacter(app, preview, savedAndClosed, overwrite, cancelled)
            store.operation("material.write", "succeeded", preview.taskId, "资料已写入并复验。")
            result
        } catch (error: Exception) {
            val state = if (cancelled() || error.message.orEmpty().contains("取消")) "cancelled" else "failed"
            store.operation("material.write", state, preview.taskId, error.message.orEmpty().take(600))
            throw error
        }
        val reloaded = runCatching { withContext(Dispatchers.IO) {
            if (host == "embedded") EmbeddedHost.reloadAfterDeployment(app, openBrowser)
            else check(TermuxProxyClient.reloadAfterDeployment(app)) { "酒馆启动未完成" }
        } }
            .onFailure { store.operation("tavern.reload", "failed", preview.taskId, it.message.orEmpty().take(600)) }
            .isSuccess
        if (reloaded) store.operation("tavern.reload", "succeeded", preview.taskId, "酒馆已在新页面重新加载。")
        return DeploymentResult(attempt, reloaded)
    }

    suspend fun verified(taskId: String): Boolean = if (host == "embedded") {
        withContext(Dispatchers.IO) { embedded.verified(taskId) }
    } else TermuxProxyClient.characterVerified(app, taskId)

    suspend fun recover(taskId: String, savedAndClosed: Boolean): String {
        val store = RuntimeStore(app, host)
        store.operation("material.recover", "running", taskId, "正在核对资料写入事务。")
        return try {
            val result = if (host == "embedded") withContext(Dispatchers.IO) {
                embedded.recover(taskId, savedAndClosed)
            } else TermuxProxyClient.recoverCharacter(app, taskId, savedAndClosed)
            store.operation("material.recover", "succeeded", taskId, if (result.startsWith("restored:")) "原资料已核对并保留。" else "写入结果已复验。")
            result
        } catch (error: Exception) {
            store.operation("material.recover", "failed", taskId, error.message.orEmpty().take(600))
            throw error
        }
    }

    suspend fun cancel(taskId: String): Boolean = if (host == "termux") {
        TermuxProxyClient.cancelCharacter(app, taskId)
    } else false
}
