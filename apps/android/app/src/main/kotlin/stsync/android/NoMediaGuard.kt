package stsync.android

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import java.io.File
import java.nio.file.Files

/**
 * Places `.nomedia` in parent directories of synced/tavern storage so Android's
 * MediaStore does not index character avatars, backgrounds, or chat attachments
 * into the system gallery. Always targets parent directories (never inside `data/`)
 * so sync inventories and hashes remain completely unaffected.
 */
object NoMediaGuard {
    private const val NO_MEDIA = ".nomedia"

    fun ensureInDirectory(directory: File?) {
        if (directory == null) return
        runCatching {
            if (!directory.isDirectory || Files.isSymbolicLink(directory.toPath())) return
            val marker = File(directory, NO_MEDIA)
            if (!marker.exists()) {
                marker.createNewFile()
            }
        }
    }

    fun ensureForAppRoots(context: Context) {
        val app = context.applicationContext
        listOf(
            File(app.filesDir, "embedded"),
            File(app.filesDir, "receive"),
            File(app.filesDir, "paired-whole-files-v1"),
            File(app.filesDir, "instance-bootstrap"),
            app.getExternalFilesDir(null),
        ).forEach(::ensureInDirectory)
    }

    fun ensureInSafTree(context: Context, treeUri: Uri) {
        runCatching {
            val resolver = context.contentResolver
            val rootDocId = DocumentsContract.getTreeDocumentId(treeUri)
            val childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, rootDocId)
            val projection = arrayOf(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
            val alreadyExists = resolver.query(childrenUri, projection, null, null, null)?.use { cursor ->
                val nameCol = cursor.getColumnIndex(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
                if (nameCol < 0) return@use false
                while (cursor.moveToNext()) {
                    if (cursor.getString(nameCol) == NO_MEDIA) return@use true
                }
                false
            } ?: false
            if (!alreadyExists) {
                val parentDocUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, rootDocId)
                DocumentsContract.createDocument(resolver, parentDocUri, "application/octet-stream", NO_MEDIA)
            }
        }
    }
}
