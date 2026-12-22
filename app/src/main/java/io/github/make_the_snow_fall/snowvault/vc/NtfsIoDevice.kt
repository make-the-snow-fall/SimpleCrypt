package io.github.make_the_snow_fall.snowvault.vc

import java.io.IOException

/**
 * Presents VeraCrypt's decrypted data area to libntfs-3g as sector-addressed
 * block I/O. All writes still pass through the volume's read-only guard.
 */
class NtfsIoDevice internal constructor(
    private val session: VeraCryptSession,
    val blockSize: Int,
    val sizeBytes: Long
) {
    val blockCount: Long = sizeBytes / blockSize

    fun readBlocks(startBlock: Long, count: Int): ByteArray {
        if (count <= 0) return ByteArray(0)
        val offset = startBlock * blockSize
        val length = count.toLong() * blockSize
        checkBounds(offset, length)
        return session.readData(offset, length.toInt())
    }

    fun writeBlocks(startBlock: Long, data: ByteArray) {
        if (data.isEmpty()) return
        val offset = startBlock * blockSize
        checkBounds(offset, data.size.toLong())
        session.writeData(offset, data)
    }

    private fun checkBounds(offset: Long, length: Long) {
        if (offset < 0 || length < 0 || offset > sizeBytes || length > sizeBytes - offset) {
            throw IOException("NTFS block I/O is outside the decrypted volume")
        }
    }
}
