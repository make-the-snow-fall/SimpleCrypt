package io.github.make_the_snow_fall.snowvault.storage

import android.database.Cursor
import android.database.MatrixCursor
import android.net.Uri
import android.os.CancellationSignal
import android.os.Handler
import android.os.HandlerThread
import android.os.OperationCanceledException
import android.os.ParcelFileDescriptor
import android.os.ProxyFileDescriptorCallback
import android.os.storage.StorageManager
import android.provider.DocumentsContract
import android.provider.DocumentsProvider
import android.system.ErrnoException
import android.system.OsConstants
import android.webkit.MimeTypeMap
import io.github.make_the_snow_fall.snowvault.AppLanguageManager
import io.github.make_the_snow_fall.snowvault.R
import io.github.make_the_snow_fall.snowvault.vc.FsEntry
import io.github.make_the_snow_fall.snowvault.vc.VcException
import java.io.FileNotFoundException
import java.nio.charset.StandardCharsets
import java.util.Locale

/**
 * Exposes the currently unlocked user-space volume through Android's SAF tree.
 * Documents are read and written on demand through seekable proxy descriptors;
 * decrypted file contents are never copied to a plaintext staging directory.
 */
class VeraDocumentsProvider : DocumentsProvider() {

    override fun onCreate(): Boolean {
        context?.let(ActiveVolumeRegistry::initialize)
        return true
    }

    override fun queryRoots(projection: Array<out String>?): Cursor {
        val cursor = MatrixCursor(resolveProjection(projection, ROOT_COLUMNS))
        val lease = ActiveVolumeRegistry.acquireActive() ?: return cursor
        lease.use {
            val volume = it.volume
            val row = cursor.newRow()
            addProjectedRow(row, cursor.columnNames) { column ->
                when (column) {
                    DocumentsContract.Root.COLUMN_ROOT_ID -> volume.token
                    DocumentsContract.Root.COLUMN_DOCUMENT_ID -> documentId(volume.token, ROOT_PATH)
                    DocumentsContract.Root.COLUMN_TITLE -> volume.label
                    DocumentsContract.Root.COLUMN_SUMMARY -> context?.let { AppLanguageManager.localizedContext(it).getString(R.string.documents_root_summary)}
                    DocumentsContract.Root.COLUMN_MIME_TYPES -> "*/*"
                    DocumentsContract.Root.COLUMN_ICON -> R.mipmap.ic_launcher
                    DocumentsContract.Root.COLUMN_AVAILABLE_BYTES -> volume.session.freeSpace()
                    DocumentsContract.Root.COLUMN_FLAGS -> {
                        var flags = DocumentsContract.Root.FLAG_LOCAL_ONLY or
                            DocumentsContract.Root.FLAG_SUPPORTS_IS_CHILD
                        if (!volume.readOnly) {
                            flags = flags or DocumentsContract.Root.FLAG_SUPPORTS_CREATE
                        }
                        flags
                    }
                    else -> null
                }
            }
        }
        return cursor
    }

    override fun queryDocument(documentId: String?, projection: Array<out String>?): Cursor {
        val key = parseDocumentId(documentId)
        val cursor = MatrixCursor(resolveProjection(projection, DOCUMENT_COLUMNS))
        withVolume(key.token) { volume ->
            val entry = if (key.path == ROOT_PATH) {
                rootEntry(volume)
            } else {
                volume.session.stat(key.path)
            }
            addDocumentRow(cursor, volume, key.path, entry)
        }
        return cursor
    }

    override fun queryChildDocuments(
        parentDocumentId: String?,
        projection: Array<out String>?,
        sortOrder: String?
    ): Cursor {
        val parent = parseDocumentId(parentDocumentId)
        val cursor = MatrixCursor(resolveProjection(projection, DOCUMENT_COLUMNS))
        withVolume(parent.token) { volume ->
            val parentEntry = if (parent.path == ROOT_PATH) {
                rootEntry(volume)
            } else {
                volume.session.stat(parent.path)
            }
            if (!parentEntry.isDirectory) throw FileNotFoundException("Not a directory")

            volume.session.list(parent.path)
                .sortedWith(
                    compareByDescending<FsEntry> { it.isDirectory }
                        .thenBy { it.name.lowercase(Locale.ROOT) }
                )
                .forEach { entry ->
                    val childPath = joinPath(parent.path, entry.name)
                    addDocumentRow(cursor, volume, childPath, entry)
                }
        }
        return cursor
    }

    override fun openDocument(
        documentId: String?,
        mode: String?,
        signal: CancellationSignal?
    ): ParcelFileDescriptor {
        signal?.throwIfCanceled()
        val key = parseDocumentId(documentId)
        val accessMode = mode ?: "r"
        val modeFlags = ParcelFileDescriptor.parseMode(accessMode)
        val wantsRead = accessMode.contains('r') || accessMode.contains('+')
        val wantsWrite = accessMode.contains('w') || accessMode.contains('+')
        val append = modeFlags and ParcelFileDescriptor.MODE_APPEND != 0
        val truncate = modeFlags and ParcelFileDescriptor.MODE_TRUNCATE != 0

        val lease = ActiveVolumeRegistry.acquire(key.token)
            ?: throw FileNotFoundException("The SnowVault volume is no longer open")

        try {
            val volume = lease.volume
            val entry = volume.session.stat(key.path)
            if (entry.isDirectory) throw FileNotFoundException("Cannot open a directory")
            if (wantsWrite && (volume.readOnly || entry.isReadOnly)) {
                throw FileNotFoundException("The document is read-only")
            }
            if (truncate) volume.session.truncate(key.path, 0)

            val callback = object : ProxyFileDescriptorCallback() {
                override fun onGetSize(): Long = io("getSize") {
                    lease.volume.session.stat(key.path).size
                }

                override fun onRead(offset: Long, size: Int, data: ByteArray): Int {
                    if (!wantsRead) throw ErrnoException("read", OsConstants.EBADF)
                    return io("read") {
                        val bytes = lease.volume.session.read(key.path, offset, size)
                        val count = minOf(bytes.size, data.size)
                        bytes.copyInto(data, endIndex = count)
                        count
                    }
                }

                override fun onWrite(offset: Long, size: Int, data: ByteArray): Int {
                    if (!wantsWrite || lease.volume.readOnly || entry.isReadOnly) {
                        throw ErrnoException("write", OsConstants.EBADF)
                    }
                    return io("write") {
                        val writeOffset = if (append) {
                            lease.volume.session.stat(key.path).size
                        } else {
                            offset
                        }
                        val count = minOf(size, data.size)
                        lease.volume.session.write(key.path, writeOffset, data.copyOf(count))
                        count
                    }
                }

                override fun onFsync() {
                    io("fsync") { lease.volume.session.flush() }
                }

                override fun onRelease() {
                    lease.close()
                }
            }

            val storageManager = requireNotNull(context)
                .getSystemService(StorageManager::class.java)
            return storageManager.openProxyFileDescriptor(
                proxyAccessMode(accessMode),
                callback,
                callbackHandler
            )
        } catch (e: Exception) {
            lease.close()
            throw e
        }
    }

    override fun createDocument(
        parentDocumentId: String?,
        mimeType: String?,
        displayName: String?
    ): String {
        val parent = parseDocumentId(parentDocumentId)
        val name = validateDisplayName(displayName)
        val isDirectory = mimeType == DocumentsContract.Document.MIME_TYPE_DIR
        val path = joinPath(parent.path, name)

        withVolume(parent.token) { volume ->
            if (volume.readOnly) throw FileNotFoundException("The volume is read-only")
            val parentEntry = if (parent.path == ROOT_PATH) {
                rootEntry(volume)
            } else {
                volume.session.stat(parent.path)
            }
            if (!parentEntry.isDirectory || parentEntry.isReadOnly) {
                throw FileNotFoundException("The parent directory is read-only")
            }

            if (isDirectory) volume.session.mkdir(path) else volume.session.createFile(path)
        }

        notifyChildrenChanged(parentDocumentId!!)
        return documentId(parent.token, path)
    }

    override fun deleteDocument(documentId: String?) {
        val key = parseDocumentId(documentId)
        val parentPath = parentPath(key.path)
        withVolume(key.token) { volume ->
            if (volume.readOnly) throw FileNotFoundException("The volume is read-only")
            val entry = volume.session.stat(key.path)
            volume.session.delete(key.path, entry.isDirectory)
        }
        notifyDocumentChanged(documentId!!)
        notifyChildrenChanged(documentId(key.token, parentPath))
    }

    override fun renameDocument(documentId: String?, displayName: String?): String {
        val key = parseDocumentId(documentId)
        val name = validateDisplayName(displayName)
        if (key.path == ROOT_PATH) throw FileNotFoundException("Cannot rename the volume root")
        val parentPath = parentPath(key.path)
        val newPath = joinPath(parentPath, name)

        withVolume(key.token) { volume ->
            if (volume.readOnly) throw FileNotFoundException("The volume is read-only")
            val entry = volume.session.stat(key.path)
            if (entry.isReadOnly) throw FileNotFoundException("The document is read-only")
            volume.session.rename(key.path, newPath)
        }

        notifyDocumentChanged(documentId!!)
        notifyChildrenChanged(documentId(key.token, parentPath))
        return documentId(key.token, newPath)
    }

    override fun isChildDocument(parentDocumentId: String?, documentId: String?): Boolean {
        val parent = runCatching { parseDocumentId(parentDocumentId) }.getOrNull() ?: return false
        val child = runCatching { parseDocumentId(documentId) }.getOrNull() ?: return false
        if (parent.token != child.token || parent.path == child.path) return false
        val prefix = if (parent.path == ROOT_PATH) ROOT_PATH else parent.path.trimEnd('/') + "/"
        return child.path.startsWith(prefix)
    }

    private inline fun <T> withVolume(token: String, block: (ActiveVolume) -> T): T {
        val lease = ActiveVolumeRegistry.acquire(token)
            ?: throw FileNotFoundException("The SnowVault volume is no longer open")
        return lease.use { block(it.volume) }
    }

    private fun addDocumentRow(
        cursor: MatrixCursor,
        volume: ActiveVolume,
        path: String,
        entry: FsEntry
    ) {
        var flags = 0
        if (!volume.readOnly && !entry.isReadOnly) {
            flags = flags or DocumentsContract.Document.FLAG_SUPPORTS_DELETE or
                DocumentsContract.Document.FLAG_SUPPORTS_RENAME
            flags = flags or if (entry.isDirectory) {
                DocumentsContract.Document.FLAG_DIR_SUPPORTS_CREATE
            } else {
                DocumentsContract.Document.FLAG_SUPPORTS_WRITE
            }
        }

        val mimeType = if (entry.isDirectory) {
            DocumentsContract.Document.MIME_TYPE_DIR
        } else {
            mimeTypeOf(entry.name)
        }

        addProjectedRow(cursor.newRow(), cursor.columnNames) { column ->
            when (column) {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID -> documentId(volume.token, path)
                DocumentsContract.Document.COLUMN_DISPLAY_NAME -> entry.name
                DocumentsContract.Document.COLUMN_MIME_TYPE -> mimeType
                DocumentsContract.Document.COLUMN_SIZE -> if (entry.isDirectory) 0L else entry.size
                DocumentsContract.Document.COLUMN_LAST_MODIFIED -> entry.modified.takeIf { it > 0L }
                DocumentsContract.Document.COLUMN_FLAGS -> flags
                else -> null
            }
        }
    }

    private fun rootEntry(volume: ActiveVolume) = FsEntry(
        name = volume.label,
        isDirectory = true,
        isReadOnly = volume.readOnly,
        isHidden = false,
        isSystem = false,
        size = 0L,
        modified = 0L,
        created = 0L
    )

    private fun notifyDocumentChanged(documentId: String) {
        val uri = DocumentsContract.buildDocumentUri(DocumentProviderContract.AUTHORITY, documentId)
        requireNotNull(context).contentResolver.notifyChange(uri, null)
    }

    private fun notifyChildrenChanged(parentDocumentId: String) {
        val uri = DocumentsContract.buildChildDocumentsUri(
            DocumentProviderContract.AUTHORITY,
            parentDocumentId
        )
        requireNotNull(context).contentResolver.notifyChange(uri, null)
    }

    private fun validateDisplayName(displayName: String?): String {
        val name = displayName?.trim().orEmpty()
        if (name.isBlank() || name == "." || name == ".." || '/' in name || '\\' in name) {
            throw IllegalArgumentException("Invalid document name")
        }
        return name
    }

    private fun mimeTypeOf(name: String): String {
        val extension = name.substringAfterLast('.', "").lowercase(Locale.ROOT)
        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(extension)
            ?: "application/octet-stream"
    }

    private fun proxyAccessMode(mode: String): Int = when {
        mode.contains('+') || (mode.contains('r') && mode.contains('w')) ->
            ParcelFileDescriptor.MODE_READ_WRITE
        mode.contains('w') -> ParcelFileDescriptor.MODE_WRITE_ONLY
        else -> ParcelFileDescriptor.MODE_READ_ONLY
    }

    private fun <T> io(operation: String, block: () -> T): T = try {
        block()
    } catch (e: ErrnoException) {
        throw e
    } catch (e: Exception) {
        val errno = when (e) {
            is VcException -> when (e.code) {
                VcException.NOT_FOUND -> OsConstants.ENOENT
                VcException.NO_SPACE -> OsConstants.ENOSPC
                else -> OsConstants.EIO
            }
            else -> OsConstants.EIO
        }
        throw ErrnoException(operation, errno, e)
    }

    private data class DocumentKey(val token: String, val path: String)

    private fun documentId(token: String, path: String): String =
        DocumentProviderContract.documentId(token, path)

    private fun parseDocumentId(value: String?): DocumentKey {
        val documentId = value ?: throw FileNotFoundException("Missing document id")
        val separator = documentId.indexOf(':')
        if (separator <= 0 || separator == documentId.lastIndex) {
            throw FileNotFoundException("Invalid document id")
        }
        val token = documentId.substring(0, separator)
        val path = try {
            String(
                android.util.Base64.decode(
                    documentId.substring(separator + 1),
                    android.util.Base64.URL_SAFE or android.util.Base64.NO_WRAP or
                        android.util.Base64.NO_PADDING
                ),
                StandardCharsets.UTF_8
            )
        } catch (e: IllegalArgumentException) {
            throw FileNotFoundException("Invalid document id").apply { initCause(e) }
        }
        if (!path.startsWith('/') || path.split('/').any { it == "." || it == ".." }) {
            throw FileNotFoundException("Invalid document path")
        }
        return DocumentKey(token, path)
    }

    private fun joinPath(parent: String, name: String): String =
        if (parent == ROOT_PATH) "/$name" else "${parent.trimEnd('/')}/$name"

    private fun parentPath(path: String): String {
        val separator = path.lastIndexOf('/')
        return if (separator <= 0) ROOT_PATH else path.substring(0, separator)
    }

    private fun resolveProjection(
        requested: Array<out String>?,
        defaults: Array<String>
    ): Array<String> = requested?.map { it }?.toTypedArray() ?: defaults

    private inline fun addProjectedRow(
        row: MatrixCursor.RowBuilder,
        columns: Array<String>,
        value: (String) -> Any?
    ) {
        columns.forEach { column -> row.add(column, value(column)) }
    }

    private val callbackHandler: Handler by lazy(LazyThreadSafetyMode.SYNCHRONIZED) {
        HandlerThread("SnowVaultDocumentIo").apply { start() }
            .let { Handler(it.looper) }
    }

    companion object {
        private const val ROOT_PATH = "/"

        private val ROOT_COLUMNS = arrayOf(
            DocumentsContract.Root.COLUMN_ROOT_ID,
            DocumentsContract.Root.COLUMN_DOCUMENT_ID,
            DocumentsContract.Root.COLUMN_TITLE,
            DocumentsContract.Root.COLUMN_SUMMARY,
            DocumentsContract.Root.COLUMN_MIME_TYPES,
            DocumentsContract.Root.COLUMN_FLAGS,
            DocumentsContract.Root.COLUMN_ICON,
            DocumentsContract.Root.COLUMN_AVAILABLE_BYTES
        )

        private val DOCUMENT_COLUMNS = arrayOf(
            DocumentsContract.Document.COLUMN_DOCUMENT_ID,
            DocumentsContract.Document.COLUMN_DISPLAY_NAME,
            DocumentsContract.Document.COLUMN_MIME_TYPE,
            DocumentsContract.Document.COLUMN_SIZE,
            DocumentsContract.Document.COLUMN_LAST_MODIFIED,
            DocumentsContract.Document.COLUMN_FLAGS
        )
    }
}
