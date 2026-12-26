package io.github.make_the_snow_fall.snowvault.vc

import org.json.JSONObject
import java.io.Closeable
import java.io.EOFException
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
    private var ntfsFileSystem: NtfsFileSystem? = null

    val isOpen: Boolean get() = handle != 0L

    /** Metadata of the volume header. */
    val info: VolumeInfo
        get() = VolumeInfo.fromJson(VeraCryptNative.nativeGetVolumeInfo(requireHandle()))

    // --- filesystem ---------------------------------------------------------

    /**
     * Mounts the volume filesystem in the app. FAT, exFAT and NTFS are handled
     * in user space; NTFS uses the bundled libntfs-3g driver.
     */
    fun mount(): FsInfo {
        ntfsFileSystem?.let { return it.info }

        val volumeInfo = info
        if (volumeInfo.sectorSize > 0 && volumeInfo.encryptedSize >= volumeInfo.sectorSize) {
            val bootSector = readData(0, volumeInfo.sectorSize)
            if (NtfsFileSystem.hasNtfsSignature(bootSector)) {
                val device = NtfsIoDevice(
                    session = this,
                    blockSize = volumeInfo.sectorSize,
                    sizeBytes = volumeInfo.encryptedSize
                )
                val mounted = NtfsFileSystem.mount(device, readOnly)
                ntfsFileSystem = mounted
                return mounted.info
            }
        }

        return FsInfo.fromJson(VeraCryptNative.nativeFsMount(requireHandle()))
    }

    internal fun changePassword(replacement: ByteArray, pim: Int) {
        check(!readOnly)
        VeraCryptNative.nativeChangePassword(requireHandle(), replacement, pim)
    }

    fun unmount() {
        if (!isOpen) return
        val ntfs = ntfsFileSystem
        if (ntfs != null) {
            try {
                ntfs.close()
            } finally {
                ntfsFileSystem = null
            }
        } else {
            VeraCryptNative.nativeFsUnmount(handle)
        }
    }

    fun list(path: String): List<FsEntry> =
        ntfsFileSystem?.list(path)
            ?: FsEntry.listFromJson(VeraCryptNative.nativeFsList(requireHandle(), path))

    fun stat(path: String): FsEntry =
        ntfsFileSystem?.stat(path)
            ?: FsEntry.fromJson(JSONObject(VeraCryptNative.nativeFsStat(requireHandle(), path)))

    fun exists(path: String): Boolean = try {
        stat(path)
        true
    } catch (e: VcException) {
        if (e.code == VcException.NOT_FOUND) false else throw e
    }

    fun createFile(path: String) {
        val ntfs = ntfsFileSystem
        if (ntfs != null) ntfs.createFile(path)
        else VeraCryptNative.nativeFsCreateFile(requireHandle(), path)
    }

    fun mkdir(path: String) {
        val ntfs = ntfsFileSystem
        if (ntfs != null) ntfs.createDirectory(path)
        else VeraCryptNative.nativeFsMkdir(requireHandle(), path)
    }

    fun delete(path: String, recursive: Boolean) {
        val ntfs = ntfsFileSystem
        if (ntfs != null) ntfs.delete(path, recursive)
        else VeraCryptNative.nativeFsDelete(requireHandle(), path, recursive)
    }

    fun rename(from: String, to: String) {
        val ntfs = ntfsFileSystem
        if (ntfs != null) ntfs.rename(from, to)
        else VeraCryptNative.nativeFsRename(requireHandle(), from, to)
    }

    fun truncate(path: String, size: Long) {
        val ntfs = ntfsFileSystem
        if (ntfs != null) ntfs.truncate(path, size)
        else VeraCryptNative.nativeFsTruncate(requireHandle(), path, size)
    }

    fun freeSpace(): Long = ntfsFileSystem?.freeSpace
        ?: VeraCryptNative.nativeFsFreeSpace(requireHandle())

    fun read(path: String, offset: Long, length: Int): ByteArray =
        ntfsFileSystem?.read(path, offset, length)
            ?: VeraCryptNative.nativeFsRead(requireHandle(), path, offset, length)

    fun write(path: String, offset: Long, data: ByteArray) {
        val ntfs = ntfsFileSystem
        if (ntfs != null) ntfs.write(path, offset, data)
        else VeraCryptNative.nativeFsWrite(requireHandle(), path, offset, data)
    }

    /** Writes [input] into [remotePath], replacing any existing content. */
    fun importStream(remotePath: String, input: InputStream, onProgress: (Long) -> Unit = {}): Long {
        requireHandle()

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
            write(remotePath, offset, chunk)

            offset += read
            onProgress(offset)
        }

        flush()
        return offset
    }

    /** Copies [remotePath] into [output]. */
    fun exportStream(remotePath: String, output: OutputStream, onProgress: (Long) -> Unit = {}): Long {
        requireHandle()
        val size = stat(remotePath).size
        var offset = 0L

        while (offset < size) {
            val want = minOf(DEFAULT_CHUNK.toLong(), size - offset).toInt()
            val chunk = read(remotePath, offset, want)

            if (chunk.isEmpty()) throw EOFException("File ended before the expected export size")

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

    fun flush() {
        ntfsFileSystem?.flush()
        VeraCryptNative.nativeFlushVolume(requireHandle())
    }

    override fun close() {
        val h = handle
        if (h != 0L) {
            try {
                unmount()
            } finally {
                handle = 0L
                VeraCryptNative.nativeCloseVolume(h)
            }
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
