package io.github.make_the_snow_fall.snowvault

import io.github.make_the_snow_fall.snowvault.usb.PartitionTable
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * The partition table parser is pure logic over sector data, so it is tested
 * with synthetic images instead of real hardware.
 */
class PartitionTableTest {

    private val blockSize = 512

    @Test
    fun deviceWithoutPartitionTableReturnsNothing() {
        val sectors = arrayOf(ByteArray(blockSize))

        assertTrue(PartitionTable.parse(blockSize, readerOf(*sectors)).isEmpty())
    }

    @Test
    fun mbrWithTwoPartitions() {
        val mbr = ByteArray(blockSize)
        mbr[510] = 0x55
        mbr[511] = 0xAA.toByte()

        writeMbrEntry(mbr, 0, type = 0x0C, startLba = 2048, sectorCount = 1_024_000)
        writeMbrEntry(mbr, 1, type = 0x83, startLba = 1_026_048, sectorCount = 2_000_000)

        val partitions = PartitionTable.parse(blockSize, readerOf(mbr))

        assertEquals(2, partitions.size)

        assertEquals("MBR", partitions[0].scheme)
        assertEquals("0x0C", partitions[0].typeId)
        assertEquals("Windows FAT32", partitions[0].typeName)
        assertEquals(2048L, partitions[0].startLba)
        assertEquals(1_024_000L, partitions[0].sectorCount)
        assertEquals(1_024_000L * blockSize, partitions[0].sizeBytes)

        assertEquals("0x83", partitions[1].typeId)
        assertEquals("Linux", partitions[1].typeName)
        assertEquals(1_026_048L, partitions[1].startLba)
        assertEquals(2_000_000L, partitions[1].sectorCount)
    }

    @Test
    fun mbrIgnoresEmptyEntries() {
        val mbr = ByteArray(blockSize)
        mbr[510] = 0x55
        mbr[511] = 0xAA.toByte()

        // Type 0 means unused; a zero sector count is invalid.
        writeMbrEntry(mbr, 0, type = 0x00, startLba = 2048, sectorCount = 100)
        writeMbrEntry(mbr, 1, type = 0x83, startLba = 2048, sectorCount = 0)
        writeMbrEntry(mbr, 2, type = 0x0B, startLba = 4096, sectorCount = 500)

        val partitions = PartitionTable.parse(blockSize, readerOf(mbr))

        assertEquals(1, partitions.size)
        assertEquals("0x0B", partitions[0].typeId)
        assertEquals(4096L, partitions[0].startLba)
    }

    @Test
    fun gptWithNamedPartitions() {
        val protectiveMbr = ByteArray(blockSize)
        protectiveMbr[510] = 0x55
        protectiveMbr[511] = 0xAA.toByte()
        writeMbrEntry(protectiveMbr, 0, type = 0xEE, startLba = 1, sectorCount = 0xFFFFFFFFL)

        val header = ByteArray(blockSize)
        "EFI PART".toByteArray(Charsets.US_ASCII).copyInto(header, 0)
        writeLe32(header, 12, 92)
        writeLe64(header, 72, 2)      // partition entries start at LBA 2
        writeLe32(header, 80, 3)      // three entries
        writeLe32(header, 84, 128)    // 128 bytes each

        val entries = ByteArray(blockSize * 2)
        writeGptEntry(
            entries,
            index = 0,
            typeGuid = LINUX_FILESYSTEM_GUID,
            firstLba = 2048,
            lastLba = 1_026_047,
            name = "VeraCrypt Data"
        )
        // Entry 1 stays all zero and must be skipped.
        writeGptEntry(
            entries,
            index = 2,
            typeGuid = MICROSOFT_BASIC_DATA_GUID,
            firstLba = 1_026_048,
            lastLba = 3_026_047,
            name = null
        )

        val partitions = PartitionTable.parse(
            blockSize,
            readerOf(protectiveMbr, header, entries.copyOfRange(0, blockSize), entries.copyOfRange(blockSize, blockSize * 2))
        )

        assertEquals(2, partitions.size)

        assertEquals("GPT", partitions[0].scheme)
        assertEquals("0FC63DAF-8483-4772-8E79-3D69D8477DE4", partitions[0].typeId)
        assertEquals("Linux 文件系统", partitions[0].typeName)
        assertEquals("VeraCrypt Data", partitions[0].name)
        assertEquals(2048L, partitions[0].startLba)
        assertEquals(1_024_000L, partitions[0].sectorCount)

        assertEquals("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7", partitions[1].typeId)
        assertEquals("Microsoft 基本数据", partitions[1].typeName)
        assertEquals(null, partitions[1].name)
        assertEquals(2_000_000L, partitions[1].sectorCount)
    }

    @Test
    fun brokenGptFallsBackToTheProtectiveMbr() {
        val protectiveMbr = ByteArray(blockSize)
        protectiveMbr[510] = 0x55
        protectiveMbr[511] = 0xAA.toByte()
        writeMbrEntry(protectiveMbr, 0, type = 0xEE, startLba = 1, sectorCount = 4096)

        val header = ByteArray(blockSize)
        "EFI PART".toByteArray(Charsets.US_ASCII).copyInto(header, 0)
        writeLe32(header, 12, 92)
        writeLe64(header, 72, 2)
        writeLe32(header, 80, 1_000_000)   // absurd entry count
        writeLe32(header, 84, 128)

        val entries = ByteArray(blockSize)

        val partitions = PartitionTable.parse(
            blockSize,
            readerOf(protectiveMbr, header, entries)
        )

        assertEquals(1, partitions.size)
        assertEquals("MBR", partitions[0].scheme)
        assertEquals("0xEE", partitions[0].typeId)
    }

    // --- helpers -------------------------------------------------------------

    private fun readerOf(vararg sectors: ByteArray) = PartitionTable.SectorReader { lba, count ->
        val out = ByteArray(blockSize * count)

        for (index in 0 until count) {
            val sectorIndex = (lba + index).toInt()

            if (sectorIndex >= 0 && sectorIndex < sectors.size) {
                sectors[sectorIndex].copyInto(out, index * blockSize)
            }
        }

        out
    }

    private fun writeMbrEntry(sector: ByteArray, index: Int, type: Int, startLba: Long, sectorCount: Long) {
        val base = 446 + index * 16

        sector[base + 4] = type.toByte()
        writeLe32(sector, base + 8, startLba)
        writeLe32(sector, base + 12, sectorCount)
    }

    private fun writeGptEntry(
        table: ByteArray,
        index: Int,
        typeGuid: ByteArray,
        firstLba: Long,
        lastLba: Long,
        name: String?
    ) {
        val base = index * 128

        typeGuid.copyInto(table, base)
        // Unique GUID: any non-zero filler.
        for (offset in 16 until 32) {
            table[base + offset] = (offset + 1).toByte()
        }

        writeLe64(table, base + 32, firstLba)
        writeLe64(table, base + 40, lastLba)

        if (name != null) {
            val encoded = ByteBuffer.allocate(name.length * 2).order(ByteOrder.LITTLE_ENDIAN)

            for (character in name) {
                encoded.putShort(character.code.toShort())
            }

            encoded.array().copyInto(table, base + 56)
        }
    }

    private fun writeLe32(target: ByteArray, offset: Int, value: Long) {
        target[offset] = (value and 0xFF).toByte()
        target[offset + 1] = ((value shr 8) and 0xFF).toByte()
        target[offset + 2] = ((value shr 16) and 0xFF).toByte()
        target[offset + 3] = ((value shr 24) and 0xFF).toByte()
    }

    private fun writeLe64(target: ByteArray, offset: Int, value: Long) {
        for (index in 0 until 8) {
            target[offset + index] = ((value shr (index * 8)) and 0xFF).toByte()
        }
    }

    private companion object {
        // On-disk representation: the first three fields are little endian.
        val LINUX_FILESYSTEM_GUID = byteArrayOf(
            0xAF.toByte(), 0x3D.toByte(), 0xC6.toByte(), 0x0F.toByte(),
            0x83.toByte(), 0x84.toByte(),
            0x72.toByte(), 0x47.toByte(),
            0x8E.toByte(), 0x79.toByte(), 0x3D.toByte(), 0x69.toByte(),
            0xD8.toByte(), 0x47.toByte(), 0x7D.toByte(), 0xE4.toByte()
        )

        val MICROSOFT_BASIC_DATA_GUID = byteArrayOf(
            0xA2.toByte(), 0xA0.toByte(), 0xD0.toByte(), 0xEB.toByte(),
            0xE5.toByte(), 0xB9.toByte(),
            0x33.toByte(), 0x44.toByte(),
            0x87.toByte(), 0xC0.toByte(), 0x68.toByte(), 0xB6.toByte(),
            0xB7.toByte(), 0x26.toByte(), 0x99.toByte(), 0xC7.toByte()
        )
    }
}
