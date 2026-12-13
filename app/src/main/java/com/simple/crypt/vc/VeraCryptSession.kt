package com.simple.crypt.vc

import org.json.JSONObject
import java.io.Closeable
import java.io.InputStream
import java.io.OutputStream
import java.nio.CharBuffer

/**
 * An opened VeraCrypt container.
 *
 * All methods are blocking and must be called from a background thread. The
 * native layer serialises access to the underlying volume, so a session may be
 * shared between coroutines, but concurrent streaming of the same file will be
 * interleaved - callers should avoid that.
 */
class VeraCryptSession private constructor(
    private var handle: Long,
    val path: String,
    val readOnly: Boolean
) : Closeable {

    val isOpen: Boolean get() = handle != 0L

    /** Metadata of the volume header. */
    val info: VolumeInfo
        get() = VolumeInfo.fromJson(VeraCryptNative.nativeGetVolumeInfo(requireHandle()))

    // --- filesystem ---------------------------------------------------------

    /** Parses the FAT filesystem inside the volume. */
    fun mount(): FsInfo = FsInfo.fromJson(VeraCryptNative.nativeFsMount(requireHandle()))

    fun unmount() {
        if (isOpen) {
            VeraCryptNative.nativeFsUnmount(handle)
        }
    }

    fun list(path: String): List<FsEntry> =
        FsEntry.listFromJson(VeraCryptNative.nativeFsList(requireHandle(), path))

    fun stat(path: String): FsEntry =
        FsEntry.fromJson(JSONObject(VeraCryptNative.nativeFsStat(requireHandle(), path)))

    fun exists(path: String): Boolean = try {
        stat(path)
        true
    } catch (e: VcException) {
        if (e.code == VcException.NOT_FOUND) false else throw e
    }

    fun createFile(path: String) = VeraCryptNative.nativeFsCreateFile(requireHandle(), path)

    fun mkdir(path: String) = VeraCryptNative.nativeFsMkdir(requireHandle(), path)

    fun delete(path: String, recursive: Boolean) =
        VeraCryptNative.nativeFsDelete(requireHandle(), path, recursive)

    fun rename(from: String, to: String) =
        VeraCryptNative.nativeFsRename(requireHandle(), from, to)

    fun truncate(path: String, size: Long) =
        VeraCryptNative.nativeFsTruncate(requireHandle(), path, size)

    fun freeSpace(): Long = VeraCryptNative.nativeFsFreeSpace(requireHandle())

    fun read(path: String, offset: Long, length: Int): ByteArray =
        VeraCryptNative.nativeFsRead(requireHandle(), path, offset, length)

    fun write(path: String, offset: Long, data: ByteArray) =
        VeraCryptNative.nativeFsWrite(requireHandle(), path, offset, data)

    /** Writes [input] into [remotePath], replacing any existing content. */
    fun importStream(remotePath: String, input: InputStream, onProgress: (Long) -> Unit = {}): Long {
        val h = requireHandle()

        if (exists(remotePath)) {
            truncate(remotePath, 0)
        } else {
            createFile(remotePath)
        }

        val buffer = ByteArray(DEFAULT_CHUNK)
        var offset = 0L

        while (true) {
            val read = input.read(buffer)
            if (read <= 0) break

            val chunk = if (read == buffer.size) buffer else buffer.copyOf(read)
            VeraCryptNative.nativeFsWrite(h, remotePath, offset, chunk)

            offset += read
            onProgress(offset)
        }

        VeraCryptNative.nativeFsFlush(h)
        return offset
    }

    /** Copies [remotePath] into [output]. */
    fun exportStream(remotePath: String, output: OutputStream, onProgress: (Long) -> Unit = {}): Long {
        val h = requireHandle()
        val size = stat(remotePath).size
        var offset = 0L

        while (offset < size) {
            val want = minOf(DEFAULT_CHUNK.toLong(), size - offset).toInt()
            val chunk = VeraCryptNative.nativeFsRead(h, remotePath, offset, want)

            if (chunk.isEmpty()) break

            output.write(chunk)
            offset += chunk.size
            onProgress(offset)
        }

        output.flush()
        return offset
    }

    // --- raw volume access --------------------------------------------------

    /** Reads decrypted bytes from the volume data area. Sector aligned. */
    fun readData(offset: Long, length: Int): ByteArray =
        VeraCryptNative.nativeReadData(requireHandle(), offset, length)

    /** Writes plaintext into the volume data area. Sector aligned. */
    fun writeData(offset: Long, data: ByteArray) =
        VeraCryptNative.nativeWriteData(requireHandle(), offset, data)

    fun flush() = VeraCryptNative.nativeFlushVolume(requireHandle())

    override fun close() {
        val h = handle
        if (h != 0L) {
            handle = 0L
            VeraCryptNative.nativeCloseVolume(h)
        }
    }

    private fun requireHandle(): Long {
        val h = handle
        if (h == 0L) {
            throw VcException(VcException.GENERIC, "the volume has already been closed")
        }
        return h
    }

    companion object {
        const val DEFAULT_CHUNK = 64 * 1024

        /** Converts a password to the UTF-8 bytes VeraCrypt expects. */
        fun passwordToUtf8(password: CharArray): ByteArray {
            val buffer = Charsets.UTF_8.encode(CharBuffer.wrap(password))
            val bytes = ByteArray(buffer.remaining())
            buffer.get(bytes)
            return bytes
        }

        fun open(
            path: String,
            password: CharArray,
            pim: Int = 0,
            keyfiles: List<String> = emptyList(),
            useBackupHeader: Boolean = false,
            readOnly: Boolean = false
        ): VeraCryptSession {
            val bytes = passwordToUtf8(password)
            try {
                return open(path, bytes, pim, keyfiles, useBackupHeader, readOnly)
            } finally {
                bytes.fill(0)
            }
        }

        fun open(
            path: String,
            password: ByteArray,
            pim: Int = 0,
            keyfiles: List<String> = emptyList(),
            useBackupHeader: Boolean = false,
            readOnly: Boolean = false
        ): VeraCryptSession {
            VeraCryptNative.nativeInit()
            val handle = VeraCryptNative.nativeOpenVolume(
                path,
                password,
                pim,
                keyfiles.toTypedArray(),
                useBackupHeader
            )
            return VeraCryptSession(handle, path, readOnly)
        }

        /**
         * Opens a volume through the raw block device backend. This is the code
         * path used for USB mass storage, where VeraCrypt::Volume cannot be used
         * because it requires a POSIX file.
         */
        fun openRawFile(
            path: String,
            password: CharArray,
            pim: Int = 0,
            useBackupHeader: Boolean = false,
            readOnly: Boolean = false
        ): VeraCryptSession {
            val bytes = passwordToUtf8(password)
            try {
                VeraCryptNative.nativeInit()
                val handle = VeraCryptNative.nativeOpenRawFileVolume(path, bytes, pim, useBackupHeader)
                return VeraCryptSession(handle, path, readOnly)
            } finally {
                bytes.fill(0)
            }
        }

        /** Opens a container through an already authorized SAF descriptor. */
        fun openSafDocument(
            fd: Int,
            sizeHint: Long,
            uri: String,
            password: CharArray,
            pim: Int = 0,
            useBackupHeader: Boolean = false,
            readOnly: Boolean = false
        ): VeraCryptSession {
            val bytes = passwordToUtf8(password)
            try {
                VeraCryptNative.nativeInit()
                val handle = VeraCryptNative.nativeOpenFdVolume(fd, sizeHint, bytes, pim, useBackupHeader)
                return VeraCryptSession(handle, uri, readOnly)
            } finally {
                bytes.fill(0)
            }
        }

        /**
         * Opens a volume stored on a USB mass storage device. Ownership of
         * [blockDevice] moves to the native session, which closes it when the
         * volume is closed.
         */
        fun openUsb(
            blockDevice: Any,
            password: CharArray,
            pim: Int = 0,
            useBackupHeader: Boolean = false,
            readOnly: Boolean = false
        ): VeraCryptSession {
            val bytes = passwordToUtf8(password)
            try {
                VeraCryptNative.nativeInit()
                val handle = VeraCryptNative.nativeOpenUsbVolume(blockDevice, bytes, pim, useBackupHeader)
                return VeraCryptSession(handle, "usb", readOnly)
            } finally {
                bytes.fill(0)
            }
        }
    }
}
