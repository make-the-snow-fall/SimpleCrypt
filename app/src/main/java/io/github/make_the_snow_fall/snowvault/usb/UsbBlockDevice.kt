package io.github.make_the_snow_fall.snowvault.usb

/**
 * The object handed to the native layer as a raw block device.
 *
 * It optionally exposes a single partition instead of the whole device, which is
 * what makes "one unencrypted partition plus one VeraCrypt partition" work: the
 * partition window is translated into device LBAs here, so the native volume
 * backend sees a plain block device that starts at the partition.
 *
 * The method signatures are part of the JNI contract and are looked up by name
 * in vc_usb_jni.cpp, so they must not change without updating that file.
 */
class UsbBlockDevice(
    private val storage: UsbMassStorage,
    private val startLba: Long = 0,
    private val sectorCount: Long = storage.blockCount
) {

    init {
        require(startLba >= 0) { "invalid partition start" }
        require(sectorCount > 0) { "the partition is empty" }
        require(startLba + sectorCount <= storage.blockCount) {
            "the partition extends beyond the device"
        }
    }

    fun capacity(): Long = sectorCount * storage.blockSize

    fun sectorSize(): Int = storage.blockSize

    /** Reads [count] sectors starting at [lba], relative to the partition. */
    fun read(lba: Long, count: Int): ByteArray {
        require(lba >= 0 && count > 0) { "invalid sector range" }
        require(lba + count <= sectorCount) { "read beyond the end of the partition" }

        return storage.readSectors(startLba + lba, count)
    }

    /** Writes whole sectors starting at [lba], relative to the partition. */
    fun write(lba: Long, data: ByteArray) {
        val count = data.size / storage.blockSize

        require(lba >= 0 && count > 0) { "invalid sector range" }
        require(lba + count <= sectorCount) { "write beyond the end of the partition" }

        storage.writeSectors(startLba + lba, data)
    }

    fun close() = storage.close()
}
