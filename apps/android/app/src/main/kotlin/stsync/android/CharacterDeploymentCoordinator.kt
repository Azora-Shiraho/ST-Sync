package stsync.android

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext

/** Routes a verified receive task through the selected isolated Tavern host. */
class CharacterDeploymentCoordinator(context: Context, private val host: String) {
    private val app = context.applicationContext
    private val embedded = CharacterDeployment(app)

    init { require(host == "embedded" || host == "termux") }

    suspend fun preview(taskId: String, name: String? = null, cancelled: () -> Boolean = { false }): CharacterDeployment.Preview =
        if (host == "embedded") withContext(Dispatchers.IO) { embedded.preview(taskId, name) }
        else TermuxProxyClient.previewCharacter(app, taskId, name, cancelled)

    suspend fun deploy(
        preview: CharacterDeployment.Preview,
        savedAndClosed: Boolean,
        overwrite: Boolean,
        cancelled: () -> Boolean,
    ): String {
        require(preview.host == host)
        val store = RuntimeStore(app, host)
        store.operation("character.write", "running", preview.taskId, "正在核对目标并准备角色卡写入。")
        return try {
            val result = if (host == "embedded") withContext(Dispatchers.IO) {
                embedded.deploy(preview, savedAndClosed, overwrite, cancelled)
            } else TermuxProxyClient.deployCharacter(app, preview, savedAndClosed, overwrite, cancelled)
            store.operation("character.write", "succeeded", preview.taskId, "角色卡已写入并复验。")
            result
        } catch (error: Exception) {
            val state = if (cancelled() || error.message.orEmpty().contains("取消")) "cancelled" else "failed"
            store.operation("character.write", state, preview.taskId, error.message.orEmpty().take(600))
            throw error
        }
    }

    suspend fun verified(taskId: String): Boolean = if (host == "embedded") {
        withContext(Dispatchers.IO) { embedded.verified(taskId) }
    } else TermuxProxyClient.characterVerified(app, taskId)

    suspend fun recover(taskId: String, savedAndClosed: Boolean): String {
        val store = RuntimeStore(app, host)
        store.operation("character.recover", "running", taskId, "正在核对角色写入事务。")
        return try {
            val result = if (host == "embedded") withContext(Dispatchers.IO) {
                embedded.recover(taskId, savedAndClosed)
            } else TermuxProxyClient.recoverCharacter(app, taskId, savedAndClosed)
            store.operation("character.recover", "succeeded", taskId, if (result.startsWith("restored:")) "原资料已核对并保留。" else "写入结果已复验。")
            result
        } catch (error: Exception) {
            store.operation("character.recover", "failed", taskId, error.message.orEmpty().take(600))
            throw error
        }
    }

    suspend fun cancel(taskId: String): Boolean = if (host == "termux") {
        TermuxProxyClient.cancelCharacter(app, taskId)
    } else false
}
