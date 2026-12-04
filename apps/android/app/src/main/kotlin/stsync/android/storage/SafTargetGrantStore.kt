package stsync.android.storage

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.DocumentsContract
import org.json.JSONObject
import stsync.android.NoMediaGuard
import java.util.UUID

data class SafTargetGrant(val identity: String, val treeUri: String, val displayName: String)

/** Stores only user-selected target grants. Does not activate a runtime or derive filesystem paths. */
class SafTargetGrantStore(private val context: Context) {
    private val prefs = context.getSharedPreferences("storage-target-grants", Context.MODE_PRIVATE)
    private val resolver get() = context.contentResolver

    fun rememberSelection(uri: Uri, returnedFlags: Int): SafTargetGrant = synchronized(monitor) {
        require(uri.scheme == "content" && DocumentsContract.isTreeUri(uri))
        val modes = Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION
        if (returnedFlags and modes != modes) reject(StorageFailure.READ_ONLY, "Select a directory with read and write access")
        if (returnedFlags and Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION == 0) {
            reject(StorageFailure.PERMISSION_LOST, "The provider did not offer persistent directory access")
        }
        rejectRestrictedLocation(uri)
        try { resolver.takePersistableUriPermission(uri, modes) }
        catch (error: SecurityException) {
            throw StorageTargetException(StorageFailure.PERMISSION_LOST, "Persistent directory authorization failed").also { it.initCause(error) }
        }
        val proposed = SafTargetGrant(UUID.randomUUID().toString(), uri.toString(), inspectDirectory(uri))
        requirePersistentPermission(uri)
        NoMediaGuard.ensureInSafTree(context, uri)
        val encoded = JSONObject().put("schema", 1).put("identity", proposed.identity)
            .put("treeUri", proposed.treeUri).put("displayName", proposed.displayName).toString()
        check(prefs.edit().putString(proposed.identity, encoded).commit())
        proposed
    }

    fun get(identity: String): SafTargetGrant? = synchronized(monitor) {
        val raw = prefs.getString(identity, null) ?: return@synchronized null
        val json = JSONObject(raw)
        require(json.getInt("schema") == 1 && json.getString("identity") == identity)
        SafTargetGrant(identity, json.getString("treeUri"), json.getString("displayName"))
    }

    fun validate(grant: SafTargetGrant) {
        require(get(grant.identity) == grant) { "The storage target record changed" }
        val uri = Uri.parse(grant.treeUri)
        rejectRestrictedLocation(uri)
        requirePersistentPermission(uri)
        inspectDirectory(uri)
    }

    private fun requirePersistentPermission(uri: Uri) {
        val permission = resolver.persistedUriPermissions.firstOrNull { it.uri == uri }
        if (permission == null || !permission.isReadPermission) reject(StorageFailure.PERMISSION_LOST, "Directory authorization was revoked; choose the directory again")
        if (!permission.isWritePermission) reject(StorageFailure.READ_ONLY, "Directory write authorization was revoked")
    }

    private fun inspectDirectory(tree: Uri): String {
        val document = DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree))
        val fields = arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_FLAGS)
        try {
            resolver.query(document, fields, null, null, null)?.use { cursor ->
                if (!cursor.moveToFirst()) reject(StorageFailure.TARGET_UNAVAILABLE, "Selected directory no longer exists")
                if (cursor.getString(1) != DocumentsContract.Document.MIME_TYPE_DIR) reject(StorageFailure.RESTRICTED_DIRECTORY, "The selected document is not a directory")
                if (cursor.getLong(2) and DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE.toLong() == 0L) {
                    reject(StorageFailure.READ_ONLY, "The provider does not allow creating files in this directory")
                }
                return cursor.getString(0) ?: "Selected directory"
            }
            reject(StorageFailure.TARGET_UNAVAILABLE, "Directory provider is unavailable")
        } catch (error: SecurityException) {
            throw StorageTargetException(StorageFailure.PERMISSION_LOST, "Directory access is no longer authorized").also { it.initCause(error) }
        }
    }

    private fun rejectRestrictedLocation(uri: Uri) {
        if (uri.authority != "com.android.externalstorage.documents") return
        val id = DocumentsContract.getTreeDocumentId(uri)
        val relative = id.substringAfter(':', "").trim('/').lowercase(java.util.Locale.ROOT)
        if (relative.isEmpty() || relative == "download" || relative == "android/data" || relative.startsWith("android/data/") ||
            relative == "android/obb" || relative.startsWith("android/obb/")) {
            reject(StorageFailure.RESTRICTED_DIRECTORY, "Choose a dedicated subdirectory outside restricted Android locations")
        }
    }

    // No automatic permission release: other import/share features may use the same application grant.
    companion object { private val monitor = Any() }
}
