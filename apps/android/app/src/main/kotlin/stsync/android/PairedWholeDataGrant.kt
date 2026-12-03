package stsync.android

import android.content.Context
import android.system.Os
import android.system.OsConstants
import java.io.File
import java.nio.file.Path
import java.util.UUID
import org.json.JSONObject
import stsync.bridge.StsyncBridge

/**
 * Local-authority grant for a future whole-data contract. Not referenced by the
 * legacy share, manifest, staging, or daily-sync UI/transport. A grant is not
 * proof that the whole-data scan or write capabilities have been implemented.
 */
internal class PairedWholeDataGrant(private val context: Context) {
    data class ActiveScope(
        val install: File, val installIdentity: String,
        val data: File, val dataIdentity: String,
    )

    data class Grant(
        val peer: String, val mapping: String, val root: String, val scope: ActiveScope,
    )

    private val grants = context.getSharedPreferences("paired-whole-data-grants-v1", Context.MODE_PRIVATE)
    private val pairedIdentities = context.getSharedPreferences("native-pairs", Context.MODE_PRIVATE)

    /** Snapshot for an explicit local consent flow; never creates directories. */
    fun observeActiveScope(): ActiveScope {
        val instance = RuntimeStore(context, "embedded").instance()
        require(instance.managed && instance.host == "embedded")
        val install = privateDirectory(instance.installPath)
        val data = privateDirectory(instance.dataRoot)
        require(!data.first.toPath().startsWith(install.first.toPath()) &&
            !install.first.toPath().startsWith(data.first.toPath()))
        val entry = Os.lstat(File(install.first, "server.js").absolutePath)
        check(OsConstants.S_ISREG(entry.st_mode))
        return ActiveScope(install.first, install.second, data.first, data.second)
    }

    /** Must only be invoked by a locally confirmed scope chooser, never by an RPC. */
    // pairingEpoch is a local durable UUID minted on each NEW pair and retained
    // across reconnect, never derived from the key and never supplied by the wire.
    fun grantAfterLocalConsent(peer: String, certificatePin: String, pairingEpoch: String,
                               consentedScope: ActiveScope,
                               authenticatedNow: () -> Boolean): Grant = synchronized(lock) {
        require(PairedSyncDestination.validUuid(pairingEpoch))
        require(authenticatedNow() && stillPaired(peer, certificatePin))
        val current = observeActiveScope()
        require(current == consentedScope)
        val mapping = UUID.randomUUID().toString()
        val root = UUID.randomUUID().toString()
        val value = JSONObject()
            .put("kind", KIND).put("peer", peer).put("pin", certificatePin).put("pairing_epoch", pairingEpoch)
            .put("mapping", mapping).put("root", root)
            .put("install", current.install.path).put("install_identity", current.installIdentity)
            .put("data", current.data.path).put("data_identity", current.dataIdentity)
        require(authenticatedNow() && stillPaired(peer, certificatePin) && observeActiveScope() == current)
        check(grants.edit().putString(peer, value.toString()).commit())
        Grant(peer, mapping, root, current)
    }

    /** Resolves only an authentic, unchanged peer and the exact same active physical roots. */
    fun current(peer: String, certificatePin: String, pairingEpoch: String,
                authenticatedNow: () -> Boolean): Grant? = synchronized(lock) {
            if (!PairedSyncDestination.validUuid(pairingEpoch) ||
                !authenticatedNow() || !stillPaired(peer, certificatePin)) return@synchronized null
            runCatching {
                val value = JSONObject(grants.getString(peer, null) ?: return@synchronized null)
                require(value.getString("kind") == KIND && value.getString("peer") == peer &&
                    value.getString("pin") == certificatePin && value.getString("pairing_epoch") == pairingEpoch)
                val current = observeActiveScope()
                if (value.getString("install") != current.install.path ||
                    value.getString("install_identity") != current.installIdentity ||
                    value.getString("data") != current.data.path ||
                    value.getString("data_identity") != current.dataIdentity) return@synchronized null
                require(stillPaired(peer, certificatePin) && authenticatedNow())
                Grant(peer, value.getString("mapping"), value.getString("root"), current)
            }.onFailure { err ->
                android.util.Log.w("STSYNC-GRANT", "PairedWholeDataGrant.current rejected peer=${peer.take(12)}: ${err.javaClass.simpleName}: ${err.message}")
            }.getOrNull()
        }

    fun revoke(peer: String) = synchronized(lock) {
        require(hex.matches(peer))
        check(grants.edit().remove(peer).commit())
    }

    private fun stillPaired(peer: String, pin: String) =
        hex.matches(peer) && hex.matches(pin) && pairedIdentities.getString(peer, null) == pin

    private fun privateDirectory(raw: String): Pair<File, String> {
        require(raw.isNotBlank())
        val privatePath = context.filesDir.absoluteFile.toPath().normalize()
        val logical = File(raw).absoluteFile.toPath().normalize()
        require(File(raw).isAbsolute && logical != privatePath && logical.startsWith(privatePath))
        var part: Path = logical
        var identity = ""
        while (part != privatePath) {
            val stat = Os.lstat(part.toString())
            require(OsConstants.S_ISDIR(stat.st_mode))
            if (part == logical) identity = "${stat.st_dev}:${stat.st_ino}"
            part = requireNotNull(part.parent)
        }
        val real = logical.toFile().canonicalFile
        val privateReal = context.filesDir.canonicalFile
        require(real != privateReal && real.toPath().startsWith(privateReal.toPath()))
        return real to identity
    }

    companion object {
        const val KIND = "tavern.instance-data.v1"
        private val lock = Any()
        private val hex = Regex("^[0-9a-f]{64}$")

        /**
         * Logical scope path, not a deployment allowlist. An eventual service
         * still needs per-kind policy for files such as settings and groups.
         */
        fun dataRelativePath(logical: String): String? {
            if (!logical.startsWith("data/") || !StsyncBridge.nativePathAllowed(logical)) return null
            val relative = logical.removePrefix("data/")
            if (relative.isEmpty()) return null
            val segments = relative.split('/')
            if (segments.any { it.isEmpty() || it == "." || it == ".." }) return null
            return relative
        }
    }
}
