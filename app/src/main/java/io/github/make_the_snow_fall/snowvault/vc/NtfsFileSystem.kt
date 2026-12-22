package io.github.make_the_snow_fall.snowvault.vc

import java.io.Closeable
import java.io.IOException
import java.util.LinkedHashMap
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * In-app NTFS reader/writer backed by libntfs-3g. The NTFS library uses the
 * NtfsIoDevice callbacks to read decrypted sectors through VeraCryptSession.
 * Calls are serialized because libntfs-3g does not provide its own locking.
 */
internal class NtfsFileSystem private constructor(
    private val device: NtfsIoDevice,
    private val handle: Long,
    val readOnlyReason: Int
) : Closeable {
    private val lock = ReentrantLock()
    private var closed = false
    private val directoryCache = LinkedHashMap<Long, Array<NtfsNode>>(16, 0.75f, true)

    val isReadOnly: Boolean get() = readOnlyReason != NtfsNative.READ_ONLY_NONE
    val volumeLabel: String get() = withNative { NtfsNative.volumeLabel(handle) }
    val capacity: Long get() = withNative { NtfsNative.capacity(handle) }
    val freeSpace: Long get() = withNative { NtfsNative.freeSpace(handle) }
    val clusterSize: Int get() = withNative { NtfsNative.clusterSize(handle) }

    val info: FsInfo
        get() {
            val bytesPerSector = NtfsNative.sectorSize(handle).coerceAtLeast(device.blockSize)
            val cluster = clusterSize.coerceAtLeast(bytesPerSector)
            return FsInfo(
                type = "NTFS",
                label = volumeLabel,
                bytesPerSector = bytesPerSector,
                sectorsPerCluster = (cluster / bytesPerSector).coerceAtLeast(1),
                clusterSize = cluster,
                totalClusters = capacity / cluster,
                totalBytes = capacity,
                freeBytes = freeSpace,
                readOnly = isReadOnly
            )
        }

    fun list(path: String): List<FsEntry> = withNative {
        val directory = resolve(path)
        if (!directory.isDirectory) throw VcException(VcException.GENERIC, "Not a directory: $path")
        readDirectory(directory.mref).map(::toFsEntry)
    }

    fun stat(path: String): FsEntry = withNative { toFsEntry(resolve(path)) }

    fun exists(path: String): Boolean = try {
        withNative { resolve(path) }
        true
    } catch (e: VcException) {
        if (e.code == VcException.NOT_FOUND) false else throw e
    }

    fun createFile(path: String) = withNative { create(path, directory = false) }

    fun createDirectory(path: String) = withNative { create(path, directory = true) }

    fun delete(path: String, recursive: Boolean) = withNative {
        val (parent, name) = resolveParent(path)
        val node = child(parent, name)
        requireWritable(node)
        if (node.isDirectory && recursive) {
            readDirectory(node.mref).forEach { child ->
                deleteNode(node.mref, child)
            }
        }
        val rc = NtfsNative.delete(handle, parent.mref, node.mref, node.name)
        if (rc != 0) fail("NTFS delete failed", rc)
        directoryCache.clear()
    }

    fun rename(from: String, to: String) = withNative {
        val (sourceParent, sourceName) = resolveParent(from)
        val source = child(sourceParent, sourceName)
        requireWritable(source)
        val (targetParent, targetName) = resolveParent(to)
        requireWritable(targetParent)

        val caseOnly = sourceParent.mref == targetParent.mref &&
            targetName.equals(source.name, ignoreCase = true) && targetName != source.name
        val rc = NtfsNative.rename(
            handle,
            source.mref,
            sourceParent.mref,
            source.name,
            targetParent.mref,
            targetName,
            caseOnly
        )
        if (rc != 0) fail("NTFS rename failed", rc)
        directoryCache.clear()
    }

    fun truncate(path: String, length: Long) = withNative {
        val node = resolve(path)
        requireWritable(node)
        val rc = NtfsNative.setLength(handle, node.mref, length)
        if (rc != 0) fail("NTFS truncate failed", rc)
        directoryCache.clear()
    }

    fun read(path: String, offset: Long, length: Int): ByteArray = withNative {
        if (length <= 0) return@withNative ByteArray(0)
        val node = resolve(path)
        if (node.isDirectory) throw VcException(VcException.GENERIC, "Cannot read a directory")
        val buffer = ByteArray(length)
        val count = NtfsNative.readFile(handle, node.mref, offset, length, buffer, 0)
        if (count < 0) fail("NTFS read failed", count)
        buffer.copyOf(count)
    }

    fun write(path: String, offset: Long, data: ByteArray) = withNative {
        if (data.isEmpty()) return@withNative
        val node = resolve(path)
        requireWritable(node)
        if (node.isDirectory) throw VcException(VcException.GENERIC, "Cannot write to a directory")
        val count = NtfsNative.writeFile(handle, node.mref, offset, data.size, data, 0)
        if (count < 0) fail("NTFS write failed", count)
        if (count != data.size) throw IOException("NTFS short write: $count of ${data.size} bytes")
        directoryCache.clear()
    }

    fun flush() = withNative {
        val rc = NtfsNative.sync(handle)
        if (rc != 0) fail("NTFS sync failed", rc)
    }

    private fun create(path: String, directory: Boolean) {
        val (parent, name) = resolveParent(path)
        requireWritable(parent)
        if (NtfsNative.create(handle, parent.mref, name, directory) == null) {
            fail("NTFS create failed")
        }
        directoryCache.clear()
    }

    private fun deleteNode(parentMref: Long, node: NtfsNode) {
        requireWritable(node)
        if (node.isDirectory) {
            readDirectory(node.mref).forEach { child ->
                deleteNode(node.mref, child)
            }
        }
        val rc = NtfsNative.delete(handle, parentMref, node.mref, node.name)
        if (rc != 0) fail("NTFS delete failed", rc)
        directoryCache.remove(parentMref)
        directoryCache.remove(node.mref)
    }

    private fun resolve(path: String): NtfsNode {
        var current = NtfsNative.root(handle) ?: fail("NTFS root directory is unreadable")
        val nodes = ArrayDeque<NtfsNode>()
        nodes.addLast(current)
        val parts = path.split('/').filter { it.isNotEmpty() && it != "." }

        for (part in parts) {
            if (part == "..") {
                if (nodes.size > 1) nodes.removeLast()
                current = nodes.last()
                continue
            }
            if (!current.isDirectory) fail("Not a directory", -20)
            current = child(current, part)
            nodes.addLast(current)
        }
        return current
    }

    private fun resolveParent(path: String): Pair<NtfsNode, String> {
        val parts = path.split('/').filter { it.isNotEmpty() && it != "." }
        val name = parts.lastOrNull()
            ?: throw VcException(VcException.INVALID_ARGUMENT, "Cannot modify the NTFS root")
        if (name == "..") throw VcException(VcException.INVALID_ARGUMENT, "Invalid NTFS path")
        val parentPath = parts.dropLast(1).joinToString("/", prefix = "/")
        return resolve(parentPath) to name
    }

    private fun child(parent: NtfsNode, name: String): NtfsNode {
        val entries = readDirectory(parent.mref)
        return entries.firstOrNull { it.name == name }
            ?: entries.firstOrNull { it.name.equals(name, ignoreCase = true) }
            ?: throw VcException(VcException.NOT_FOUND, "NTFS item not found: $name")
    }

    private fun readDirectory(mref: Long): Array<NtfsNode> =
        directoryCache[mref] ?: (NtfsNative.readDir(handle, mref)
            ?: fail("NTFS directory listing failed")).also { directoryCache[mref] = it }

    private fun requireWritable(node: NtfsNode) {
        if (isReadOnly) throw VcException(VcException.GENERIC, readOnlyMessage(readOnlyReason))
        if (node.isReadOnly) throw VcException(VcException.GENERIC, "NTFS item is read-only: ${node.name}")
    }

    private fun toFsEntry(node: NtfsNode) = FsEntry(
        name = node.name,
        isDirectory = node.isDirectory,
        isReadOnly = isReadOnly || node.isReadOnly,
        isHidden = node.name.startsWith("."),
        isSystem = false,
        size = node.size,
        modified = node.lastModified / 1000,
        created = node.createdAt / 1000
    )

    private inline fun <T> withNative(block: () -> T): T = lock.withLock {
        if (closed) throw IOException("NTFS filesystem is unmounted")
        block()
    }

    private fun fail(message: String, result: Int = -NtfsNative.lastErrno()): Nothing {
        val errno = -result
        val code = when (errno) {
            2 -> VcException.NOT_FOUND
            17 -> VcException.ALREADY_EXISTS
            28 -> VcException.NO_SPACE
            else -> VcException.GENERIC
        }
        throw VcException(code, "$message: ${errnoName(errno)}")
    }

    override fun close() = lock.withLock {
        if (closed) return
        closed = true
        directoryCache.clear()
        val rc = NtfsNative.unmount(handle)
        if (rc != 0) fail("NTFS unmount failed", rc)
    }

    companion object {
        fun mount(device: NtfsIoDevice, readOnly: Boolean): NtfsFileSystem {
            val handle = NtfsNative.mount(device, device.sizeBytes, readOnly)
            if (handle == 0L) throw VcException(
                VcException.GENERIC,
                "NTFS mount failed: ${errnoName(NtfsNative.lastErrno())}"
            )
            return NtfsFileSystem(
                device = device,
                handle = handle,
                readOnlyReason = NtfsNative.readOnlyReason(handle)
            )
        }

        fun hasNtfsSignature(bootSector: ByteArray) =
            bootSector.size >= 11 &&
                String(bootSector, 3, 8, Charsets.US_ASCII) == "NTFS    "

        fun readOnlyMessage(reason: Int): String = when (reason) {
            NtfsNative.READ_ONLY_HIBERNATED ->
                "Windows left the volume hibernated or with Fast Startup metadata."
            NtfsNative.READ_ONLY_UNCLEAN ->
                "Windows did not safely eject the volume; its journal needs recovery."
            else -> "NTFS volume is read-only."
        }

        private fun errnoName(errno: Int): String = when (errno) {
            1 -> "operation not permitted (EPERM)"
            2 -> "no such file or directory (ENOENT)"
            5 -> "I/O error (EIO)"
            12 -> "out of memory (ENOMEM)"
            13 -> "permission denied (EACCES)"
            16 -> "busy (EBUSY)"
            17 -> "already exists (EEXIST)"
            20 -> "not a directory (ENOTDIR)"
            21 -> "is a directory (EISDIR)"
            22 -> "invalid argument or name (EINVAL)"
            27 -> "file too large (EFBIG)"
            28 -> "no space left on volume (ENOSPC)"
            30 -> "read-only volume (EROFS)"
            36 -> "name too long (ENAMETOOLONG)"
            39 -> "directory not empty (ENOTEMPTY)"
            61 -> "no data (ENODATA)"
            95 -> "not supported (EOPNOTSUPP)"
            else -> "errno $errno"
        }
    }
}
